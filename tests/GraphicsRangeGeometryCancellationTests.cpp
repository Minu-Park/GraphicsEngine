#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsRangeGeometry.h"
#ifdef GRAPHICSENGINE_TEST_MESH_PROJECTION_CANCEL
#include "data/GraphicsMeshProjection.h"
#endif
#include "GraphicsRangeFixture.h"
#include "data/detail/GraphicsObservedCancellation.h"
#include "engine/GraphicsFrameInternals.h"

#include <array>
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
std::atomic_bool* projectionStop = nullptr;
unsigned projectionPulses = 0;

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
        if (allocation && count < regions.size()) regions[count++] = allocation.value().backing->life();
        return allocation;
    }

    std::array<GraphicsAllocationLifeRef, 2> regions{};
    std::size_t count = 0;
};

template <typename T>
GraphicsSpan<T> samples(GraphicsFrameAssembler& source, std::vector<T> values)
{
    auto adopted = source.adopt(std::move(values));
    assert(adopted);
    return std::move(adopted).value();
}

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
    assert(output.openWriteRegions() == 0 && allocator->count == 2);
    for (const auto& region : allocator->regions) assert(region && !region.alive());

    stop.store(false, std::memory_order_relaxed);
    auto retry = project(output, &stop);
    assert(retry && output.openWriteRegions() == 0);
    auto& range = retry.value();
    assert(range.isValid() && sampleIndex < range.zValues.size());
    assert(range.validMask[sampleIndex] && range.zValues[sampleIndex] == 7);
    output.addRange("retry", std::move(range));
    const auto published = std::move(output).publish();
    assert(published && published.value().ranges().size() == 1);
}

void rejectsLatePointProjection()
{
    GraphicsFrameAssembler source;
    constexpr unsigned pointCount = 4097;
    std::vector<float> xyz(3 * pointCount);
    // The last point is the only point in the second block and writes the last row.
    xyz[xyz.size() - 2] = 1;
    xyz.back() = 7;
    PointCloudData cloud;
    cloud.xyz = samples(source, std::move(xyz));
    rejectsCancellationAfterRaster([&](auto& output, const auto* stop) {
        return GraphicsRangeGeometry::project(output, cloud, {}, stop);
    }, 1);
}

#ifdef GRAPHICSENGINE_TEST_MESH_PROJECTION_CANCEL
void rejectsLateMeshProjection()
{
    GraphicsFrameAssembler source;
    SurfaceMeshData mesh;
    mesh.xyz = samples<float>(source, {0, 0, 7, 2, 0, 7, 2, 2, 7, 0, 2, 7});
    mesh.triangles = samples<std::uint32_t>(source, {0, 1, 2, 0, 2, 3});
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
#if defined(_OPENMP)
    omp_set_dynamic(0);
    omp_set_num_threads(2);
#endif
    for (const bool dense : {true, false})
    {
        GraphicsFrameAssembler source;
        RangeFrame frame;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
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

        const auto handle = publishedRange(frame);
        const auto allocator = std::make_shared<TrackingAllocator>();
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);
        std::vector<std::size_t> rows{99};
        pulses.store(0, std::memory_order_relaxed);
        pulseEnabled = true;
        const auto cancelled = GraphicsRangeGeometry::buildPointCloud(
            output, handle, false, &rows, &stopSource);
        pulseEnabled = false;
        assert(pulses.load(std::memory_order_relaxed) == 1);
        assert(!stopSource.load(std::memory_order_relaxed));
        assert(!cancelled && cancelled.error() == GraphicsFrameError::InvalidInput);
        assert(rows.empty() && output.openWriteRegions() == 0);
        assert(allocator->last && !allocator->last.alive());

        // A new call with the reset flag is not poisoned and can publish.
        auto retry = GraphicsRangeGeometry::buildPointCloud(output, handle, false, &rows, &stopSource);
        const auto expected = dense ? std::vector<std::size_t>{0, 2, 4, 6, 8}
                                    : std::vector<std::size_t>{0, 1, 3, 5, 7};
        assert(retry && rows == expected && output.openWriteRegions() == 0);
        assert(retry.value().xyz.size() == expected.back() * 3U);
        output.addPointCloud("retry", std::move(retry).value());
        const auto published = std::move(output).publish();
        assert(published && published.value().pointClouds().size() == 1);
    }
}
