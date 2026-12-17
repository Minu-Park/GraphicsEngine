#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsRangeGeometry.h"
#include "engine/GraphicsFrameBuilder.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>

namespace
{
template <typename T>
GraphicsSpan<T> samples(GraphicsFrameBuilder& builder, std::vector<T> values)
{
    auto owned = builder.adopt(std::move(values));
    assert(owned.hasValue());
    return std::move(owned).value();
}

RangeFrame sparseGrid(GraphicsFrameBuilder& builder)
{
    RangeFrame grid;
    grid.width = grid.height = 3;
    grid.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    grid.lengthUnit = GraphicsLengthUnit::Micrometer;
    grid.zScale = 2;
    grid.zOffset = -250;
    grid.xValues = samples<float>(builder, {-500, -250, 0, -625, -375, -125, -750, -500, -250});
    grid.yValues = samples<float>(builder, {1000, 1000, 1000, 1250, 1250, 1250,
        std::numeric_limits<float>::quiet_NaN(), 1500, 1500});
    grid.zValues = samples<float>(builder, {250, 375, 500, 625, 750, 875, 1000, 1125, 1250});
    // Index 2 has finite coordinates but is masked; index 6 is unmasked but not finite.
    grid.validMask = samples<std::uint8_t>(builder, {1, 1, 0, 1, 1, 1, 1, 1, 1});
    grid.rgb = samples<std::uint8_t>(builder, {1, 41, 81, 2, 42, 82, 3, 43, 83, 4, 44, 84,
        5, 45, 85, 6, 46, 86, 7, 47, 87, 8, 48, 88, 9, 49, 89});
    grid.intensity = samples<float>(builder, {1, 2, 3, 4, 5, 6, 7, 8, 9});
    grid.intensityValidMask = samples<std::uint8_t>(builder, {1, 0, 1, 1, 1, 1, 1, 1, 1});
    grid.confidence = samples<float>(builder, {10, 20, 30, 40, 50, 60, 70, 80, 90});
    grid.confidenceValidMask = samples<std::uint8_t>(builder, {1, 1, 1, 0, 1, 1, 1, 0, 1});
    grid.intensityField = {"return-strength", "Return Strength", "count", MeasurementValueDomain::Native,
        MeasurementSampleKind::GridSample, 12};
    return grid;
}

template <typename T>
std::vector<T> values(const GraphicsSpan<T>& span)
{
    return {span.begin(), span.end()};
}

void calibratedGeometryAndLifetime()
{
    GraphicsAllocationLifeRef sourceLife;
    PointCloudData cloud;
    SurfaceMeshData mesh;
    {
        GraphicsFrameBuilder source;
        const auto grid = sparseGrid(source);
        sourceLife = grid.zValues.allocation()->life();
        assert(sourceLife && sourceLife.alive());

        GraphicsFrameBuilder output;
        std::vector<std::size_t> rows;
        auto points = GraphicsRangeGeometry::buildPointCloud(output, grid, true, &rows);
        assert(points && (rows == std::vector<std::size_t>{0, 2, 5, 7}));
        auto surface = GraphicsRangeGeometry::buildSurfaceMesh(output, grid);
        assert(surface && output.openWriteRegions() == 0);
        output.addPointCloud("cloud", std::move(points).value());
        output.addSurface("mesh", std::move(surface).value());
        const auto published = std::move(output).publish();
        assert(published);
        cloud = published.value().firstPointCloud()->payload;
        mesh = published.value().firstSurface()->payload;
        assert(cloud.xyz.allocation().get() != grid.zValues.allocation().get());
    }
    assert(!sourceLife.alive());
    assert(cloud.isValid() && mesh.isValid());
    assert(cloud.xyz.allocation()->state() == GraphicsAllocationState::Published);
    assert(cloud.coordinateUnit == GraphicsLengthUnit::Millimeter
        && mesh.coordinateUnit == GraphicsLengthUnit::Millimeter);
    const std::vector<float> xyz{-0.5F, 1.0F, 0.25F, -0.25F, 1.0F, 0.5F, -0.625F, 1.25F, 1.0F,
        -0.375F, 1.25F, 1.25F, -0.125F, 1.25F, 1.5F, -0.5F, 1.5F, 2.0F, -0.25F, 1.5F, 2.25F};
    assert(values(cloud.xyz) == xyz && values(mesh.xyz) == xyz);
    const std::vector<std::uint8_t> rgb{1, 41, 81, 2, 42, 82, 4, 44, 84, 5, 45, 85,
        6, 46, 86, 8, 48, 88, 9, 49, 89};
    assert(values(cloud.rgb) == rgb && values(mesh.rgb) == rgb);
    assert((values(mesh.triangles) == std::vector<std::uint32_t>{0, 1, 3, 0, 3, 2, 1, 4, 3, 2, 3, 5, 3, 4, 6, 3, 6, 5}));
    assert((values(mesh.scalars) == std::vector<float>{0.25F, 0.5F, 1.0F, 1.25F, 1.5F, 2.0F, 2.25F}));
    assert(cloud.scalarFields.size() == 2);
    const auto& intensity = cloud.scalarFields[0];
    const auto& confidence = cloud.scalarFields[1];
    assert(intensity.descriptor.id == "return-strength" && intensity.descriptor.bitsPerSample == 12);
    assert(intensity.descriptor.sampleKind == MeasurementSampleKind::Point
        && confidence.descriptor.sampleKind == MeasurementSampleKind::Point);
    assert(intensity.values[0] == 1 && std::isnan(intensity.values[1]) && intensity.values[2] == 4);
    assert(confidence.values[1] == 20 && std::isnan(confidence.values[2]) && confidence.values[4] == 60);
    assert(std::isnan(confidence.values[5]) && intensity.values[5] == 8);
}

class TrackingAllocator final : public GraphicsFrameAllocator
{
public:
    GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t bytes, std::size_t alignment) noexcept override
    {
        ++calls;
        if (calls == failOnCall) return GraphicsFrameError::Capacity;
        auto allocation = GraphicsFrameContext::local().allocate(bytes, alignment);
        if (allocation && calls == 1) first = allocation.value().backing->life();
        if (stop) stop->store(true, std::memory_order_relaxed);
        return allocation;
    }

    unsigned calls = 0;
    unsigned failOnCall = 0;
    std::atomic<bool>* stop = nullptr;
    GraphicsAllocationLifeRef first;
};

void rejectsAndReleasesUnpublishedStorage()
{
    GraphicsFrameBuilder source;
    const auto grid = sparseGrid(source);
    for (const bool cancel : {false, true}) {
        auto allocator = std::make_shared<TrackingAllocator>();
        std::atomic<bool> stop{false};
        allocator->stop = cancel ? &stop : nullptr;
        allocator->failOnCall = cancel ? 0 : 2;
        GraphicsFrameContext context(allocator);
        GraphicsFrameBuilder output(context);
        std::vector<std::size_t> rows{99};
        const auto result = GraphicsRangeGeometry::buildPointCloud(output, grid, true, &rows, &stop);
        assert(!result && result.error() == (cancel ? GraphicsFrameError::InvalidInput : GraphicsFrameError::Capacity));
        assert(allocator->calls == (cancel ? 4U : 2U));
        assert(allocator->first && !allocator->first.alive());
        assert(rows.empty() && output.openWriteRegions() == 0);
    }

    GraphicsFrameContext disconnected(nullptr);
    GraphicsFrameBuilder output(disconnected);
    assert(GraphicsRangeGeometry::buildSurfaceMesh(output, grid).error() == GraphicsFrameError::Disconnected);
}

PointCloudData shuffledGridCloud(GraphicsFrameBuilder& source)
{
    PointCloudData cloud;
    cloud.coordinateUnit = GraphicsLengthUnit::Nanometer;
    // Input order is unrelated to grid order. Float32 0.2 is not the exact
    // midpoint of stored 0.1 and 0.3, and the final sample is a duplicate.
    cloud.xyz = samples<float>(source, {0.3F, 14, 60, 0.1F, 10, 10, 0.2F, 14, 50, 0.3F, 10, 30,
                                       0.1F, 14, 40, 0.2F, 10, 20, 0.1F, 10, 10});
    return cloud;
}

void restoresShuffledUniformGridAndMesh()
{
    GraphicsAllocationLifeRef sourceLife;
    RangeFrame cloudRange, meshRange;
    const auto allocator = std::make_shared<TrackingAllocator>();
    {
        GraphicsFrameBuilder source;
        const auto cloud = shuffledGridCloud(source);
        sourceLife = cloud.xyz.allocation()->life();
        assert(sourceLife && sourceLife.alive());

        SurfaceMeshData mesh;
        mesh.xyz = cloud.xyz;
        mesh.coordinateUnit = GraphicsLengthUnit::Unspecified;
        // The two adjacent quads use opposite diagonals.
        mesh.triangles = samples<std::uint32_t>(source, {1, 5, 2, 1, 2, 4, 5, 3, 2, 3, 0, 2});
        GraphicsFrameContext context(allocator);
        GraphicsFrameBuilder output(context);
        auto restoredCloud = GraphicsRangeGeometry::restoreGrid(output, cloud);
        auto restoredMesh = GraphicsRangeGeometry::restoreGrid(output, mesh);
        assert(restoredCloud && restoredMesh && allocator->calls == 2 && output.openWriteRegions() == 0);
        output.addRange("cloud", std::move(restoredCloud).value());
        output.addRange("mesh", std::move(restoredMesh).value());
        auto published = std::move(output).publish();
        assert(published);
        cloudRange = published.value().ranges()[0].payload;
        meshRange = published.value().ranges()[1].payload;
    }
    assert(!sourceLife.alive());
    assert(cloudRange.lengthUnit == GraphicsLengthUnit::Nanometer);
    assert(meshRange.lengthUnit == GraphicsLengthUnit::Unspecified);
    for (const auto* grid : {&cloudRange, &meshRange}) {
        assert(grid->isValid() && grid->xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical);
        assert(grid->width == 3 && grid->height == 2 && grid->validMask.empty());
        assert(grid->xOffset == static_cast<double>(0.1F) && grid->yOffset == 10);
        assert(grid->xScale == (static_cast<double>(0.3F) - static_cast<double>(0.1F)) / 2 && grid->yScale == 4);
        assert(grid->zScale == 1 && grid->zOffset == 0);
        assert((values(grid->zValues) == std::vector<float>{10, 20, 30, 40, 50, 60}));
    }
}

void gridRestoreRejectsWithoutRetainingABacking()
{
    GraphicsFrameBuilder source;
    const auto cloud = shuffledGridCloud(source);
    const auto refuse = [](const auto& geometry, GraphicsFrameError error, unsigned reservations,
                          bool denyCapacity = false) {
        auto allocator = std::make_shared<TrackingAllocator>();
        if (denyCapacity) allocator->failOnCall = 1;
        GraphicsFrameContext context(allocator);
        GraphicsFrameBuilder output(context);
        const auto restored = GraphicsRangeGeometry::restoreGrid(output, geometry);
        assert(!restored && restored.error() == error);
        assert(allocator->calls == reservations && !allocator->first.alive() && output.openWriteRegions() == 0);
        assert(static_cast<bool>(allocator->first) == (reservations != 0 && !denyCapacity));
    };
    const auto invalid = [&](std::vector<float> xyz, unsigned reservations) {
        PointCloudData invalidCloud = cloud;
        invalidCloud.xyz = samples(source, std::move(xyz));
        refuse(invalidCloud, GraphicsFrameError::InvalidInput, reservations);
    };
    auto conflict = values(cloud.xyz);
    conflict.back() = 11;
    invalid(std::move(conflict), 1); // Reject a second height for one location after reserving Z.
    auto hole = values(cloud.xyz);
    hole.erase(hole.begin() + 15, hole.begin() + 18); // Remove a unique point while the duplicate remains.
    invalid(std::move(hole), 1);
    auto irregular = values(cloud.xyz);
    irregular[6] = irregular[15] = 0.21F;
    invalid(std::move(irregular), 0);

    SurfaceMeshData mesh;
    mesh.xyz = cloud.xyz;
    mesh.triangles = samples<std::uint32_t>(source, {1, 5, 2, 1, 2, 4, 5, 3, 2, 5, 3, 2});
    refuse(mesh, GraphicsFrameError::InvalidInput, 0); // Duplicate triangle does not tile its cell.
    refuse(cloud, GraphicsFrameError::Capacity, 1, true);
}
}

int main()
{
    calibratedGeometryAndLifetime();
    rejectsAndReleasesUnpublishedStorage();
    restoresShuffledUniformGridAndMesh();
    gridRestoreRejectsWithoutRetainingABacking();
}
