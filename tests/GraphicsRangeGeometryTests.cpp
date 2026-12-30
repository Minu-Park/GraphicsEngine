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
#include "GraphicsResourceFixture.h"
#include "data/GraphicsRangeReader.h"
#include "engine/GraphicsFrameInternals.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

namespace
{
RangeSamples sparseGrid()
{
    RangeSamples grid;
    grid.width = grid.height = 3;
    grid.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    grid.lengthUnit = GraphicsLengthUnit::Micrometer;
    grid.z.scale = 2;
    grid.z.offset = -250;
    grid.xValues = {-500, -250, 0, -625, -375, -125, -750, -500, -250};
    grid.yValues = {1000, 1000, 1000, 1250, 1250, 1250,
        std::numeric_limits<float>::quiet_NaN(), 1500, 1500};
    grid.zValues = {250, 375, 500, 625, 750, 875, 1000, 1125, 1250};
    // Index 2 has finite coordinates but is masked; index 6 is unmasked but not finite.
    grid.validMask = {1, 1, 0, 1, 1, 1, 1, 1, 1};
    grid.rgb = {1, 41, 81, 2, 42, 82, 3, 43, 83, 4, 44, 84,
        5, 45, 85, 6, 46, 86, 7, 47, 87, 8, 48, 88, 9, 49, 89};
    grid.intensityValues = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    grid.intensityValidMask = {1, 0, 1, 1, 1, 1, 1, 1, 1};
    grid.confidenceValues = {10, 20, 30, 40, 50, 60, 70, 80, 90};
    grid.confidenceValidMask = {1, 1, 1, 0, 1, 1, 1, 0, 1};
    grid.intensityField = {"return-strength", "Return Strength", "count", MeasurementValueDomain::Native,
        MeasurementSampleKind::GridSample, 12};
    return grid;
}

/** The heights as they are stored. */
std::vector<float> heightsOf(const GraphicsRangeHandle& range)
{
    return storedSamples(range.frame(), range->z.samples);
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
    GraphicsPointCloudHandle cloudHandle;
    GraphicsSurfaceHandle meshHandle;
    {
        const auto gridHandle = publishedRange(sparseGrid());
        const auto heights = samplesOf(gridHandle.frame(), gridHandle->z.samples);
        sourceLife = heights.allocation()->life();
        assert(sourceLife && sourceLife.alive());

        std::vector<std::size_t> rows;
        auto points = GraphicsRangeGeometry::buildPointCloud(GraphicsFrameContext::local(), gridHandle, true, &rows);
        assert(points && (rows == std::vector<std::size_t>{0, 2, 5, 7}));
        auto surface = GraphicsRangeGeometry::buildSurfaceMesh(GraphicsFrameContext::local(), gridHandle);
        assert(surface);
        cloudHandle = std::move(points).value();
        meshHandle = std::move(surface).value();
        assert(samplesOf(cloudHandle.frame(), cloudHandle->x.samples).allocation().get() != heights.allocation().get());
    }
    assert(!sourceLife.alive());
    assert(cloudHandle.isValid() && meshHandle.isValid());
    assert(samplesOf(cloudHandle.frame(), cloudHandle->x.samples).allocation()->state()
           == GraphicsAllocationState::Published);
    const auto cloud = pointSamples(cloudHandle);
    const auto mesh = pointSamples(meshHandle);
    assert(cloud.lengthUnit == GraphicsLengthUnit::Millimeter && mesh.lengthUnit == GraphicsLengthUnit::Millimeter);
    const std::vector<float> xyz{-0.5F, 1.0F, 0.25F, -0.25F, 1.0F, 0.5F, -0.625F, 1.25F, 1.0F,
        -0.375F, 1.25F, 1.25F, -0.125F, 1.25F, 1.5F, -0.5F, 1.5F, 2.0F, -0.25F, 1.5F, 2.25F};
    assert(cloud.xyz == xyz && mesh.xyz == xyz);
    const std::vector<std::uint8_t> rgb{1, 41, 81, 2, 42, 82, 4, 44, 84, 5, 45, 85,
        6, 46, 86, 8, 48, 88, 9, 49, 89};
    assert(cloud.rgb == rgb && mesh.rgb == rgb);
    assert((mesh.triangles == std::vector<std::uint32_t>{0, 1, 3, 0, 3, 2, 1, 4, 3, 2, 3, 5, 3, 4, 6, 3, 6, 5}));
    assert(mesh.scalarFields.size() == 3 && mesh.scalarFields[0].name == "Height");
    // The heights are the Z coordinates and not a second copy of them.
    assert(meshHandle->scalarFields[0].values.samples == meshHandle->z.samples);
    assert((mesh.scalarFields[0].values == std::vector<float>{0.25F, 0.5F, 1.0F, 1.25F, 1.5F, 2.0F, 2.25F}));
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

/** Points of a Range have every measurement of it, in the same order. */
void scalarFieldsStayWithTheirPoints()
{
    RangeSamples grid(2, 2, {1.0F, std::numeric_limits<float>::quiet_NaN(), 3.0F, 4.0F});
    grid.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    grid.lengthUnit = GraphicsLengthUnit::Millimeter;
    grid.intensityValues = {5.0F, 6.0F, 7.0F, 8.0F};
    grid.scalarValues = {{"Reflectance", {10.0F, 20.0F, std::numeric_limits<float>::quiet_NaN(), 40.0F}, {"r", "Reflectance", "%"}},
                         {"Width", {0.1F, 0.2F, 0.3F, 0.4F}, {}}};
    const auto range = publishedRange(grid);
    assert(range);
    const auto check = [](const auto& points, const std::size_t first) {
        assert(points.scalarFields.size() == first + 3U && points.scalarFields[first].name == "Intensity");
        const auto& reflectance = points.scalarFields[first + 1U];
        const auto& width = points.scalarFields[first + 2U];
        assert(reflectance.name == "Reflectance" && width.name == "Width");
        assert(reflectance.descriptor.id == "r" && reflectance.descriptor.unitSymbol == "%"
               && reflectance.descriptor.sampleKind == MeasurementSampleKind::Point);
        assert(reflectance.values[0] == 10.0F && std::isnan(reflectance.values[1]) && reflectance.values[2] == 40.0F);
        assert((width.values == std::vector<float>{0.1F, 0.3F, 0.4F}));
    };
    check(pointSamples(GraphicsRangeGeometry::buildPointCloud(GraphicsFrameContext::local(), range).value()), 0U);
    check(pointSamples(GraphicsRangeGeometry::buildSurfaceMesh(GraphicsFrameContext::local(), range).value()), 1U);
}

void cellPerimeterTriangulatesEveryValidityMask()
{
    // Bits are row-major TL, TR, BL, BR. Enumerate expected compact indices
    // independently to pin the TL-to-BR diagonal and the triangle order.
    for (unsigned mask = 0; mask != 16; ++mask) {
        RangeSamples grid;
        grid.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        grid.width = grid.height = 2;
        grid.lengthUnit = GraphicsLengthUnit::Millimeter;
        grid.zValues = {3, 1, 4, 2};
        grid.validMask = {std::uint8_t(bool(mask & 1U)),
            std::uint8_t(bool(mask & 2U)), std::uint8_t(bool(mask & 4U)), std::uint8_t(bool(mask & 8U))};
        const auto mesh = GraphicsRangeGeometry::buildSurfaceMesh(GraphicsFrameContext::local(), publishedRange(grid));
        switch (mask) {
        case 0b1011:
            assert(mesh && (pointSamples(mesh.value()).triangles == std::vector<std::uint32_t>{0, 1, 2}));
            break;
        case 0b1101:
            assert(mesh && (pointSamples(mesh.value()).triangles == std::vector<std::uint32_t>{0, 2, 1}));
            break;
        case 0b1111:
            assert(mesh && (pointSamples(mesh.value()).triangles == std::vector<std::uint32_t>{0, 1, 3, 0, 3, 2}));
            break;
        default:
            assert(!mesh && mesh.error() == GraphicsFrameError::InvalidInput);
        }
    }
}

void centerHoleKeepsCompactSurfaceTriangles()
{
    RangeSamples grid;
    grid.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    grid.width = grid.height = 3;
    grid.lengthUnit = GraphicsLengthUnit::Millimeter;
    grid.zValues = {2, 3, 5, 7, 11, 13, 17, 19, 23};
    grid.validMask = {1, 1, 1, 1, 0, 1, 1, 1, 1};
    const auto mesh = GraphicsRangeGeometry::buildSurfaceMesh(GraphicsFrameContext::local(), publishedRange(grid));
    assert(mesh && mesh.value().isValid() && mesh.value()->pointCount == 8);
    assert((pointSamples(mesh.value()).scalarFields[0].values == std::vector<float>{2, 3, 5, 7, 13, 17, 19, 23}));
    assert((pointSamples(mesh.value()).triangles == std::vector<std::uint32_t>{1, 2, 4, 3, 6, 5}));
}

void preservesSignedCalibrationAndMaskedRowOrder()
{
    RangeSamples grid;
    grid.width = 2;
    grid.height = 3;
    grid.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    grid.lengthUnit = GraphicsLengthUnit::Micrometer;
    grid.z.scale = -2;
    grid.z.offset = 3000;
    // Explicit coordinates are not sorted: row 0 moves left and downward,
    // row 2 reverses both directions. The middle row has no valid geometry.
    grid.xValues = {-500, -1250, 0, 0, -1750, 250};
    grid.yValues = {500, -250, 0, 0, -1500, -750};
    grid.zValues = {500, 1000, 1500, 2000, 2500, 3000};
    grid.validMask = {1, 1, 0, 0, 1, 1};
    grid.rgb = {11, 12, 13, 21, 22, 23, 31, 32, 33,
        41, 42, 43, 51, 52, 53, 61, 62, 63};

    const auto gridHandle = publishedRange(grid);
    std::vector<std::size_t> rows;
    const auto points = GraphicsRangeGeometry::buildPointCloud(GraphicsFrameContext::local(), gridHandle, true, &rows);
    assert(points && (rows == std::vector<std::size_t>{0, 2, 2, 4}));
    const auto cloud = pointSamples(points.value());
    assert(cloud.lengthUnit == GraphicsLengthUnit::Millimeter);
    assert((cloud.xyz == std::vector<float>{-0.5F, 0.5F, 2.0F, -1.25F, -0.25F, 1.0F,
        -1.75F, -1.5F, -2.0F, 0.25F, -0.75F, -3.0F}));
    assert((cloud.rgb == std::vector<std::uint8_t>{11, 12, 13, 21, 22, 23, 51, 52, 53, 61, 62, 63}));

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
    RangeSamples frame;
    frame.width = 3;
    frame.height = 2;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.z.scale = 2;
    frame.z.offset = -1000;
    frame.zValues = {500, 9999, 1000, 1500, 2000, 2500};
    frame.validMask = {1, 0, 1, 1, 1, 1};
    frame.intensityValues = {20, 999, 22, 70, 24, 25};
    frame.intensityValidMask = {1, 1, 1, 0, 1, 1};
    frame.confidenceValues = {10, 999, 30, 40, 50, 60};
    frame.rgb = {1,2,3, 4,5,6, 7,8,9, 10,11,12, 13,14,15, 16,17,18};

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
    frame.xValues = {-1000, 1000, 2000, -4000, 5000, 6000};
    frame.yValues = {-2000, 0, 0, 3000, 4000, 5000};
    const auto physical = prepareRangeSurface(publishedRange(frame), pixels->topology);
    assert(physical && physical->topology != pixels->topology && physical->topology->explicitCoordinates);
    assert((physical->xyz == std::vector<float>{-1,-2,0, 2,0,1, -4,3,2, 5,4,3, 6,5,4}));
    const auto sample = physical->topology->validIndices[2];
    assert(sample == 3 && physical->topology->pointIds[sample] == 2);
    assert(frame.zValues[sample] == 1500);

    // Reuse does not substitute stale measurement values. When a hole closes,
    // this source sample changes point ID, but not its row-major identity.
    frame.zValues = {500, 9999, 1000, 3500, 2000, 2500};
    const auto updated = prepareRangeSurface(publishedRange(frame), physical->topology);
    assert(updated && updated->topology == physical->topology);
    assert(updated->heights[2] == 6 && physical->heights[2] == 2);
    frame.validMask = {1, 1, 1, 1, 1, 1};
    const auto filled = prepareRangeSurface(publishedRange(frame), updated->topology);
    assert(filled && filled->topology != updated->topology);
    assert(filled->topology->validIndices[3] == sample && filled->topology->pointIds[sample] == 3);
}

/** A position far from the origin keeps the nanometres that `float` would lose, from the grid to the cloud. */
void preciseCoordinatesSurviveDerivation()
{
    const double far = 1'000'000.0; // One metre in micrometres; a float there has steps of 0.0625.
    std::vector<double> x(4), y(4), z(4);
    for (std::size_t i = 0; i < 4U; ++i)
    {
        x[i] = far + 0.001 * static_cast<double>(i % 2U);
        y[i] = far + 0.001 * static_cast<double>(i / 2U);
        z[i] = far + 0.001 * static_cast<double>(i);
    }
    GraphicsFrameBuilder source;
    const auto range = source.addRange("range", 2, 2);
    range.addX(x.data());
    range.addY(y.data());
    range.addZ(z.data());
    range->lengthUnit = GraphicsLengthUnit::Micrometer;
    auto published = source.publish();
    assert(published);
    const GraphicsFrame frame = std::move(published).value();

    const GraphicsRangeHandle grid(frame, frame.ranges()[0]);
    const auto cloud = GraphicsRangeGeometry::buildPointCloud(GraphicsFrameContext::local(), grid);
    assert(cloud && cloud.value()->pointCount == 4U && cloud.value()->lengthUnit == GraphicsLengthUnit::Millimeter);
    const auto near = [](const std::optional<double> millimetres, const double micrometres) {
        return millimetres && std::abs(*millimetres * 1000.0 - micrometres) < 1e-6;
    };
    const auto cx = cloud.value().frame().read(cloud.value()->x), cy = cloud.value().frame().read(cloud.value()->y),
               cz = cloud.value().frame().read(cloud.value()->z);
    for (int i = 0; i < 4; ++i)
    {
        const auto at = static_cast<std::size_t>(i);
        assert(near(cx.physical(i, 0), x[at]) && near(cy.physical(i, 0), y[at]) && near(cz.physical(i, 0), z[at]));
    }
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
    const auto gridHandle = publishedRange(sparseGrid());
    for (const bool cancel : {false, true}) {
        auto allocator = std::make_shared<TrackingAllocator>();
        std::atomic<bool> stop{false};
        allocator->stop = cancel ? &stop : nullptr;
        allocator->failOnCall = cancel ? 0 : 2;
        GraphicsFrameContext context(allocator);
        std::vector<std::size_t> rows{99};
        const auto result = GraphicsRangeGeometry::buildPointCloud(context, gridHandle, true, &rows, &stop);
        assert(!result && result.error() == (cancel ? GraphicsFrameError::InvalidInput : GraphicsFrameError::Capacity));
        // Positions, colors, and the numbers and the validity of two fields.
        assert(allocator->calls == (cancel ? 6U : 2U));
        assert(allocator->first && !allocator->first.alive());
        assert(rows.empty());
    }

    {
        auto allocator = std::make_shared<TrackingAllocator>();
        GraphicsFrameContext context(allocator);
        const std::atomic<bool> stop{true};
        std::vector<std::size_t> rows{99};
        const auto result = GraphicsRangeGeometry::buildPointCloud(context, gridHandle, true, &rows, &stop);
        assert(!result && result.error() == GraphicsFrameError::InvalidInput);
        assert(allocator->calls == 0 && rows.empty());
    }

    GraphicsFrameContext disconnected(nullptr);
    assert(GraphicsRangeGeometry::buildSurfaceMesh(disconnected, gridHandle).error() == GraphicsFrameError::Disconnected);
}

CloudSamples shuffledGridCloud()
{
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Nanometer;
    // Input order is unrelated to grid order. Float32 0.2 is not the exact
    // midpoint of stored 0.1 and 0.3, and the final sample is a duplicate.
    cloud.xyz = {0.3F, 14, 60, 0.1F, 10, 10, 0.2F, 14, 50, 0.3F, 10, 30,
                 0.1F, 14, 40, 0.2F, 10, 20, 0.1F, 10, 10};
    return cloud;
}

void restoresShuffledUniformGridAndMesh()
{
    GraphicsAllocationLifeRef sourceLife;
    GraphicsRangeHandle cloudRange, meshRange;
    const auto allocator = std::make_shared<TrackingAllocator>();
    {
        const auto cloud = publishedPoints(shuffledGridCloud());
        sourceLife = samplesOf(cloud.frame(), cloud->x.samples).allocation()->life();
        assert(sourceLife && sourceLife.alive());

        SurfaceSamples surface;
        surface.xyz = shuffledGridCloud().xyz;
        // The two adjacent quads use opposite diagonals.
        surface.triangles = {1, 5, 2, 1, 2, 4, 5, 3, 2, 3, 0, 2};
        const auto mesh = publishedPoints(surface);
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);
        auto restoredCloud = GraphicsRangeGeometry::restoreGrid(output, cloud);
        auto restoredMesh = GraphicsRangeGeometry::restoreGrid(output, mesh);
        assert(restoredCloud && restoredMesh && allocator->calls == 2 && output.openWriteRegions() == 0);
        addGraphicsRange(output, "cloud", std::move(restoredCloud).value(), {});
        addGraphicsRange(output, "mesh", std::move(restoredMesh).value(), {});
        auto published = std::move(output).publish();
        assert(published);
        cloudRange = GraphicsRangeHandle(published.value(), published.value().ranges()[0]);
        meshRange = GraphicsRangeHandle(published.value(), published.value().ranges()[1]);
    }
    assert(!sourceLife.alive());
    assert(cloudRange->lengthUnit == GraphicsLengthUnit::Nanometer);
    assert(meshRange->lengthUnit == GraphicsLengthUnit::Unspecified);
    for (const auto& grid : {cloudRange, meshRange}) {
        assert(grid->isValid() && grid->xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical);
        assert(grid->width == 3 && grid->height == 2 && !grid->z.validity);
        assert(grid->xOffset == static_cast<double>(0.1F) && grid->yOffset == 10);
        assert(grid->xScale == (static_cast<double>(0.3F) - static_cast<double>(0.1F)) / 2 && grid->yScale == 4);
        assert(grid->z.scale == 1 && grid->z.offset == 0);
        assert((heightsOf(grid) == std::vector<float>{10, 20, 30, 40, 50, 60}));
    }
}

void gridRestoreRejectsWithoutRetainingABacking()
{
    const auto cloud = shuffledGridCloud();
    const auto refuse = [](const auto& samples, GraphicsFrameError error, unsigned reservations,
                          bool denyCapacity = false) {
        auto allocator = std::make_shared<TrackingAllocator>();
        if (denyCapacity) allocator->failOnCall = 1;
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);
        const auto restored = GraphicsRangeGeometry::restoreGrid(output, publishedPoints(samples));
        assert(!restored && restored.error() == error);
        assert(allocator->calls == reservations && !allocator->first.alive() && output.openWriteRegions() == 0);
        assert(static_cast<bool>(allocator->first) == (reservations != 0 && !denyCapacity));
    };
    const auto invalid = [&](std::vector<float> xyz, unsigned reservations) {
        auto invalidCloud = cloud;
        invalidCloud.xyz = std::move(xyz);
        refuse(invalidCloud, GraphicsFrameError::InvalidInput, reservations);
    };
    auto conflict = cloud.xyz;
    conflict.back() = 11;
    invalid(std::move(conflict), 0); // A second height for one location.
    auto hole = cloud.xyz;
    hole.erase(hole.begin() + 15, hole.begin() + 18); // Remove a unique point while the duplicate remains.
    invalid(std::move(hole), 0);
    auto irregular = cloud.xyz;
    irregular[6] = irregular[15] = 0.21F;
    invalid(std::move(irregular), 0);

    SurfaceSamples mesh;
    mesh.xyz = cloud.xyz;
    mesh.triangles = {1, 5, 2, 1, 2, 4, 5, 3, 2, 5, 3, 2};
    refuse(mesh, GraphicsFrameError::InvalidInput, 0); // Duplicate triangle does not tile its cell.
    refuse(cloud, GraphicsFrameError::Capacity, 1, true);
}

/** One field in two frames: the type, the bits, the calibration and, for the places that belong together, every number. */
void sameField(const GraphicsFrame& frame, const GraphicsField& field, const GraphicsFrame& copyFrame, const GraphicsField& copy,
               const std::vector<int>& places, const int copyWidth)
{
    const auto from = frame.read(field), to = copyFrame.read(copy);
    assert(from && to);
    const GraphicsChannel& original = from.samples().channel();
    const GraphicsChannel& copied = to.samples().channel();
    assert(copied.type == original.type && copied.bits == original.bits);
    assert(copy.scale == field.scale && copy.offset == field.offset && copy.invalidValue == field.invalidValue);
    for (std::size_t index = 0U; index < places.size(); ++index)
    {
        const int place = places[index], column = place % from.width(), row = place / from.width();
        const int copyColumn = static_cast<int>(index) % copyWidth, copyRow = static_cast<int>(index) / copyWidth;
        const auto value = from.physical(column, row);
        assert(to.physical(copyColumn, copyRow) == value);
        if (value) assert(to.samples().exactValue(copyColumn, copyRow) == from.samples().exactValue(column, row));
    }
}

/** Every measurement of a complete grid belongs to one cell, in whatever order the points are. */
void restoredGridHasEverythingThatThePointsHave()
{
    // Cell of each point in a grid of 3 x 2. The last point repeats the one of cell 2.
    constexpr std::array<int, 7> cells{4, 0, 5, 2, 1, 3, 2};
    constexpr std::array<double, 3> columns{1'000'000.0, 1'000'001.0005, 1'000'002.0};
    const std::vector<int> pointOfCell{1, 4, 3, 5, 0, 2};
    std::array<double, 21> xyz{};
    std::array<std::uint8_t, 21> rgb{};
    std::array<std::uint64_t, 7> counts{};
    std::array<std::int16_t, 7> widths{};
    std::array<std::uint16_t, 7> intensity{};
    std::array<std::uint8_t, 7> intensityValidity{};
    std::array<float, 7> confidence{}, conflicting{};
    std::array<double, 7> heights{};
    for (std::size_t point = 0U; point < cells.size(); ++point)
    {
        const int cell = cells[point];
        xyz[point * 3U] = columns[static_cast<std::size_t>(cell % 3)];
        xyz[point * 3U + 1U] = cell / 3;
        xyz[point * 3U + 2U] = heights[point] = 0.1 * cell;
        for (int color = 0; color < 3; ++color)
            rgb[point * 3U + static_cast<std::size_t>(color)] = static_cast<std::uint8_t>(cell * 10 + color);
        counts[point] = std::numeric_limits<std::uint64_t>::max() - static_cast<std::uint64_t>(cell);
        widths[point] = cell == 3 ? std::int16_t{-32768} : static_cast<std::int16_t>(cell - 2);
        intensity[point] = static_cast<std::uint16_t>(100 * cell);
        intensityValidity[point] = cell == 2 ? 0U : 1U;
        confidence[point] = 0.1F * static_cast<float>(cell);
        conflicting[point] = static_cast<float>(point);
    }
    const auto check = [&](const auto& addTo) {
        GraphicsFrameBuilder source;
        const auto points = addTo(source);
        points->lengthUnit = GraphicsLengthUnit::Millimeter;
        points.addXyz(xyz.data());
        points.addColor(rgb.data());
        points.addScalarField("Height", heights.data());
        points.addScalarField("counts", counts.data());
        points.addScalarField("width", widths.data(),
                              {"vendor.width", "Width", "um", MeasurementValueDomain::Calibrated, MeasurementSampleKind::Point, 14});
        points->scalarFields.back().values.scale = 0.01;
        points->scalarFields.back().values.offset = 5.0;
        points->scalarFields.back().values.invalidValue = -32768;
        points.addScalarField("Intensity", intensity.data(),
                              {"laser", "Laser", "", MeasurementValueDomain::Decoded, MeasurementSampleKind::Point, 12});
        points.addValidity(points->scalarFields.back().values, intensityValidity.data());
        points.addScalarField("Confidence", confidence.data());
        points.addScalarField("conflicting", conflicting.data());
        points.addScalarField("echo", confidence.data());
        const auto published = source.publish();
        assert(published);
        return published.value();
    };
    const GraphicsFrame cloudFrame = check([](GraphicsFrameBuilder& builder) { return builder.addPointCloud("points", 7U); });
    const GraphicsFrame meshFrame = check([](GraphicsFrameBuilder& builder) {
        const auto mesh = builder.addSurface("points", 7U, 4U);
        static constexpr std::array<std::uint32_t, 12> triangles{1, 4, 0, 1, 0, 5, 4, 3, 2, 4, 2, 0};
        mesh.addTriangles(triangles.data());
        return mesh;
    });
    const auto verify = [&](const GraphicsFrame& frame, const auto& resource) {
        GraphicsFrameAssembler output;
        auto grid = GraphicsRangeGeometry::restoreGrid(
            output, GraphicsResourceHandle<std::decay_t<decltype(resource.payload)>>(frame, resource));
        assert(grid);
        assert(output.openWriteRegions() == 0);
        addGraphicsRange(output, "range", std::move(grid).value(), {});
        const auto published = std::move(output).publish();
        assert(published);
        const GraphicsFrame& made = published.value();
        const RangeFrame& range = made.ranges().front().payload;
        const GraphicsPointSet& points = resource.payload;
        assert(range.width == 3 && range.height == 2 && range.lengthUnit == GraphicsLengthUnit::Millimeter);
        // The columns are a grid, but not one whose steps are all equal.
        assert(range.xyCoordinateMode == RangeFrameXYCoordinateMode::ExplicitXY);
        const auto same = [&](const GraphicsField& field, const GraphicsField& copy) {
            sameField(frame, field, made, copy, pointOfCell, 3);
        };
        same(points.x, range.x);
        same(points.y, range.y);
        same(points.z, range.z);
        same({points.color.red}, {range.color.red});
        same({points.color.green}, {range.color.green});
        same({points.color.blue}, {range.color.blue});
        same(points.scalarFields[3].values, range.intensity);
        same(points.scalarFields[4].values, range.confidence);
        assert(range.intensity.validity && !made.read(range.intensity).physical(2, 0));
        assert(range.intensityField.id == "laser" && range.intensityField.bitsPerSample == 12
               && range.intensityField.sampleKind == MeasurementSampleKind::GridSample);
        // Coincident Height is independent, and `conflicting` has two values for one cell.
        assert(range.scalarFields.size() == 4U);
        assert(range.scalarFields[0].name == "Height_" && range.scalarFields[1].name == "counts"
            && range.scalarFields[2].name == "width" && range.scalarFields[3].name == "echo");
        same(points.scalarFields[0].values, range.scalarFields[0].values);
        same(points.scalarFields[1].values, range.scalarFields[1].values);
        same(points.scalarFields[2].values, range.scalarFields[2].values);
        same(points.scalarFields[6].values, range.scalarFields[3].values);
        assert(!made.read(range.scalarFields[2].values).physical(0, 1));
        const MeasurementFieldDescriptor& width = range.scalarFields[2].descriptor;
        assert(width.id == "vendor.width" && width.displayName == "Width" && width.unitSymbol == "um"
               && width.domain == MeasurementValueDomain::Calibrated && width.bitsPerSample == 14
               && width.sampleKind == MeasurementSampleKind::GridSample);
    };
    verify(cloudFrame, cloudFrame.pointClouds().front());
    verify(meshFrame, meshFrame.surfaces().front());

    // Another quantity with the name that a Range has for Z.
    CloudSamples cloud;
    cloud.xyz = {0, 0, 1, 1, 0, 2, 0, 1, 3, 1, 1, 4};
    cloud.scalarFields = {{"Height", {5, 6, 7, 8}, {}}};
    GraphicsFrameAssembler output;
    const auto grid = GraphicsRangeGeometry::restoreGrid(output, publishedPoints(cloud));
    assert(grid && grid.value().range.scalarFields.size() == 1U && grid.value().range.scalarFields[0].name == "Height_");
}

/** A name or the values of Z do not establish that a scalar field is the same measurement. */
void restoredHeightKeepsIndependentContract()
{
    const std::array<std::int16_t, 12> xyz{0, 0, 10, 1, 0, 20, 0, 1, 30, 1, 1, 40};
    const std::array<std::uint16_t, 4> coincident{10, 20, 30, 40};
    const std::array<std::uint8_t, 4> validity{1, 1, 0, 1};
    const std::array<std::uint32_t, 6> triangles{0, 1, 3, 0, 3, 2};
    const auto check = [&](const auto& addPoints, bool mesh, int variant) {
        GraphicsFrameBuilder source;
        const auto points = addPoints(source);
        points->lengthUnit = GraphicsLengthUnit::Millimeter;
        points.addXyz(xyz.data());
        const MeasurementFieldDescriptor canonical{"height", "Height", "mm", MeasurementValueDomain::Calibrated,
                                                    MeasurementSampleKind::Point, 0};
        if (variant == 4)
            points.addScalarField("Height", coincident.data(), {"vendor.height", "Independent height", "um",
                MeasurementValueDomain::Native, MeasurementSampleKind::Point, 16});
        else
        {
            points->scalarFields.push_back({"Height", points->z, canonical});
            auto& height = points->scalarFields.back();
            if (variant == 0) { height.values.scale = 2.; height.values.offset = 1.; }
            if (variant == 1) height.values.invalidValue = 20;
            if (variant == 2) points.addValidity(height.values, validity.data());
            if (variant == 3) { height.descriptor.id = "vendor.height"; height.descriptor.unitSymbol = "um"; }
            if (variant == 6) height.descriptor = {};
        }
        // Force a collision of the restored name without giving up either measurement.
        points.addScalarField("Height_", coincident.data());
        const auto published = source.publish();
        assert(published);
        const auto verify = [&](const auto& resource) {
            const auto& frame = published.value();
            GraphicsFrameAssembler output;
            auto grid = GraphicsRangeGeometry::restoreGrid(output,
                GraphicsResourceHandle<std::decay_t<decltype(resource.payload)>>(frame, resource));
            assert(grid);
            addGraphicsRange(output, "range", std::move(grid).value(), {});
            const auto made = std::move(output).publish();
            assert(made);
            const auto& range = made.value().ranges().front().payload;
            assert(range.width == 2 && range.height == 2);
            const auto& original = resource.payload;
            sameField(frame, original.z, made.value(), range.z, {0, 1, 2, 3}, 2);
            if (variant >= 5)
            {
                assert(range.scalarFields.size() == 1 && range.scalarFields[0].name == "Height_");
                return;
            }
            assert(range.scalarFields.size() == 2);
            const auto& independent = range.scalarFields[0];
            assert(independent.name == "Height_" && range.scalarFields[1].name == "Height__");
            sameField(frame, original.scalarFields[0].values, made.value(), independent.values, {0, 1, 2, 3}, 2);
            const auto& originalDescriptor = original.scalarFields[0].descriptor;
            assert(independent.descriptor.id == originalDescriptor.id
                && independent.descriptor.displayName == originalDescriptor.displayName
                && independent.descriptor.unitSymbol == originalDescriptor.unitSymbol
                && independent.descriptor.domain == originalDescriptor.domain
                && independent.descriptor.bitsPerSample == originalDescriptor.bitsPerSample
                && independent.descriptor.sampleKind == MeasurementSampleKind::GridSample);
            const auto height = made.value().read(independent.values);
            if (variant == 0) assert(height.physical(0, 0) == 21. && height.physical(1, 1) == 81.);
            if (variant == 1) assert(!height.physical(1, 0) && height.physical(0, 1) == 30.
                && height.samples().exactValue(1, 0) == GraphicsNumber(20) && !independent.values.validity);
            if (variant == 2) assert(height.physical(1, 0) == 20. && !height.physical(0, 1)
                && height.samples().exactValue(0, 1) == GraphicsNumber(30) && independent.values.validity);
        };
        if (mesh) verify(published.value().surfaces().front());
        else verify(published.value().pointClouds().front());
    };
    for (int variant = 0; variant <= 6; ++variant)
    {
        check([](GraphicsFrameBuilder& source) { return source.addPointCloud("points", 4); }, false, variant);
        check([&](GraphicsFrameBuilder& source) {
            auto points = source.addSurface("points", 4, 2);
            points.addTriangles(triangles.data());
            return points;
        }, true, variant);
    }

    // The actual Range-derived Surface still has only the canonical synthetic alias of Z.
    RangeSamples range;
    range.width = range.height = 2;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.zValues = {10, 20, 30, 40};
    const auto mesh = GraphicsRangeGeometry::buildSurfaceMesh(GraphicsFrameContext::local(), publishedRange(range));
    assert(mesh && mesh.value()->scalarFields.size() == 1);
    GraphicsFrameAssembler output;
    auto restored = GraphicsRangeGeometry::restoreGrid(output, mesh.value());
    assert(restored && restored.value().range.scalarFields.empty());
}

/** A producer's measured zero is not the color of an unreceived sample. */
void restoredColorKeepsMissingSamplesDistinct()
{
    const std::array<double, 12> ordered{0, 0, 10, 1, 0, 20, 0, 1, 30, 1, 1, 40};
    const std::array<double, 12> shuffled{0, 0, 10, 0, 1, 30, 1, 1, 40, 1, 0, 20};
    const std::array<std::uint8_t, 4> red{0, 11, 12, 0}, green{20, 20, 20, 20}, blue{30, 30, 30, 30};
    const std::array<std::uint32_t, 6> orderedTriangles{0, 1, 3, 0, 3, 2};
    const std::array<std::uint32_t, 6> shuffledTriangles{0, 3, 2, 0, 2, 1};
    const auto check = [&](const auto& addPoints, bool mesh, bool reorder, bool incomplete) {
        GraphicsFrameBuilder source;
        auto points = addPoints(source);
        points.addXyz((reorder ? shuffled : ordered).data());
        GraphicsSampleComponentLayout layout;
        layout.extent = GraphicsSampleExtent{4, 1};
        layout.parts.resize(1);
        auto& channel = layout.channels.emplace_back();
        channel.type = GraphicsSampleType::Unsigned;
        channel.bits = 8;
        channel.position.emplace();
        channel.position->groupStepBits = 8;
        channel.position->rowStepBits = 32;
        (void)source.addSourceComponent("red", layout, {{red.data(), incomplete ? 3U : 4U}});
        (void)source.addSourceComponent("green", layout, {{green.data(), green.size()}});
        (void)source.addSourceComponent("blue", layout, {{blue.data(), blue.size()}});
        points->color = {{"red", 0}, {"green", 0}, {"blue", 0}};
        const auto published = source.publish();
        assert(published);
        const auto verify = [&](const auto& resource) {
            const auto& frame = published.value();
            const auto original = frame.read(resource.payload.color.red);
            assert(original.value(0, 0) == 0. && original.value(3, 0).has_value() == !incomplete);
            GraphicsFrameAssembler output;
            auto grid = GraphicsRangeGeometry::restoreGrid(output,
                GraphicsResourceHandle<std::decay_t<decltype(resource.payload)>>(frame, resource));
            assert(original.value(0, 0) == 0. && original.value(3, 0).has_value() == !incomplete);
            if (reorder && incomplete)
            {
                // The missing red lands in the middle; the integer RGB grid has no per-channel validity field.
                assert(!grid && grid.error() == GraphicsFrameError::InvalidInput && !grid.reason().empty());
                assert(output.openWriteRegions() == 0);
                return;
            }
            assert(grid);
            addGraphicsRange(output, "range", std::move(grid).value(), {});
            auto made = std::move(output).publish();
            assert(made);
            const auto& range = made.value().ranges().front().payload;
            assert(range.color && range.width == 2 && range.height == 2);
            sameField(frame, {resource.payload.color.red}, made.value(), {range.color.red},
                      reorder ? std::vector<int>{0, 3, 1, 2} : std::vector<int>{0, 1, 2, 3}, 2);
            sameField(frame, {resource.payload.color.green}, made.value(), {range.color.green},
                      {0, 1, 2, 3}, 2);
            sameField(frame, {resource.payload.color.blue}, made.value(), {range.color.blue},
                      {0, 1, 2, 3}, 2);
            const GraphicsColorReader color(made.value(), range.color);
            assert(color.at(0, 0) && color.samples(0).value(0, 0) == 0.);
            assert(static_cast<bool>(color.at(1, 1)) == !incomplete);
            if (incomplete) assert(!color.samples(0).value(1, 1) && color.samples(1).value(1, 1) == 20.);
        };
        if (mesh) verify(published.value().surfaces().front());
        else verify(published.value().pointClouds().front());
    };
    for (bool reorder : {false, true}) for (bool incomplete : {false, true})
    {
        check([](GraphicsFrameBuilder& source) { return source.addPointCloud("points", 4); }, false, reorder, incomplete);
        check([&](GraphicsFrameBuilder& source) {
            auto points = source.addSurface("points", 4, 2);
            points.addTriangles((reorder ? shuffledTriangles : orderedTriangles).data());
            return points;
        }, true, reorder, incomplete);
    }

    // Floating-point colors can express a missing value at any grid location as NaN.
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const std::array<float, 12> colors{0.f, .2f, .3f, .1f, .2f, .3f, .2f, .2f, .3f, nan, .2f, .3f};
    GraphicsFrameBuilder source;
    auto points = source.addPointCloud("points", 4);
    points.addXyz(shuffled.data());
    points.addColor(colors.data());
    auto published = source.publish();
    assert(published);
    GraphicsFrameAssembler output;
    auto grid = GraphicsRangeGeometry::restoreGrid(output, GraphicsPointCloudHandle(published.value(),
        published.value().pointClouds().front()));
    assert(grid);
    addGraphicsRange(output, "range", std::move(grid).value(), {});
    auto made = std::move(output).publish();
    assert(made);
    const GraphicsColorReader color(made.value(), made.value().ranges().front().payload.color);
    assert(color.at(0, 0) && color.samples(0).value(0, 0) == 0.);
    assert(!color.at(1, 0) && std::isnan(color.samples(0).value(1, 0).value()));
    assert(color.at(0, 1) && color.at(1, 1));
}

/** Steps are equal only within the rounding of the stored type. A grid that is not has its original coordinates. */
void restoredCoordinatesAreTheOriginalOnes()
{
    const auto check = [](const auto& columns, const bool uniform) {
        using Number = typename std::decay_t<decltype(columns)>::value_type;
        std::vector<Number> xyz;
        for (int row = 0; row < 2; ++row)
            for (const Number column : columns) xyz.insert(xyz.end(), {column, static_cast<Number>(row), Number(1)});
        GraphicsFrameBuilder source;
        source.addPointCloud("points", xyz.size() / 3U).addXyz(xyz.data());
        const auto published = source.publish();
        assert(published);
        GraphicsFrameAssembler output;
        auto grid = GraphicsRangeGeometry::restoreGrid(
            output, GraphicsPointCloudHandle(published.value(), published.value().pointClouds().front()));
        assert(grid);
        addGraphicsRange(output, "range", std::move(grid).value(), {});
        const auto made = std::move(output).publish();
        assert(made);
        const RangeFrame& range = made.value().ranges().front().payload;
        assert((range.xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical) == uniform);
        const GraphicsRangeReader reader(GraphicsRangeHandle(made.value(), made.value().ranges().front()));
        for (std::size_t i = 0U; i < columns.size(); ++i)
        {
            const double x = reader.physicalXY(static_cast<int>(i), 1, range.lengthUnit).x;
            // A uniform grid gives the number that its type stores, except for the last digit of it.
            const double rounding = uniform ? 4.0 * std::numeric_limits<Number>::epsilon() * std::abs(columns.back()) : 0.0;
            assert(std::abs(x - static_cast<double>(columns[i])) <= rounding);
        }
    };
    check(std::array<double, 4>{0.0, 0.1, 0.2, 0.3}, true);
    check(std::array<double, 3>{1'000'000.0, 1'000'001.0, 1'000'002.0}, true);
    check(std::array<double, 3>{1'000'000.0, 1'000'001.0005, 1'000'002.0}, false);
    check(std::array<float, 4>{0.0F, 0.1F, 0.2F, 0.3F}, true);
    check(std::array<float, 3>{1000.0F, 1000.1F, 1000.2F}, true);
}

/** Points of a Range keep the stored numbers of its fields, also of packed samples and of ones that never arrived. */
void derivedPointsKeepTheStoredFields()
{
    constexpr std::uint64_t kLargest = std::numeric_limits<std::uint64_t>::max();
    constexpr std::array<float, 4> z{1, 2, 3, 4};
    constexpr std::array<std::int16_t, 4> width{-32768, 5, 6, 7};
    constexpr std::array<std::uint8_t, 4> widthValidity{1, 1, 0, 1};
    constexpr std::array<std::uint64_t, 4> counts{kLargest, kLargest - 1U, 1U, 0U};
    constexpr std::array<std::uint8_t, 6> packed{0x21, 0x43, 0x65, 0x87, 0xA9, 0xCB};
    GraphicsFrameBuilder source;
    const auto component = [&](const char* const id, const std::uint16_t bits, const std::uint64_t step, const auto* data,
                               const std::size_t bytes) {
        GraphicsSampleComponentLayout layout;
        layout.extent = GraphicsSampleExtent{2U, 2U};
        layout.parts.resize(1U);
        auto& channel = layout.channels.emplace_back();
        channel.type = GraphicsSampleType::Unsigned;
        channel.bits = bits;
        channel.position.emplace();
        channel.position->groupStepBits = step;
        channel.position->rowStepBits = 2 * step;
        (void)source.addSourceComponent(id, layout, {{reinterpret_cast<const std::uint8_t*>(data), bytes}});
    };
    component("packed", 12U, 12U, packed.data(), packed.size());
    component("cut", 64U, 64U, counts.data(), 24U);
    const auto range = source.addRange("range", 2, 2);
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.addZ(z.data());
    range->intensity.samples = {"packed", 0U};
    range->confidence.samples = {"cut", 0U};
    range.addScalarField("width", width.data());
    auto& field = range->scalarFields.back().values;
    field.scale = 0.01;
    field.offset = 5.0;
    field.invalidValue = -32768;
    range.addValidity(field, widthValidity.data());
    const auto published = source.publish();
    assert(published);
    const GraphicsFrame& frame = published.value();
    const GraphicsRangeHandle grid(frame, frame.ranges().front());
    const auto check = [&](const auto& result, const std::size_t first) {
        assert(result && result.value()->scalarFields.size() == first + 3U);
        const auto& points = result.value();
        const std::vector<int> all{0, 1, 2, 3};
        sameField(frame, grid->intensity, points.frame(), points->scalarFields[first].values, all, 4);
        sameField(frame, grid->confidence, points.frame(), points->scalarFields[first + 1U].values, all, 4);
        sameField(frame, grid->scalarFields[0].values, points.frame(), points->scalarFields[first + 2U].values, all, 4);
        // An integer has no number for a missing sample.
        const auto cut = points.frame().read(points->scalarFields[first + 1U].values);
        assert(cut.physical(2, 0) && !cut.physical(3, 0));
        assert(!points->scalarFields[first].values.validity);
    };
    check(GraphicsRangeGeometry::buildPointCloud(GraphicsFrameContext::local(), grid), 0U);
    check(GraphicsRangeGeometry::buildSurfaceMesh(GraphicsFrameContext::local(), grid), 1U);
}

CloudSamples unorganizedProjectionCloud()
{
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Micrometer;
    cloud.xyz = {-4, 10, -1, -4, 10, 5, -2, 12, 3, -3.5F, 10, 4,
        -4, 10, 5, -2, 10, -0.0F, -2, 10, 0.0F};
    return cloud;
}

void projectsUnorganizedPointsWithoutRetainingTheirBacking()
{
    using namespace GraphicsRangeGeometry;
    const auto allocator = std::make_shared<TrackingAllocator>();
    GraphicsAllocationLifeRef sourceLife;
    GraphicsRangeHandle retained;
    {
        const auto cloud = publishedPoints(unorganizedProjectionCloud());
        const auto points = samplesOf(cloud.frame(), cloud->x.samples);
        sourceLife = points.allocation()->life();
        assert(sourceLife.alive());
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);

        const auto upper = project(output, cloud, {ProjectionPlane::XY, ProjectionSide::Positive, 1});
        const auto lower = project(output, cloud, {ProjectionPlane::XY, ProjectionSide::Negative, 1});
        assert(upper && lower);
        for (const auto* grid : {&upper.value(), &lower.value()}) {
            const auto* const range = &grid->range;
            assert(range->lengthUnit == GraphicsLengthUnit::Micrometer);
            assert(range->xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical);
            assert(range->width == 3 && range->height == 3);
            assert(range->xOffset == -4 && range->yOffset == 10 && range->xScale == 1 && range->yScale == 1);
            assert(range->z.scale == 1 && range->z.offset == 0);
            assert(grid->size() == 9U && grid->height(1) == 4 && grid->height(2) == 0 && std::signbit(grid->height(2)));
            for (std::size_t empty = 3; empty != 8; ++empty) assert(std::isnan(grid->height(empty)));
            assert(grid->height(8) == 3);
        }
        assert(upper.value().height(0) == 5 && lower.value().height(0) == -1);
        const auto xz = project(output, cloud, {ProjectionPlane::XZ, ProjectionSide::Negative, 1});
        const auto yz = project(output, cloud, {ProjectionPlane::YZ, ProjectionSide::Positive, 1});
        assert(xz && yz);
        assert(xz.value().range.xOffset == -4 && yz.value().range.xOffset == 10);
        for (const auto* grid : {&xz.value(), &yz.value()})
            assert(grid->range.width == 3 && grid->range.height == 7 && grid->range.yOffset == -1);
        assert(xz.value().height(14) == 12 && yz.value().height(14) == -2);
        assert(xz.value().height(5) == 10 && yz.value().height(3) == -2);
        assert(allocator->calls == 4 && output.openWriteRegions() == 0);

        addGraphicsRange(output, "projected", upper.value(), {});
        const auto published = std::move(output).publish();
        assert(published);
        retained = GraphicsRangeHandle(published.value(), published.value().ranges().front());
        assert(samplesOf(retained.frame(), retained->z.samples).allocation().get() != points.allocation().get());
    }
    assert(!sourceLife.alive() && samplesOf(retained.frame(), retained->z.samples).allocation()->state() == GraphicsAllocationState::Published);
    assert(retained.isValid() && heightsOf(retained)[0] == 5 && std::isnan(heightsOf(retained)[4]));
}

void rejectsPointProjectionAndReleasesReservations()
{
    using namespace GraphicsRangeGeometry;
    const auto cloud = unorganizedProjectionCloud();
    const auto check = [&](const CloudSamples& input, ProjectionOptions options, GraphicsFrameError error,
                           unsigned reservations, unsigned failCall = 0, bool cancelOnReserve = false,
                           bool alreadyStopped = false) {
        const auto allocator = std::make_shared<TrackingAllocator>();
        std::atomic_bool stop{alreadyStopped};
        allocator->failOnCall = failCall;
        allocator->stop = cancelOnReserve ? &stop : nullptr;
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler output(context);
        const auto result = project(output, publishedPoints(input), options, &stop);
        assert(!result && result.error() == error);
        assert(allocator->calls == reservations && output.openWriteRegions() == 0);
        assert(!allocator->first.alive());
        assert(static_cast<bool>(allocator->first) == (reservations != 0 && failCall != 1));
    };
    auto malformed = cloud;
    malformed.xyz = {0, 1};
    check(malformed, {}, GraphicsFrameError::InvalidInput, 0);
    malformed.xyz = {-4, 10, -1, -4, 10, std::numeric_limits<float>::infinity()};
    check(malformed, {}, GraphicsFrameError::InvalidInput, 0);
    for (const double spacing : {0.0, -1.0, std::numeric_limits<double>::infinity(),
             std::numeric_limits<double>::quiet_NaN()})
        check(cloud, {ProjectionPlane::XY, ProjectionSide::Positive, spacing}, GraphicsFrameError::InvalidInput, 0);
    check(cloud, {static_cast<ProjectionPlane>(99)}, GraphicsFrameError::InvalidInput, 0);
    check(cloud, {ProjectionPlane::XY, static_cast<ProjectionSide>(99)}, GraphicsFrameError::InvalidInput, 0);
    malformed.xyz = {0, 0, 1, 2'000'000, 0, 2};
    check(malformed, {}, GraphicsFrameError::InvalidInput, 0); // One cell beyond the cap.
    malformed.xyz = {0, 0, 1, 1'999'999, 0, 2};
    check(malformed, {}, GraphicsFrameError::Capacity, 1, 1); // Exactly at the cap; asks for storage.
    check(cloud, {}, GraphicsFrameError::InvalidInput, 1, 0, true); // Stop during allocation.
    check(cloud, {}, GraphicsFrameError::InvalidInput, 0, 0, false, true);

    GraphicsFrameContext disconnected(nullptr);
    GraphicsFrameAssembler output(disconnected);
    assert(project(output, publishedPoints(cloud), {}).error() == GraphicsFrameError::Disconnected);
}

}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--restore-height-identity")
    {
        restoredHeightKeepsIndependentContract();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--restore-color-availability")
    {
        restoredColorKeepsMissingSamplesDistinct();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--restore-positive")
    {
        restoresShuffledUniformGridAndMesh();
        restoredGridHasEverythingThatThePointsHave();
        restoredCoordinatesAreTheOriginalOnes();
        restoredHeightKeepsIndependentContract();
        restoredColorKeepsMissingSamplesDistinct();
        return 0;
    }
    signedReferencePlaneDistanceUsesCalibratedMillimetres();
    orientedReferencePlaneFromThreeSamples();
    calibratedGeometryAndLifetime();
    scalarFieldsStayWithTheirPoints();
    cellPerimeterTriangulatesEveryValidityMask();
    centerHoleKeepsCompactSurfaceTriangles();
    preservesSignedCalibrationAndMaskedRowOrder();
#ifdef GRAPHICSENGINE_TEST_PRIVATE_RANGE_GEOMETRY
    preparesNativeSurfaceWithOriginalSamplesAndUnits();
    preciseCoordinatesSurviveDerivation();
    observedCancellationDoesNotResumeAfterReset();
#endif
    rejectsAndReleasesUnpublishedStorage();
    restoresShuffledUniformGridAndMesh();
    gridRestoreRejectsWithoutRetainingABacking();
    restoredGridHasEverythingThatThePointsHave();
    restoredHeightKeepsIndependentContract();
    restoredColorKeepsMissingSamplesDistinct();
    restoredCoordinatesAreTheOriginalOnes();
    derivedPointsKeepTheStoredFields();
    projectsUnorganizedPointsWithoutRetainingTheirBacking();
    rejectsPointProjectionAndReleasesReservations();
}
