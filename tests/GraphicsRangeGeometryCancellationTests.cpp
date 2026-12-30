#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsRangeGeometry.h"
#ifdef GRAPHICSENGINE_TEST_MESH_PROJECTION_CANCEL
#include "data/GraphicsMeshProjection.h"
#endif
#include "GraphicsResourceFixture.h"
#include "data/GraphicsWorkerPool.h"
#include "data/detail/GraphicsObservedCancellation.h"
#include "engine/GraphicsFrameInternals.h"

#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

namespace
{
std::atomic_bool stopSource{false};
std::atomic_uint pulses{0};
// Set only by the caller, before entering or after leaving the write phase.
bool pulseEnabled = false;
std::mutex writersMutex;
std::condition_variable writerArrived;
std::set<std::thread::id> writers;
std::atomic_bool* projectionStop = nullptr;
unsigned projectionPulses = 0;

/**
 * Keeps a thread in the write phase until a second one writes as well, so that the pulse always hits a parallel phase.
 * A row stays with its thread until then, and there are more rows than one, so the second thread always finds work.
 */
void awaitSecondWriter()
{
    if (GraphicsCpu::workerPoolThreads() < 2) return;
    std::unique_lock lock(writersMutex);
    writers.insert(std::this_thread::get_id());
    writerArrived.notify_all();
    writerArrived.wait(lock, [] { return writers.size() >= 2U; });
}

class TrackingAllocator final : public GraphicsFrameAllocator
{
public:
    GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t bytes, std::size_t alignment) noexcept override
    {
        auto allocation = GraphicsFrameContext::local().allocate(bytes, alignment);
        if (allocation) last = allocation.value().backing->life();
        return allocation;
    }

    GraphicsAllocationLifeRef last;
};

class ProjectionAllocator final : public GraphicsFrameAllocator
{
public:
    GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t bytes, std::size_t alignment) noexcept override
    {
        auto allocation = GraphicsFrameContext::local().allocate(bytes, alignment);
        if (allocation && count++ == 0U) heights = allocation.value().backing->life();
        return allocation;
    }

    GraphicsAllocationLifeRef heights;
    std::size_t count = 0;
};

template <typename Project>
void rejectsCancellationAfterRaster(Project project, std::size_t sampleIndex)
{
    const auto allocator = std::make_shared<ProjectionAllocator>();
    GraphicsFrameContext context(allocator);
    GraphicsFrameAssembler output(context);
    std::atomic_bool stop{false};
    projectionStop = &stop;
    projectionPulses = 0;

    auto stopped = project(output, &stop);
    projectionStop = nullptr;
    assert(projectionPulses == 1 && stop.load(std::memory_order_relaxed));
    assert(!stopped && stopped.error() == GraphicsFrameError::InvalidInput);
    assert(output.openWriteRegions() == 0 && allocator->count == 1);
    assert(allocator->heights && !allocator->heights.alive());

    stop.store(false, std::memory_order_relaxed);
    auto retry = project(output, &stop);
    assert(retry && output.openWriteRegions() == 0);
    auto& grid = retry.value();
    assert(sampleIndex < grid.size() && grid.height(sampleIndex) == 7);
    addGraphicsRange(output, "retry", std::move(grid), {});
    const auto published = std::move(output).publish();
    assert(published && published.value().ranges().size() == 1);
}

void rejectsLatePointProjection()
{
    constexpr unsigned pointCount = 4097;
    std::vector<float> xyz(3 * pointCount);
    // The last point is the only point in the second block and writes the last row.
    xyz[xyz.size() - 2] = 1;
    xyz.back() = 7;
    CloudSamples samples;
    samples.xyz = std::move(xyz);
    const auto cloud = publishedPoints(samples);
    rejectsCancellationAfterRaster([&](auto& output, const auto* stop) {
        return GraphicsRangeGeometry::project(output, cloud, {}, stop);
    }, 1);
}

#ifdef GRAPHICSENGINE_TEST_MESH_PROJECTION_CANCEL
void rejectsLateMeshProjection()
{
    SurfaceSamples samples;
    samples.xyz = {0, 0, 7, 2, 0, 7, 2, 2, 7, 0, 2, 7};
    samples.triangles = {0, 1, 2, 0, 2, 3};
    const auto mesh = publishedPoints(samples);
    rejectsCancellationAfterRaster([&](auto& output, const auto* stop) {
        return GraphicsMeshProjection::project(output, mesh, {}, stop);
    }, 4);
}
#endif
}

namespace GraphicsRangeGeometry::detail
{
bool testPointCloudWriteStop(
    ObservedCancellation& stop, const std::ptrdiff_t row) noexcept
{
    if (!pulseEnabled) return stop.requested();
    awaitSecondWriter();
    if (row != 1) return stop.requested();
    // The real stop check observes the pulse inside the write phase. Reset it
    // before the phase can end, without a timer or a race.
    stopSource.store(true, std::memory_order_relaxed);
    const bool observed = stop.requested();
    stopSource.store(false, std::memory_order_relaxed);
    assert(observed);
    pulses.fetch_add(1U, std::memory_order_relaxed);
    return observed;
}

void testBeforeProjectionSeal(const std::atomic_bool* cancelled) noexcept
{
    if (projectionStop == nullptr || cancelled != projectionStop) return;
    // On this same thread, raise cancellation after the last block/row and
    // leave it set for the real final check. No timings or worker races.
    projectionStop->store(true, std::memory_order_relaxed);
    ++projectionPulses;
}
}

int main()
{
    rejectsLatePointProjection();
#ifdef GRAPHICSENGINE_TEST_MESH_PROJECTION_CANCEL
    rejectsLateMeshProjection();
#endif
    for (const bool dense : {true, false})
    {
        RangeSamples frame(2, 4, {1, 2, 3, 4, 5, 6, 7, 8});
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        if (!dense) frame.validMask = {0, 1, 1, 1, 1, 1, 1, 1};

        const auto handle = publishedRange(frame);
        const auto allocator = std::make_shared<TrackingAllocator>();
        GraphicsFrameContext context(allocator);
        std::vector<std::size_t> rows{99};
        pulses.store(0, std::memory_order_relaxed);
        writers.clear();
        pulseEnabled = true;
        const auto cancelled = GraphicsRangeGeometry::buildPointCloud(
            context, handle, false, &rows, &stopSource);
        pulseEnabled = false;
        assert(pulses.load(std::memory_order_relaxed) == 1);
        assert(GraphicsCpu::workerPoolThreads() < 2 || writers.size() >= 2U);
        assert(!stopSource.load(std::memory_order_relaxed));
        assert(!cancelled && cancelled.error() == GraphicsFrameError::InvalidInput);
        assert(rows.empty());
        assert(allocator->last && !allocator->last.alive());

        // A new call with the reset flag is not poisoned and can publish.
        auto retry = GraphicsRangeGeometry::buildPointCloud(context, handle, false, &rows, &stopSource);
        const auto expected = dense ? std::vector<std::size_t>{0, 2, 4, 6, 8}
                                    : std::vector<std::size_t>{0, 1, 3, 5, 7};
        assert(retry && rows == expected);
        assert(retry.value().isValid() && retry.value()->pointCount == expected.back());
        assert(retry.value().frame().pointClouds().size() == 1);
    }
}
