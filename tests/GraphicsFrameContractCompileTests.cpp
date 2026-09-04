#include "engine/GraphicsFrameAdapter.h"

#include <cassert>
#include <atomic>
#include <thread>
#include <utility>

int main()
{
    GraphicsFrame frame;
    RangeFrame range;
    PointCloudData cloud;
    SurfaceMeshData surface;
    frame.setRange(std::move(range))
        .setPointCloud(std::move(cloud))
        .setSurface(std::move(surface));
    assert(frame.rangeFrame.has_value());
    assert(frame.pointCloud.has_value());
    assert(frame.surfaceMesh.has_value());
    assert(!frame.isValid());

    GraphicsFrameCallbackGate gate;
    const auto token = gate.token();
    GraphicsFrameCallbackGate::Lease active(token);
    assert(active);
    gate.beginShutdown();
    GraphicsFrameCallbackGate::Lease late(token);
    assert(!late);

    GraphicsFrameCallbackGate drainGate;
    const auto drainToken = drainGate.token();
    std::atomic<bool> entered = false;
    std::atomic<bool> release = false;
    std::thread callback([drainToken, &entered, &release]() {
        GraphicsFrameCallbackGate::Lease lease(drainToken);
        assert(lease);
        entered.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
    });
    while (!entered.load(std::memory_order_acquire))
    {
        std::this_thread::yield();
    }

    drainGate.beginShutdown();
    std::atomic<bool> drained = false;
    std::thread waiter([&drainGate, &drained]() {
        drainGate.waitForDrain();
        drained.store(true, std::memory_order_release);
    });
    std::this_thread::yield();
    assert(!drained.load(std::memory_order_acquire));
    release.store(true, std::memory_order_release);
    callback.join();
    waiter.join();
    assert(drained.load(std::memory_order_acquire));
    return 0;
}
