#include "GraphicsRangeGeometry.h"
#include "GraphicsPointReader.h"
#include "GraphicsRangeReader.h"
#include "data/detail/CartesianAbcSource.h"
#include "data/detail/GraphicsOrganizedQuad.h"
#include "detail/GraphicsObservedCancellation.h"
#include "detail/GraphicsRangePointIdentity.h"
#include "detail/GraphicsPointProjection.h"

#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <new>
#include <vector>

#if defined(GRAPHICSENGINE_TEST_POINT_CLOUD_WRITE_CANCEL)
namespace GraphicsRangeGeometry::detail
{
bool testPointCloudWriteStop(ObservedCancellation& stop, std::ptrdiff_t row) noexcept;
}
#define GE_POINT_CLOUD_WRITE_STOP(stop, row) GraphicsRangeGeometry::detail::testPointCloudWriteStop(stop, row)
#else
#define GE_POINT_CLOUD_WRITE_STOP(stop, row) (stop).requested()
#endif

namespace
{
#if defined(_OPENMP)
#define GRAPHICSENGINE_OMP_PARALLEL_FOR _Pragma("omp parallel for")
#else
#define GRAPHICSENGINE_OMP_PARALLEL_FOR
#endif

/** One measured field of a Range, copied for the points that a cloud or a mesh gets from it. */
struct RangeAuxiliaryField
{
    /** One of them is open, if the Range has the field. `double` is for values that `float` would round. */
    GraphicsWriteRegion<float> values32;
    GraphicsWriteRegion<double> values64;
    MeasurementFieldDescriptor descriptor;

    GraphicsFrameError reserve(GraphicsFrameAssembler& builder, const RangeFrame& frame, const GraphicsRangeReader& range,
                               const RangeFrameChannel channel, const std::size_t pointCount)
    {
        const auto& reader = range.field(channel);
        if (!reader) return GraphicsFrameError::None;
        const bool isIntensity = channel == RangeFrameChannel::Intensity;
        descriptor = isIntensity ? frame.intensityField : frame.confidenceField;
        if (!descriptor.isValid())
        {
            descriptor = {isIntensity ? "intensity" : "confidence",
                          isIntensity ? "Intensity" : "Confidence",
                          "", MeasurementValueDomain::Native, MeasurementSampleKind::Point, 0U};
        }
        descriptor.sampleKind = MeasurementSampleKind::Point;
        const auto open = [&](auto& region) {
            using Value = std::remove_reference_t<decltype(region[0U])>;
            auto reserved = builder.reserve<Value>(pointCount);
            if (!reserved) return reserved.error();
            region = std::move(reserved).value();
            return GraphicsFrameError::None;
        };
        return graphicsValuesFitFloat(rangeFrameField(frame, channel), reader) ? open(values32) : open(values64);
    }

    /** Writes `count` points from the samples in `columns`. An invalid value becomes NaN without removing the point. */
    void write(const GraphicsFieldReader& reader, const int* const columns, const int row, const std::size_t point,
               const std::size_t count) const
    {
        if (values32.isOpen()) copy(reader, values32.data() + point, columns, row, count);
        if (values64.isOpen()) copy(reader, values64.data() + point, columns, row, count);
    }

    void seal(GraphicsFrameAssembler& builder, GraphicsResourceSamples& samples, const char* const name,
              const GraphicsChannelRole role, GraphicsPointSet& points)
    {
        if (!values32.isOpen() && !values64.isOpen()) return;
        points.scalarFields.push_back({name, {}, std::move(descriptor)});
        auto& reference = points.scalarFields.back().values.samples;
        if (values32.isOpen()) samples.add(builder.seal(std::move(values32)), role, reference);
        else samples.add(builder.seal(std::move(values64)), role, reference);
    }

private:
    template <typename Value>
    static void copy(const GraphicsFieldReader& reader, Value* const target, const int* const columns, const int row,
                     const std::size_t count)
    {
        reader.visitAs<float, std::uint16_t>([&](const auto& values) {
            for (std::size_t i = 0; i < count; ++i) target[i] = static_cast<Value>(values(columns[i], row));
        });
    }
};

/** The arrays of the points that a cloud or a mesh gets from a Range. A region that is not open is not written. */
struct RangePointRegions
{
    GraphicsWriteRegion<double> xyz;
    GraphicsWriteRegion<std::uint8_t> rgb;
    RangeAuxiliaryField intensity;
    RangeAuxiliaryField confidence;

    GraphicsFrameError reserve(GraphicsFrameAssembler& builder, const RangeFrame& frame, const GraphicsRangeReader& range,
                               const std::size_t pointCount, const bool includeColors, const bool includeScalarFields)
    {
        auto coordinates = builder.reserve<double>(pointCount * 3U);
        if (!coordinates) return coordinates.error();
        xyz = std::move(coordinates).value();
        if (includeColors && range.color())
        {
            auto colors = builder.reserve<std::uint8_t>(pointCount * 3U);
            if (!colors) return colors.error();
            rgb = std::move(colors).value();
        }
        if (!includeScalarFields) return GraphicsFrameError::None;
        const auto error = intensity.reserve(builder, frame, range, RangeFrameChannel::Intensity, pointCount);
        return error != GraphicsFrameError::None ? error
            : confidence.reserve(builder, frame, range, RangeFrameChannel::Confidence, pointCount);
    }

    /** Writes the samples of one row that have a position; the first one becomes `point`. */
    template <typename Positions>
    void writeRow(const RangeFrame& frame, const GraphicsRangeReader& range, const Positions& positions, const int row,
                  std::size_t point, GraphicsRangeGeometry::detail::ObservedCancellation& stop) const
    {
        constexpr int kBlock = 4096;
        std::array<int, kBlock> columns;
        for (int begin = 0; begin < frame.width && !stop.requested(); begin += kBlock)
        {
            const int end = begin + std::min(kBlock, frame.width - begin);
            std::size_t count = 0U;
            for (int column = begin; column < end; ++column)
            {
                const auto position = positions(column, row);
                if (!position) continue;
                double* const target = xyz.data() + (point + count) * 3U;
                target[0] = position.x;
                target[1] = position.y;
                target[2] = position.height;
                columns[count++] = column;
            }
            if (rgb.isOpen())
            {
                std::uint8_t* target = rgb.data() + point * 3U;
                for (std::size_t i = 0; i < count; ++i, target += 3)
                {
                    const GraphicsColorBytes color = range.color().at(columns[i], row);
                    target[0] = color.red;
                    target[1] = color.green;
                    target[2] = color.blue;
                }
            }
            intensity.write(range.field(RangeFrameChannel::Intensity), columns.data(), row, point, count);
            confidence.write(range.field(RangeFrameChannel::Confidence), columns.data(), row, point, count);
            point += count;
        }
    }

    /** Gives the samples to a resource that already knows its number of points. */
    void seal(GraphicsFrameAssembler& builder, const std::string_view resourceId, const RangeFrame& frame,
              GraphicsPointSet& points)
    {
        // The reader converts lengths to millimetres. It leaves unspecified ones unchanged.
        points.lengthUnit = frame.lengthUnit == GraphicsLengthUnit::Unspecified ? GraphicsLengthUnit::Unspecified
                                                                                : GraphicsLengthUnit::Millimeter;
        GraphicsResourceSamples samples(builder, resourceId, {}, points);
        samples.addXyz(builder.seal(std::move(xyz)), points);
        if (rgb.isOpen()) samples.addColor(builder.seal(std::move(rgb)), points.color);
        intensity.seal(builder, samples, "Intensity", GraphicsChannelRole::Intensity, points);
        confidence.seal(builder, samples, "Confidence", GraphicsChannelRole::Confidence, points);
    }
};

struct GridAxis
{
    std::vector<double> coordinates;
    double origin = 0.0;
    double pitch = 0.0;

    bool describe()
    {
        std::sort(coordinates.begin(), coordinates.end());
        coordinates.erase(std::unique(coordinates.begin(), coordinates.end()), coordinates.end());
        if (coordinates.size() < 2 || coordinates.size() > std::numeric_limits<int>::max())
            return false;

        origin = coordinates.front();
        const double end = coordinates.back();
        pitch = (end - origin) / (coordinates.size() - 1);
        // Allow Float32 storage rounding while excluding deviations that approach a grid cell.
        const double tolerance = std::min(pitch / 1000.0, std::numeric_limits<float>::epsilon()
            * std::max({std::abs(origin), std::abs(end), pitch}));
        for (std::size_t index = 1; index + 1 < coordinates.size(); ++index)
        {
            if (std::abs(coordinates[index] - (origin + index * pitch)) > tolerance)
                return false;
        }
        return true;
    }

    [[nodiscard]] std::size_t indexOf(const double coordinate) const
    {
        return std::distance(coordinates.begin(),
                             std::lower_bound(coordinates.begin(), coordinates.end(), coordinate));
    }
};

/** Whether two triangles that meet on a diagonal fill every cell. `cells` holds the grid position of each point. */
bool coversGrid(const GraphicsTriangleReader& triangles, const std::vector<std::size_t>& cells,
                const std::size_t width, const std::size_t height)
{
    const auto cellCount = (width - 1U) * (height - 1U);
    if (triangles.count() % 2U != 0U || triangles.count() / 2U != cellCount) return false;

    std::vector<unsigned char> covered(cellCount, 0U);
    for (std::size_t triangle = 0; triangle < triangles.count(); ++triangle)
    {
        const auto points = triangles[triangle];
        std::array<std::size_t, 3> columns{}, rows{};
        for (std::size_t corner = 0; corner < 3U; ++corner)
        {
            const auto index = cells[points[corner]];
            columns[corner] = index % width;
            rows[corner] = index / width;
        }
        const auto [left, right] = std::minmax_element(columns.begin(), columns.end());
        const auto [bottom, top] = std::minmax_element(rows.begin(), rows.end());
        if (*right - *left != 1U || *top - *bottom != 1U) return false;

        unsigned int corners = 0;
        for (std::size_t i = 0; i < 3U; ++i)
            corners |= 1U << ((rows[i] - *bottom) * 2U + columns[i] - *left);
        const auto missing = corners ^ 0x0fU;
        if (missing != 1 && missing != 2 && missing != 4 && missing != 8) return false;
        auto& cell = covered[*bottom * (width - 1U) + *left];
        if ((cell & missing) != 0) return false;
        cell |= missing;
    }
    // Opposite omitted corners mean the two triangles meet along a diagonal.
    return std::all_of(covered.begin(), covered.end(), [](const auto cell) { return cell == 6 || cell == 9; });
}

/** Writes one height for each cell. No result if two points of a cell differ, or if a cell has none. */
template <typename Height>
GraphicsResult<GraphicsSpan<Height>> restoreHeights(GraphicsFrameAssembler& builder, const GraphicsPointReader& points,
                                                    const std::vector<std::size_t>& cells, const std::size_t cellCount)
{
    auto reserved = builder.reserve<Height>(cellCount);
    if (!reserved) return reserved.error();
    GraphicsWriteRegion<Height> heights = std::move(reserved).value();
    std::fill_n(heights.data(), cellCount, std::numeric_limits<Height>::quiet_NaN());
    std::size_t filled = 0U;
    bool consistent = true;
    points.visitPositions([&](const auto& positions) {
        for (std::size_t point = 0; point < cells.size() && consistent; ++point)
        {
            Height& height = heights[cells[point]];
            const auto z = static_cast<Height>(positions(point).z);
            if (std::isnan(height)) height = z, ++filled;
            else consistent = height == z;
        }
    });
    if (!consistent || filled != cellCount) return GraphicsFrameError::InvalidInput;
    return builder.seal(std::move(heights));
}

GraphicsResult<GraphicsHeightGrid> restore(GraphicsFrameAssembler& builder, const GraphicsPointReader& points,
                                           const GraphicsTriangleReader* const triangles)
{
    const auto pointCount = points.count();
    if (!points || pointCount < 4U) return GraphicsFrameError::InvalidInput;

    GridAxis x, y;
    x.coordinates.reserve(pointCount);
    y.coordinates.reserve(pointCount);
    points.visitPositions([&](const auto& positions) {
        for (std::size_t point = 0; point < pointCount; ++point)
        {
            const auto position = positions(point);
            if (!position) break;
            x.coordinates.push_back(position.x);
            y.coordinates.push_back(position.y);
        }
    });
    if (x.coordinates.size() != pointCount) return GraphicsFrameError::InvalidInput;
    if (!x.describe() || !y.describe() || x.coordinates.size() > pointCount / y.coordinates.size())
        return GraphicsFrameError::InvalidInput;

    const auto width = x.coordinates.size();
    const auto height = y.coordinates.size();
    std::vector<std::size_t> cells(pointCount);
    points.visitPositions([&](const auto& positions) {
        for (std::size_t point = 0; point < pointCount; ++point)
        {
            const auto position = positions(point);
            cells[point] = y.indexOf(position.y) * width + x.indexOf(position.x);
        }
    });
    if (triangles != nullptr && !coversGrid(*triangles, cells, width, height)) return GraphicsFrameError::InvalidInput;

    GraphicsHeightGrid grid;
    const auto restoreAs = [&](auto zero) {
        auto heights = restoreHeights<decltype(zero)>(builder, points, cells, width * height);
        if (!heights) return heights.error();
        grid.heights = std::move(heights).value();
        return GraphicsFrameError::None;
    };
    const auto error = points.fitFloat() ? restoreAs(float{}) : restoreAs(double{});
    if (error != GraphicsFrameError::None) return error;

    RangeFrame& range = grid.range;
    range.width = static_cast<int>(width);
    range.height = static_cast<int>(height);
    range.lengthUnit = points.lengthUnit();
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xScale = x.pitch;
    range.yScale = y.pitch;
    range.xOffset = x.origin;
    range.yOffset = y.origin;
    return grid;
}
}

namespace
{
std::optional<std::vector<std::size_t>> pointRowStarts(
    const GraphicsRangeReader& range, GraphicsRangeGeometry::detail::ObservedCancellation& stop)
{
    if (stop.requested() || !range.hasPhysicalXY()) return std::nullopt;
    const auto width = static_cast<std::size_t>(range.width());
    const auto height = static_cast<std::size_t>(range.height());
    std::vector<std::size_t> rows(height + 1U, 0U);

    range.visitPositions([&](const auto& positions) {
        GRAPHICSENGINE_OMP_PARALLEL_FOR
        for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
        {
            if (stop.requested()) continue;
            std::size_t rowCount = 0U;
            for (std::size_t x = 0; x < width; ++x)
            {
                if ((x & 4095U) == 0U && stop.requested()) break;
                if (positions(static_cast<int>(x), static_cast<int>(ySigned))) ++rowCount;
            }
            rows[static_cast<std::size_t>(ySigned) + 1U] = rowCount;
        }
    });

    if (stop.requested()) return std::nullopt;
    for (std::size_t y = 0; y < height; ++y)
        rows[y + 1U] += rows[y];

    const auto count = rows.back();
    if (count == 0U || count > (std::numeric_limits<std::size_t>::max)() / 3U)
        return std::nullopt;
    return rows;
}
}

std::optional<std::vector<std::size_t>> GraphicsRangeGeometry::detail::buildPointRowStarts(
    const GraphicsRangeHandle& frame, const std::atomic<bool>* cancelled)
{
    ObservedCancellation stop(cancelled);
    return pointRowStarts(GraphicsRangeReader(frame), stop);
}

GraphicsResult<GraphicsPointCloudHandle> GraphicsRangeGeometry::buildPointCloud(
    GraphicsFrameContext& context,
    const GraphicsRangeHandle& frameHandle,
    const bool includeColors,
    std::vector<std::size_t>* const rowPointStarts,
    const std::atomic<bool>* const cancelled,
    const bool includeScalarFields)
{
    if (rowPointStarts != nullptr)
    {
        rowPointStarts->clear();
    }
    if (!frameHandle) return GraphicsFrameError::InvalidInput;
    const RangeFrame& frame = *frameHandle;
    GraphicsRangeGeometry::detail::ObservedCancellation stop(cancelled);
    const GraphicsRangeReader range(frameHandle);
    auto rows = pointRowStarts(range, stop);
    if (!rows || stop.requested()) return GraphicsFrameError::InvalidInput;

    PointCloudData cloud;
    cloud.pointCount = rows->back();
    GraphicsFrameAssembler builder(context);
    RangePointRegions points;
    const auto error = points.reserve(builder, frame, range, cloud.pointCount, includeColors,
                                      includeColors && includeScalarFields);
    if (error != GraphicsFrameError::None) return error;
    if (stop.requested()) return GraphicsFrameError::InvalidInput;

    range.visitPositions([&](const auto& positions) {
        GRAPHICSENGINE_OMP_PARALLEL_FOR
        for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(frame.height); ++ySigned)
        {
            if (GE_POINT_CLOUD_WRITE_STOP(stop, ySigned)) continue;
            points.writeRow(frame, range, positions, static_cast<int>(ySigned),
                            (*rows)[static_cast<std::size_t>(ySigned)], stop);
        }
    });
    if (stop.requested()) return GraphicsFrameError::InvalidInput;

    points.seal(builder, "point-cloud", frame, cloud);
    builder.addPointCloud("point-cloud", std::move(cloud));
    auto published = builder.publish();
    if (!published) return {published.error(), published.reason()};
    if (rowPointStarts != nullptr) *rowPointStarts = std::move(*rows);
    return GraphicsPointCloudHandle(published.value(), published.value().pointClouds().front());
}

GraphicsResult<GraphicsSurfaceHandle> GraphicsRangeGeometry::buildSurfaceMesh(
    GraphicsFrameContext& context,
    const GraphicsRangeHandle& frameHandle)
{
    if (!frameHandle) return GraphicsFrameError::InvalidInput;
    const RangeFrame& frame = *frameHandle;
    const GraphicsRangeReader range(frameHandle);
    if (!range.hasPhysicalXY())
    {
        return GraphicsFrameError::InvalidInput;
    }

    const std::size_t width = static_cast<std::size_t>(frame.width);
    const std::size_t height = static_cast<std::size_t>(frame.height);
    const std::size_t pointCount = width * height;
    std::vector<std::int64_t> pointIds(pointCount, -1);
    std::vector<std::size_t> rowStarts(height);
    std::size_t validPointCount = 0U;

    range.visitPositions([&](const auto& positions) {
        std::size_t next = 0U;
        for (int y = 0; y < frame.height; ++y)
        {
            rowStarts[static_cast<std::size_t>(y)] = next;
            for (int x = 0; x < frame.width; ++x)
                if (positions(x, y))
                    pointIds[static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)] = static_cast<std::int64_t>(next++);
        }
        validPointCount = next;
    });

    std::size_t triangleCount = 0U;
    for (std::size_t y = 0; y + 1U < height; ++y)
    {
        for (std::size_t x = 0; x + 1U < width; ++x)
        {
            const std::size_t p00Index = y * width + x;
            const std::size_t p10Index = p00Index + 1U;
            const std::size_t p01Index = p00Index + width;
            const std::size_t p11Index = p01Index + 1U;
            const std::int64_t p00 = pointIds[p00Index];
            const std::int64_t p10 = pointIds[p10Index];
            const std::int64_t p01 = pointIds[p01Index];
            const std::int64_t p11 = pointIds[p11Index];
            GraphicsGeometryDetail::visitOrganizedQuadTriangles(
                p00, p10, p01, p11, [&](auto, auto, auto) { ++triangleCount; });
        }
    }

    if (validPointCount == 0U || triangleCount == 0U
        || validPointCount > (std::numeric_limits<std::size_t>::max)() / 3U
        || triangleCount > (std::numeric_limits<std::size_t>::max)() / 3U
        || validPointCount - 1U > (std::numeric_limits<std::uint32_t>::max)())
    {
        return GraphicsFrameError::InvalidInput;
    }

    SurfaceMeshData mesh;
    mesh.pointCount = validPointCount;
    GraphicsFrameAssembler builder(context);
    RangePointRegions points;
    const auto error = points.reserve(builder, frame, range, validPointCount, true, true);
    if (error != GraphicsFrameError::None) return error;
    auto triRes = builder.reserve<std::uint32_t>(triangleCount * 3U);
    if (!triRes) return triRes.error();
    GraphicsWriteRegion<std::uint32_t> triRegion = std::move(triRes).value();

    range.visitPositions([&](const auto& positions) {
        detail::ObservedCancellation never(nullptr);
        for (int y = 0; y < frame.height; ++y)
            points.writeRow(frame, range, positions, y, rowStarts[static_cast<std::size_t>(y)], never);
    });

    std::size_t triWrite = 0U;
    for (std::size_t y = 0; y + 1U < height; ++y)
    {
        for (std::size_t x = 0; x + 1U < width; ++x)
        {
            const std::size_t p00Index = y * width + x;
            const std::size_t p10Index = p00Index + 1U;
            const std::size_t p01Index = p00Index + width;
            const std::size_t p11Index = p01Index + 1U;
            const std::int64_t p00 = pointIds[p00Index];
            const std::int64_t p10 = pointIds[p10Index];
            const std::int64_t p01 = pointIds[p01Index];
            const std::int64_t p11 = pointIds[p11Index];
            GraphicsGeometryDetail::visitOrganizedQuadTriangles(
                p00, p10, p01, p11, [&](auto a, auto b, auto c) {
                    triRegion[triWrite++] = static_cast<std::uint32_t>(a);
                    triRegion[triWrite++] = static_cast<std::uint32_t>(b);
                    triRegion[triWrite++] = static_cast<std::uint32_t>(c);
                });
        }
    }

    points.seal(builder, "surface", frame, mesh);
    // The height is the coordinate itself, so both name the same samples.
    mesh.scalarFields.insert(mesh.scalarFields.begin(), ScalarField{"Height", mesh.z,
        {"height", "Height", graphicsLengthUnitSymbol(mesh.lengthUnit), MeasurementValueDomain::Calibrated,
         MeasurementSampleKind::Point, 0U}});
    addGraphicsTriangles(builder, "surface", {}, builder.seal(std::move(triRegion)), mesh);
    builder.addSurface("surface", std::move(mesh));
    auto published = builder.publish();
    if (!published) return {published.error(), published.reason()};
    return GraphicsSurfaceHandle(published.value(), published.value().surfaces().front());
}

#undef GE_POINT_CLOUD_WRITE_STOP
#undef GRAPHICSENGINE_OMP_PARALLEL_FOR

GraphicsResult<GraphicsHeightGrid> GraphicsRangeGeometry::restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsPointCloudHandle& cloud)
{
    return restore(builder, GraphicsPointReader(cloud), nullptr);
}

GraphicsResult<GraphicsHeightGrid> GraphicsRangeGeometry::restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsSurfaceHandle& mesh)
{
    const GraphicsTriangleReader triangles(mesh);
    return triangles ? restore(builder, GraphicsPointReader(mesh), &triangles) : GraphicsFrameError::InvalidInput;
}

namespace GraphicsRangeGeometry::detail
{
namespace
{
std::optional<std::array<std::size_t, 3>> projectionAxes(const ProjectionPlane plane)
{
    switch (plane)
    {
    case ProjectionPlane::XY: return std::array<std::size_t, 3>{0, 1, 2};
    case ProjectionPlane::XZ: return std::array<std::size_t, 3>{0, 2, 1};
    case ProjectionPlane::YZ: return std::array<std::size_t, 3>{1, 2, 0};
    }
    return std::nullopt;
}
}

std::optional<ProjectionBounds> projectionBounds(const GraphicsPointReader& points)
{
    ProjectionBounds bounds;
    bool valid = false;
    points.visitPositions([&](const auto& positions) {
        constexpr double infinity = std::numeric_limits<double>::infinity();
        std::array<double, 3> low{infinity, infinity, infinity}, high{-infinity, -infinity, -infinity};
        for (std::size_t point = 0; point < points.count(); ++point)
        {
            const auto position = positions(point);
            if (!position) return;
            const auto xyz = position.xyz();
            for (std::size_t axis = 0; axis < 3U; ++axis)
            {
                low[axis] = std::min(low[axis], xyz[axis]);
                high[axis] = std::max(high[axis], xyz[axis]);
            }
        }
        bounds = {low, high};
        valid = true;
    });
    return valid ? std::optional(bounds) : std::nullopt;
}

ProjectionEstimate estimateProjection(
    const ProjectionBounds& bounds, const ProjectionOptions& options)
{
    const auto axes = projectionAxes(options.plane);
    if (!axes || !std::isfinite(options.spacing) || options.spacing <= 0
        || (options.side != ProjectionSide::Positive && options.side != ProjectionSide::Negative)) return {};
    const auto count = [&](const std::size_t axis) {
        return std::ceil((bounds.high[axis] - bounds.low[axis]) / options.spacing) + 1.0;
    };
    return {count((*axes)[0]), count((*axes)[1])};
}

std::optional<ProjectionLayout> describeProjection(const GraphicsPointReader& points,
                                                   const ProjectionOptions& options)
{
    const auto axes = projectionAxes(options.plane);
    const auto bounds = projectionBounds(points);
    if (!axes || !bounds) return std::nullopt;
    const auto estimate = estimateProjection(*bounds, options);
    if (!estimate.fitsLimit()) return std::nullopt;
    return ProjectionLayout{{static_cast<int>(estimate.width), static_cast<int>(estimate.height)},
                            *axes, bounds->low, bounds->high};
}

RangeFrame projectionRange(const ProjectionLayout& layout, const double spacing, const GraphicsLengthUnit unit)
{
    RangeFrame range;
    range.width = layout.grid.width;
    range.height = layout.grid.height;
    range.lengthUnit = unit;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xOffset = layout.low[layout.axes[0]];
    range.yOffset = layout.low[layout.axes[1]];
    range.xScale = range.yScale = spacing;
    return range;
}
}

namespace
{
template <typename Height>
GraphicsResult<GraphicsHeightGrid> projectPoints(
    GraphicsFrameAssembler& builder, const GraphicsPointReader& points,
    const GraphicsRangeGeometry::detail::ProjectionLayout& layout,
    const GraphicsRangeGeometry::ProjectionOptions& options, const std::atomic_bool* const cancelled)
{
    using namespace GraphicsRangeGeometry::detail;
    auto range = projectionRange(layout, options.spacing, points.lengthUnit());
    auto raster = ProjectionRaster<Height>::reserve(builder, range);
    if (!raster) return raster.error();
    const auto [u, v, depth] = layout.axes;
    const bool positive = options.side == GraphicsRangeGeometry::ProjectionSide::Positive;
    points.visitPositions([&, u = u, v = v, depth = depth](const auto& positions) {
        for (std::size_t point = 0; point < points.count(); ++point)
        {
            if (point % 4096U == 0U && stopRequested(cancelled)) return;
            const auto xyz = positions(point).xyz();
            const auto column = std::lround((xyz[u] - range.xOffset) / options.spacing);
            const auto row = std::lround((xyz[v] - range.yOffset) / options.spacing);
            raster.value().add(static_cast<std::size_t>(row) * range.width + column, static_cast<Height>(xyz[depth]), positive);
        }
    });
#ifdef GRAPHICSENGINE_TEST_PROJECTION_CANCEL
    testBeforeProjectionSeal(cancelled);
#endif
    if (stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
    return GraphicsHeightGrid{std::move(range), builder.seal(std::move(raster).value().heights)};
}
}

GraphicsResult<GraphicsHeightGrid> GraphicsRangeGeometry::project(
    GraphicsFrameAssembler& builder, const GraphicsPointCloudHandle& cloud, const ProjectionOptions& options,
    const std::atomic_bool* cancelled)
{
    using namespace GraphicsRangeGeometry::detail;
    if (stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
    const GraphicsPointReader points(cloud);
    const auto layout = describeProjection(points, options);
    if (!layout || stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
    return points.fitFloat() ? projectPoints<float>(builder, points, *layout, options, cancelled)
                             : projectPoints<double>(builder, points, *layout, options, cancelled);
}


bool GraphicsRangeGeometry::canDeriveCartesianAbcView(const GraphicsSampleComponentResource& source) noexcept
{
    return graphics::detail::describeCartesianAbc(source).has_value();
}

GraphicsResult<GraphicsFrame> GraphicsRangeGeometry::deriveCartesianAbcView(
    GraphicsFrameContext& context, const GraphicsFrame& frame, std::string_view sourceId, std::string_view rangeId)
{
    const auto sources = frame.sourceComponents();
    const auto source = std::find_if(sources.begin(), sources.end(), [&](const auto& value) {
        return value.descriptor.id == sourceId;
    });
    if (source == sources.end()) return GraphicsFrameError::InvalidInput;
    auto range = graphics::detail::describeCartesianAbc(*source);
    if (!range) return GraphicsFrameError::InvalidInput;
    try
    {
        GraphicsFrameAssembler builder(context);
        builder.revise(frame);
        builder.addRange(rangeId, std::move(*range), source->descriptor.displayName, source->descriptor.groupId);
        auto& descriptor = builder.content().ranges.back().descriptor;
        descriptor.capture = source->descriptor.capture;
        descriptor.derivedFromSources.push_back({source->descriptor.id,std::nullopt});
        if (source->descriptor.rasterCoverage)
            descriptor.rasterCoverage = GraphicsRasterCoverageReport{std::nullopt,GraphicsCompleteRasterCoverage{}};
        return builder.publish();
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
}
