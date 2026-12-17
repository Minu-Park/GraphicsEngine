#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsRangeGeometry.h"
#include "data/detail/GraphicsObservedCancellation.h"
#include "engine/GraphicsFrameBuilder.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#if defined(_OPENMP)
#include <omp.h>
#endif

namespace
{
std::atomic_bool stopSource{false};
std::atomic_uint pulses{0};
// Set only by the caller, before entering or after leaving the write phase.
bool pulseEnabled = false;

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
}

namespace GraphicsRangeGeometry::detail
{
bool testPointCloudWriteStop(
    ObservedCancellation& stop, const std::ptrdiff_t row) noexcept
{
    if (!pulseEnabled || row != 1) return stop.requested();
#if defined(_OPENMP)
    assert(omp_in_parallel() && omp_get_num_threads() == 2);
#endif
    // The real stop check observes the pulse inside the write phase. Reset it
    // on this worker before it can reach the barrier, without a timer or a race.
    stopSource.store(true, std::memory_order_relaxed);
    const bool observed = stop.requested();
    stopSource.store(false, std::memory_order_relaxed);
    assert(observed);
    pulses.fetch_add(1U, std::memory_order_relaxed);
    return observed;
}
}

int main()
{
#if defined(_OPENMP)
    omp_set_dynamic(0);
    omp_set_num_threads(2);
#endif
    for (const bool dense : {true, false})
    {
        GraphicsFrameBuilder source;
        RangeFrame frame;
        frame.width = 2;
        frame.height = 4;
        auto z = source.adopt(std::vector<float>{1, 2, 3, 4, 5, 6, 7, 8});
        assert(z);
        frame.zValues = std::move(z).value();
        if (!dense)
        {
            auto mask = source.adopt(std::vector<std::uint8_t>{0, 1, 1, 1, 1, 1, 1, 1});
            assert(mask);
            frame.validMask = std::move(mask).value();
        }

        const auto allocator = std::make_shared<TrackingAllocator>();
        GraphicsFrameContext context(allocator);
        GraphicsFrameBuilder output(context);
        std::vector<std::size_t> rows{99};
        pulses.store(0, std::memory_order_relaxed);
        pulseEnabled = true;
        const auto cancelled = GraphicsRangeGeometry::buildPointCloud(
            output, frame, false, &rows, &stopSource);
        pulseEnabled = false;
        assert(pulses.load(std::memory_order_relaxed) == 1);
        assert(!stopSource.load(std::memory_order_relaxed));
        assert(!cancelled && cancelled.error() == GraphicsFrameError::InvalidInput);
        assert(rows.empty() && output.openWriteRegions() == 0);
        assert(allocator->last && !allocator->last.alive());

        // A new call with the reset flag is not poisoned and can publish.
        auto retry = GraphicsRangeGeometry::buildPointCloud(output, frame, false, &rows, &stopSource);
        const auto expected = dense ? std::vector<std::size_t>{0, 2, 4, 6, 8}
                                    : std::vector<std::size_t>{0, 1, 3, 5, 7};
        assert(retry && rows == expected && output.openWriteRegions() == 0);
        assert(retry.value().xyz.size() == expected.back() * 3U);
        output.addPointCloud("retry", std::move(retry).value());
        const auto published = std::move(output).publish();
        assert(published && published.value().pointClouds().size() == 1);
    }
}
