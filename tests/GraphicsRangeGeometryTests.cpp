#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsRangeGeometry.h"
#include "data/GraphicsReferencePlane.h"
#ifdef GRAPHICSENGINE_TEST_PRIVATE_RANGE_GEOMETRY
#include "data/detail/GraphicsRangePointIdentity.h"
#include "data/detail/GraphicsObservedCancellation.h"
#include "data/detail/GraphicsPreparedRangeSurface.h"
#endif
#include "GraphicsRangeFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>

namespace
{
template <typename T>
GraphicsSpan<T> samples(GraphicsFrameAssembler& builder, std::vector<T> values)
{
    auto owned = builder.adopt(std::move(values));
    assert(owned.hasValue());
    return std::move(owned).value();
}

RangeFrame sparseGrid(GraphicsFrameAssembler& builder)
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

void signedReferencePlaneDistanceUsesCalibratedMillimetres()
{
    const std::array<double, 3> origin{1'000'000., -2'000'000., 3.};
    const std::array<double, 3> above{origin[0], origin[1] + 3., 7.};
    const std::array<double, 3> below{origin[0], origin[1] - 3., -1.};
    const auto close = [](const std::optional<double> value, double expected) {
        return value && std::abs(*value - expected) < 1e-12;
    };
    for (const double scale : {1.0, 1e-300, 1e300}) {
        const auto plane = GraphicsReferencePlane::fromPointAndNormal(origin, {0, 3. * scale, 4. * scale});
        assert(plane);
        assert(close(plane->signedDistanceMm(above), 5.));
        assert(close(plane->signedDistanceMm(below), -5.));
        assert(close(plane->signedDistanceMm({origin[0], origin[1] + 4., 0.}), 0.));
        assert(!plane->signedDistanceMm({origin[0], std::numeric_limits<double>::quiet_NaN(), 3.}));
    }
    const auto flipped = GraphicsReferencePlane::fromPointAndNormal(origin, {0, -3, -4});
    assert(flipped && close(flipped->signedDistanceMm(above), -5.));
    assert(!GraphicsReferencePlane::fromPointAndNormal(origin, {}));
    assert(!GraphicsReferencePlane::fromPointAndNormal(origin, {0, 0, std::numeric_limits<double>::infinity()}));
    assert(!GraphicsReferencePlane::fromPointAndNormal(
        {origin[0], std::numeric_limits<double>::quiet_NaN(), 3.}, {0, 0, 1}));
}

void orientedReferencePlaneFromThreeSamples()
{
    const std::array<double, 3> origin{1'000'000., -2'000'000., 3.};
    const std::array<double, 3> b{origin[0] + 1., origin[1], origin[2]};
    const std::array<double, 3> c{origin[0], origin[1] + 3., origin[2] + 4.};
    const std::array<double, 3> probe{origin[0], origin[1] - 4., origin[2] + 3.};
    const auto close = [](std::optional<double> value, double expected) {
        return value && std::abs(*value - expected) < 1e-12;
    };
    const auto forward = GraphicsReferencePlane::fromThreePoints(origin, b, c);
    const auto reverse = GraphicsReferencePlane::fromThreePoints(origin, c, b);
    assert(forward && reverse);
    assert(close(forward->signedDistanceMm(probe), 5.) && close(reverse->signedDistanceMm(probe), -5.));
    assert(close(forward->signedDistanceMm(origin), 0.) && close(forward->signedDistanceMm(b), 0.)
        && close(forward->signedDistanceMm(c), 0.));
    assert(!GraphicsReferencePlane::fromThreePoints(origin, origin, c));
    assert(!GraphicsReferencePlane::fromThreePoints(origin, b, b));
    assert(!GraphicsReferencePlane::fromThreePoints(origin, b, {origin[0] + 2., origin[1], origin[2]}));
    assert(!GraphicsReferencePlane::fromThreePoints({}, {1.,0.,0.}, {1.,1e-17,0.}));
    assert(!GraphicsReferencePlane::fromThreePoints({}, {1.,0.,0.},
        {0.,std::numeric_limits<double>::infinity(),0.}));
    assert(GraphicsReferencePlane::fromThreePoints({}, {1e-300,0.,0.}, {0.,1e300,0.}));
}

void calibratedGeometryAndLifetime()
{
    GraphicsAllocationLifeRef sourceLife;
    PointCloudData cloud;
    SurfaceMeshData mesh;
    {
        GraphicsFrameAssembler source;
        const auto grid = sparseGrid(source);
        const auto gridHandle = publishedRange(grid);
        sourceLife = grid.zValues.allocation()->life();
        assert(sourceLife && sourceLife.alive());

        GraphicsFrameAssembler output;
        std::vector<std::size_t> rows;
        auto points = GraphicsRangeGeometry::buildPointCloud(output, gridHandle, true, &rows);
        assert(points && (rows == std::vector<std::size_t>{0, 2, 5, 7}));
        auto surface = GraphicsRangeGeometry::buildSurfaceMesh(output, gridHandle);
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

void cellPerimeterTriangulatesEveryValidityMask()
{
    // Bits are row-major TL, TR, BL, BR. Enumerate expected compact indices
    // independently to pin the TL-to-BR diagonal and the triangle order.
    for (unsigned mask = 0; mask != 16; ++mask) {
        GraphicsFrameAssembler source;
        RangeFrame grid;
        grid.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        grid.width = grid.height = 2;
        grid.lengthUnit = GraphicsLengthUnit::Millimeter;
        grid.zValues = samples<float>(source, {3, 1, 4, 2});
        grid.validMask = samples<std::uint8_t>(source, {std::uint8_t(bool(mask & 1U)),
            std::uint8_t(bool(mask & 2U)), std::uint8_t(bool(mask & 4U)), std::uint8_t(bool(mask & 8U))});
        GraphicsFrameAssembler output;
        const auto mesh = GraphicsRangeGeometry::buildSurfaceMesh(output, publishedRange(grid));
        switch (mask) {
        case 0b1011:
            assert(mesh && (values(mesh.value().triangles) == std::vector<std::uint32_t>{0, 1, 2}));
            break;
        case 0b1101:
            assert(mesh && (values(mesh.value().triangles) == std::vector<std::uint32_t>{0, 2, 1}));
            break;
        case 0b1111:
            assert(mesh && (values(mesh.value().triangles) == std::vector<std::uint32_t>{0, 1, 3, 0, 3, 2}));
            break;
        default:
            assert(!mesh && mesh.error() == GraphicsFrameError::InvalidInput);
        }
        assert(output.openWriteRegions() == 0);
    }
}

void centerHoleKeepsCompactSurfaceTriangles()
{
    GraphicsFrameAssembler source;
    RangeFrame grid;
    grid.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    grid.width = grid.height = 3;
    grid.lengthUnit = GraphicsLengthUnit::Millimeter;
    grid.zValues = samples<float>(source, {2, 3, 5, 7, 11, 13, 17, 19, 23});
    grid.validMask = samples<std::uint8_t>(source, {1, 1, 1, 1, 0, 1, 1, 1, 1});
    GraphicsFrameAssembler output;
    const auto mesh = GraphicsRangeGeometry::buildSurfaceMesh(output, publishedRange(grid));
    assert(mesh && mesh.value().isValid() && mesh.value().xyz.size() == 8 * 3);
    assert((values(mesh.value().scalars) == std::vector<float>{2, 3, 5, 7, 13, 17, 19, 23}));
    assert((values(mesh.value().triangles) == std::vector<std::uint32_t>{1, 2, 4, 3, 6, 5}));
    assert(output.openWriteRegions() == 0);
}

void preservesSignedCalibrationAndMaskedRowOrder()
{
    GraphicsFrameAssembler source;
    RangeFrame grid;
    grid.width = 2;
    grid.height = 3;
    grid.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    grid.lengthUnit = GraphicsLengthUnit::Micrometer;
    grid.zScale = -2;
    grid.zOffset = 3000;
    // Explicit coordinates are not sorted: row 0 moves left and downward,
    // row 2 reverses both directions. The middle row has no valid geometry.
    grid.xValues = samples<float>(source, {-500, -1250, 0, 0, -1750, 250});
    grid.yValues = samples<float>(source, {500, -250, 0, 0, -1500, -750});
    grid.zValues = samples<float>(source, {500, 1000, 1500, 2000, 2500, 3000});
    grid.validMask = samples<std::uint8_t>(source, {1, 1, 0, 0, 1, 1});
    grid.rgb = samples<std::uint8_t>(source, {11, 12, 13, 21, 22, 23, 31, 32, 33,
        41, 42, 43, 51, 52, 53, 61, 62, 63});

    const auto gridHandle = publishedRange(grid);
    GraphicsFrameAssembler output;
    std::vector<std::size_t> rows;
    auto points = GraphicsRangeGeometry::buildPointCloud(output, gridHandle, true, &rows);
    assert(points && (rows == std::vector<std::size_t>{0, 2, 2, 4}));
    output.addPointCloud("signed-z", std::move(points).value());
    const auto published = std::move(output).publish();
    assert(published && published.value().pointClouds().size() == 1);
    const auto& cloud = published.value().pointClouds().front().payload;
    assert(cloud.coordinateUnit == GraphicsLengthUnit::Millimeter);
    assert((values(cloud.xyz) == std::vector<float>{-0.5F, 0.5F, 2.0F, -1.25F, -0.25F, 1.0F,
        -1.75F, -1.5F, -2.0F, 0.25F, -0.75F, -3.0F}));
    assert((values(cloud.rgb) == std::vector<std::uint8_t>{11, 12, 13, 21, 22, 23, 51, 52, 53, 61, 62, 63}));

#ifdef GRAPHICSENGINE_TEST_PRIVATE_RANGE_GEOMETRY
    // The concrete published points and original grid agree in both directions
    // even when an entire row contributes no points.
    namespace Identity = GraphicsRangeGeometry::detail;
    assert(Identity::hasPointRowStarts(grid, rows, cloud.xyz.size() / 3U));
    const GraphicsRangeReader reader(gridHandle);
    constexpr std::size_t originalSamples[] = {0, 1, 4, 5};
    for (std::size_t point = 0; point < 4; ++point)
    {
        const auto sample = originalSamples[point];
        assert(Identity::sourceSampleForPoint(reader, rows, point) == sample);
        assert(Identity::pointForSourceSample(reader, rows, sample) == point);
    }
    assert(!Identity::sourceSampleForPoint(reader, rows, 4));
    assert(!Identity::pointForSourceSample(reader, rows, 2));
    assert(!Identity::pointForSourceSample(reader, rows, 3));
    assert(!Identity::pointForSourceSample(reader, rows, 6));

    // Prefix data from the wrong geometry must not enter point lookup.
    assert(!Identity::hasPointRowStarts(grid, rows, 5));
    assert(!Identity::hasPointRowStarts(grid, {0, 2, 1, 4}, 4));
    assert(!Identity::hasPointRowStarts(grid, {0, 3, 3, 4}, 4));
#endif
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

#ifdef GRAPHICSENGINE_TEST_PRIVATE_RANGE_GEOMETRY
void preparesNativeSurfaceWithOriginalSamplesAndUnits()
{
    using GraphicsRangeGeometry::detail::prepareRangeSurface;
    GraphicsFrameAssembler source;
    RangeFrame frame;
    frame.width = 3;
    frame.height = 2;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.zScale = 2;
    frame.zOffset = -1000;
    frame.zValues = samples<float>(source, {500, 9999, 1000, 1500, 2000, 2500});
    frame.rangeRaw = samples<std::uint16_t>(source, {50, 99, 100, 150, 200, 250});
    frame.validMask = samples<std::uint8_t>(source, {1, 0, 1, 1, 1, 1});
    frame.intensity = samples<float>(source, {20, 999, 22, 70, 24, 25});
    frame.intensityValidMask = samples<std::uint8_t>(source, {1, 1, 1, 0, 1, 1});
    frame.confidence = samples<float>(source, {10, 999, 30, 40, 50, 60});
    frame.rgb = samples<std::uint8_t>(source, {1,2,3, 4,5,6, 7,8,9, 10,11,12, 13,14,15, 16,17,18});

    const auto pixels = prepareRangeSurface(publishedRange(frame));
    assert(pixels && pixels->topology->width == 3 && pixels->topology->height == 2);
    assert((pixels->xyz == std::vector<float>{0,0,0, 2,0,1, 0,1,2, 1,1,3, 2,1,4}));
    assert((pixels->topology->validIndices == std::vector<std::size_t>{0,2,3,4,5}));
    assert((pixels->topology->pointIds == std::vector<std::int64_t>{0,-1,1,2,3,4}));
    assert((pixels->heights == std::vector<float>{0,1,2,3,4}));
    assert(pixels->heightRange.minimum == 0 && pixels->heightRange.maximum == 4);
    assert(std::isnan(pixels->intensity[2]) && pixels->intensityRange.maximum == 25);
    assert(pixels->confidence[2] == 40 && pixels->confidenceRange.maximum == 60);
    assert((pixels->rgb == std::vector<std::uint8_t>{1,2,3, 7,8,9, 10,11,12, 13,14,15, 16,17,18}));
    const auto& cells = std::get<0>(pixels->topology->cells);
    assert((cells.offsets == std::vector<std::int32_t>{0,3}));
    assert((cells.connectivity == std::vector<std::int32_t>{0,3,2}));

    // Convert the same row/column and measurements to explicit calibrated XY.
    // The copied arrays are render coordinates; the original sample is still
    // addressable through both topology directions without measuring the mesh.
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    frame.xValues = samples<float>(source, {-1000, 1000, 2000, -4000, 5000, 6000});
    frame.yValues = samples<float>(source, {-2000, 0, 0, 3000, 4000, 5000});
    const auto physical = prepareRangeSurface(publishedRange(frame), pixels->topology);
    assert(physical && physical->topology != pixels->topology && physical->topology->explicitCoordinates);
    assert((physical->xyz == std::vector<float>{-1,-2,0, 2,0,1, -4,3,2, 5,4,3, 6,5,4}));
    const auto sample = physical->topology->validIndices[2];
    assert(sample == 3 && physical->topology->pointIds[sample] == 2);
    assert(frame.zValues[sample] == 1500 && frame.rangeRaw[sample] == 150);

    // Reuse does not substitute stale measurement values. When a hole closes,
    // this source sample changes point ID, but not its row-major identity.
    frame.zValues = samples<float>(source, {500, 9999, 1000, 3500, 2000, 2500});
    const auto updated = prepareRangeSurface(publishedRange(frame), physical->topology);
    assert(updated && updated->topology == physical->topology);
    assert(updated->heights[2] == 6 && physical->heights[2] == 2);
    frame.validMask = samples<std::uint8_t>(source, {1, 1, 1, 1, 1, 1});
    const auto filled = prepareRangeSurface(publishedRange(frame), updated->topology);
    assert(filled && filled->topology != updated->topology);
    assert(filled->topology->validIndices[3] == sample && filled->topology->pointIds[sample] == 3);
}

void observedCancellationDoesNotResumeAfterReset()
{
    using GraphicsRangeGeometry::detail::ObservedCancellation;
    std::atomic<bool> source{false};
    ObservedCancellation operation(&source);
    ObservedCancellation noSource(nullptr);
    assert(!noSource.requested() && !operation.requested());
    source.store(true, std::memory_order_relaxed);
    assert(operation.requested());
    source.store(false, std::memory_order_relaxed);
    assert(operation.requested());
    ObservedCancellation laterOperation(&source);
    assert(!laterOperation.requested());
}
#endif

void rejectsAndReleasesUnpublishedStorage()
{
    GraphicsFrameAssembler source;
    const auto grid = sparseGrid(source);
    const auto gridHandle = publishedRange(grid);
    for (const bool cancel : {false, true}) {
        auto allocator = std::make_shared<TrackingAllocator>();
        std::atomic<bool> stop{false};
        allocator->stop = cancel ? &stop : nullptr;
        allocator->failOnCall = cancel ? 0 : 2;
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);
        std::vector<std::size_t> rows{99};
        const auto result = GraphicsRangeGeometry::buildPointCloud(output, gridHandle, true, &rows, &stop);
        assert(!result && result.error() == (cancel ? GraphicsFrameError::InvalidInput : GraphicsFrameError::Capacity));
        assert(allocator->calls == (cancel ? 4U : 2U));
        assert(allocator->first && !allocator->first.alive());
        assert(rows.empty() && output.openWriteRegions() == 0);
    }

    {
        auto allocator = std::make_shared<TrackingAllocator>();
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);
        const std::atomic<bool> stop{true};
        std::vector<std::size_t> rows{99};
        const auto result = GraphicsRangeGeometry::buildPointCloud(output, gridHandle, true, &rows, &stop);
        assert(!result && result.error() == GraphicsFrameError::InvalidInput);
        assert(allocator->calls == 0 && rows.empty() && output.openWriteRegions() == 0);
    }

    GraphicsFrameContext disconnected(nullptr);
    GraphicsFrameAssembler output(disconnected);
    assert(GraphicsRangeGeometry::buildSurfaceMesh(output, gridHandle).error() == GraphicsFrameError::Disconnected);
}

PointCloudData shuffledGridCloud(GraphicsFrameAssembler& source)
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
        GraphicsFrameAssembler source;
        const auto cloud = shuffledGridCloud(source);
        sourceLife = cloud.xyz.allocation()->life();
        assert(sourceLife && sourceLife.alive());

        SurfaceMeshData mesh;
        mesh.xyz = cloud.xyz;
        mesh.coordinateUnit = GraphicsLengthUnit::Unspecified;
        // The two adjacent quads use opposite diagonals.
        mesh.triangles = samples<std::uint32_t>(source, {1, 5, 2, 1, 2, 4, 5, 3, 2, 3, 0, 2});
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);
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
    GraphicsFrameAssembler source;
    const auto cloud = shuffledGridCloud(source);
    const auto refuse = [](const auto& geometry, GraphicsFrameError error, unsigned reservations,
                          bool denyCapacity = false) {
        auto allocator = std::make_shared<TrackingAllocator>();
        if (denyCapacity) allocator->failOnCall = 1;
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);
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
PointCloudData unorganizedProjectionCloud(GraphicsFrameAssembler& source)
{
    PointCloudData cloud;
    cloud.coordinateUnit = GraphicsLengthUnit::Micrometer;
    cloud.xyz = samples<float>(source, {-4, 10, -1, -4, 10, 5, -2, 12, 3, -3.5F, 10, 4,
        -4, 10, 5, -2, 10, -0.0F, -2, 10, 0.0F});
    return cloud;
}

void projectsUnorganizedPointsWithoutRetainingTheirBacking()
{
    using namespace GraphicsRangeGeometry;
    const auto allocator = std::make_shared<TrackingAllocator>();
    GraphicsAllocationLifeRef sourceLife;
    RangeFrame retained;
    {
        GraphicsFrameAssembler source;
        const auto cloud = unorganizedProjectionCloud(source);
        sourceLife = cloud.xyz.allocation()->life();
        assert(sourceLife.alive());
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);

        const auto upper = project(output, cloud, {ProjectionPlane::XY, ProjectionSide::Positive, 1});
        const auto lower = project(output, cloud, {ProjectionPlane::XY, ProjectionSide::Negative, 1});
        assert(upper && lower);
        for (const auto* range : {&upper.value(), &lower.value()}) {
            assert(range->isValid() && range->lengthUnit == GraphicsLengthUnit::Micrometer);
            assert(range->xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical);
            assert(range->width == 3 && range->height == 3);
            assert(range->xOffset == -4 && range->yOffset == 10 && range->xScale == 1 && range->yScale == 1);
            assert(range->zScale == 1 && range->zOffset == 0);
            assert((values(range->validMask) == std::vector<std::uint8_t>{1, 1, 1, 0, 0, 0, 0, 0, 1}));
            assert(range->zValues[1] == 4 && range->zValues[2] == 0 && std::signbit(range->zValues[2]));
            assert(std::isnan(range->zValues[4]) && range->zValues[8] == 3);
        }
        assert(upper.value().zValues[0] == 5 && lower.value().zValues[0] == -1);
        const auto xz = project(output, cloud, {ProjectionPlane::XZ, ProjectionSide::Negative, 1});
        const auto yz = project(output, cloud, {ProjectionPlane::YZ, ProjectionSide::Positive, 1});
        assert(xz && yz);
        assert(xz.value().xOffset == -4 && yz.value().xOffset == 10);
        for (const auto* range : {&xz.value(), &yz.value()}) {
            assert(range->width == 3 && range->height == 7 && range->yOffset == -1);
            assert(range->validMask[14] == 1);
        }
        assert(xz.value().zValues[14] == 12 && yz.value().zValues[14] == -2);
        assert(xz.value().zValues[5] == 10 && yz.value().zValues[3] == -2);
        assert(allocator->calls == 8 && output.openWriteRegions() == 0);

        output.addRange("projected", upper.value());
        const auto published = std::move(output).publish();
        assert(published);
        retained = published.value().ranges().front().payload;
        assert(retained.zValues.allocation().get() != cloud.xyz.allocation().get());
    }
    assert(!sourceLife.alive() && retained.zValues.allocation()->state() == GraphicsAllocationState::Published);
    assert(retained.isValid() && retained.zValues[0] == 5 && std::isnan(retained.zValues[4]));
}

void rejectsPointProjectionAndReleasesReservations()
{
    using namespace GraphicsRangeGeometry;
    GraphicsFrameAssembler source;
    const auto cloud = unorganizedProjectionCloud(source);
    const auto check = [&](const PointCloudData& input, ProjectionOptions options, GraphicsFrameError error,
                           unsigned reservations, unsigned failCall = 0, bool cancelOnReserve = false,
                           bool alreadyStopped = false) {
        const auto allocator = std::make_shared<TrackingAllocator>();
        std::atomic_bool stop{alreadyStopped};
        allocator->failOnCall = failCall;
        allocator->stop = cancelOnReserve ? &stop : nullptr;
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);
        const auto result = project(output, input, options, &stop);
        assert(!result && result.error() == error);
        assert(allocator->calls == reservations && output.openWriteRegions() == 0);
        assert(!allocator->first.alive());
        assert(static_cast<bool>(allocator->first) == (reservations != 0 && failCall != 1));
    };
    auto malformed = cloud;
    malformed.xyz = samples<float>(source, {0, 1});
    check(malformed, {}, GraphicsFrameError::InvalidInput, 0);
    malformed.xyz = samples<float>(source, {-4, 10, -1, -4, 10, std::numeric_limits<float>::infinity()});
    check(malformed, {}, GraphicsFrameError::InvalidInput, 0);
    for (const double spacing : {0.0, -1.0, std::numeric_limits<double>::infinity(),
             std::numeric_limits<double>::quiet_NaN()})
        check(cloud, {ProjectionPlane::XY, ProjectionSide::Positive, spacing}, GraphicsFrameError::InvalidInput, 0);
    check(cloud, {static_cast<ProjectionPlane>(99)}, GraphicsFrameError::InvalidInput, 0);
    check(cloud, {ProjectionPlane::XY, static_cast<ProjectionSide>(99)}, GraphicsFrameError::InvalidInput, 0);
    malformed.xyz = samples<float>(source, {0, 0, 1, 2'000'000, 0, 2});
    check(malformed, {}, GraphicsFrameError::InvalidInput, 0); // One cell beyond the cap.
    malformed.xyz = samples<float>(source, {0, 0, 1, 1'999'999, 0, 2});
    check(malformed, {}, GraphicsFrameError::Capacity, 1, 1); // Exactly at the cap; asks for storage.
    check(cloud, {}, GraphicsFrameError::Capacity, 2, 2); // Z was reserved; mask was refused.
    check(cloud, {}, GraphicsFrameError::InvalidInput, 2, 0, true); // Stop during allocation.
    check(cloud, {}, GraphicsFrameError::InvalidInput, 0, 0, false, true);

    GraphicsFrameContext disconnected(nullptr);
    GraphicsFrameAssembler output(disconnected);
    assert(project(output, cloud, {}).error() == GraphicsFrameError::Disconnected);
}

}

int main()
{
    signedReferencePlaneDistanceUsesCalibratedMillimetres();
    orientedReferencePlaneFromThreeSamples();
    calibratedGeometryAndLifetime();
    cellPerimeterTriangulatesEveryValidityMask();
    centerHoleKeepsCompactSurfaceTriangles();
    preservesSignedCalibrationAndMaskedRowOrder();
#ifdef GRAPHICSENGINE_TEST_PRIVATE_RANGE_GEOMETRY
    preparesNativeSurfaceWithOriginalSamplesAndUnits();
    observedCancellationDoesNotResumeAfterReset();
#endif
    rejectsAndReleasesUnpublishedStorage();
    restoresShuffledUniformGridAndMesh();
    gridRestoreRejectsWithoutRetainingABacking();
    projectsUnorganizedPointsWithoutRetainingTheirBacking();
    rejectsPointProjectionAndReleasesReservations();
}
