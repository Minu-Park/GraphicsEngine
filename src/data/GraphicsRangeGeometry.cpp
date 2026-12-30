#include "GraphicsRangeGeometry.h"
#include "GraphicsPointReader.h"
#include "GraphicsRangeReader.h"
#include "data/detail/CartesianAbcSource.h"
#include "data/detail/GraphicsFieldCopy.h"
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
    RangeFrameChannel channel;
    GraphicsFieldCopy values;
    MeasurementFieldIdentity descriptor;

    void addTo(GraphicsResourceSamples& samples, GraphicsPointSet& points) const
    {
        const bool isIntensity = channel == RangeFrameChannel::Intensity;
        const bool isConfidence = channel == RangeFrameChannel::Confidence;
        const auto role = isIntensity ? GraphicsChannelRole::Intensity
            : isConfidence            ? GraphicsChannelRole::Confidence
                                      : GraphicsChannelRole::Unknown;
        ScalarField& field = points.scalarFields.emplace_back();
        field.name = isIntensity ? "Intensity" : isConfidence ? "Confidence" : channel.name();
        field.descriptor = descriptor;
        field.descriptor.sampleKind = MeasurementSampleKind::Point;
        values.addTo(samples, role, field.values);
    }
};

/** The arrays of the points that a cloud or a mesh gets from a Range. A region that is not open is not written. */
struct RangePointRegions
{
    GraphicsWriteRegion<double> xyz;
    GraphicsWriteRegion<std::uint8_t> rgb;
    /** What the Range has besides the height. */
    std::vector<RangeAuxiliaryField> fields;

    GraphicsFrameError reserve(GraphicsFrameAssembler& builder, const GraphicsRangeHandle& source,
                               const GraphicsRangeReader& range, const std::size_t pointCount, const bool includeColors,
                               const bool includeScalarFields)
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
        if (!includeScalarFields) return GraphicsFrameError::NoError;
        for (const RangeFrameChannel& channel : rangeFrameChannels(*source))
        {
            if (channel == RangeFrameChannel::Range) continue;
            GraphicsFieldCopy values(source.frame(), *rangeFrameField(*source, channel));
            if (!values) continue;
            if (const auto error = values.reserve(builder, pointCount); error != GraphicsFrameError::NoError) return error;
            fields.push_back({channel, std::move(values), rangeFrameDescriptor(source, channel)});
        }
        return GraphicsFrameError::NoError;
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
            for (const RangeAuxiliaryField& field : fields) field.values.write(columns.data(), row, point, count);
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
        for (RangeAuxiliaryField& field : fields)
        {
            field.values.seal(builder);
            field.addTo(samples, points);
        }
    }
};

struct GridAxis
{
    std::vector<double> coordinates;
    double origin = 0.0;
    double pitch = 0.0;
    /** Whether `origin + index * pitch` is each coordinate, apart from the rounding of its type. */
    bool uniform = true;

    /** Whether the coordinates are close enough to a regular pitch for a grid. `isFloat32` tells how they are stored. */
    bool describe(const bool isFloat32)
    {
        std::sort(coordinates.begin(), coordinates.end());
        coordinates.erase(std::unique(coordinates.begin(), coordinates.end()), coordinates.end());
        if (coordinates.size() < 2 || coordinates.size() > std::numeric_limits<int>::max())
            return false;

        origin = coordinates.front();
        const double end = coordinates.back();
        pitch = (end - origin) / (coordinates.size() - 1);
        // Allow Float32 storage rounding while excluding deviations that approach a grid cell.
        const double largest = std::max({std::abs(origin), std::abs(end), pitch});
        const double tolerance = std::min(pitch / 1000.0, std::numeric_limits<float>::epsilon() * largest);
        // The origin, the pitch and the sum are rounded once each.
        const double rounding = isFloat32 ? tolerance : 4.0 * std::numeric_limits<double>::epsilon() * largest;
        for (std::size_t index = 1; index + 1 < coordinates.size(); ++index)
        {
            const double deviation = std::abs(coordinates[index] - (origin + index * pitch));
            if (deviation > tolerance) return false;
            uniform = uniform && deviation <= rounding;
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

/** Which point is in each cell of a grid. */
struct GridPoints
{
    /** The first point of each cell. */
    std::vector<int> points;
    /** Further points at the place of another one, as pairs of the first point and the further one. */
    std::vector<std::pair<int, int>> repeated;

    /** Whether every cell has a point. */
    bool assign(const std::vector<std::size_t>& cells, const std::size_t cellCount)
    {
        points.assign(cellCount, -1);
        std::size_t filled = 0U;
        for (std::size_t point = 0; point < cells.size(); ++point)
        {
            int& first = points[cells[point]];
            if (first >= 0) repeated.emplace_back(first, static_cast<int>(point));
            else first = static_cast<int>(point), ++filled;
        }
        return filled == cellCount;
    }

    /** Whether all points at the same place have the same value, so that a cell has one. */
    [[nodiscard]] bool agree(const GraphicsFieldReader& values) const
    {
        return std::all_of(repeated.begin(), repeated.end(), [&](const std::pair<int, int>& pair) {
            const bool isValid = values.physical(pair.first, 0).has_value();
            return isValid == values.physical(pair.second, 0).has_value()
                && (!isValid || values.samples().exactValue(pair.first, 0) == values.samples().exactValue(pair.second, 0));
        });
    }
};

/** Copies fields of points into the order of a grid. */
class GridFields
{
public:
    GridFields(GraphicsFrameAssembler& builder, const GraphicsFrame& frame, const GridPoints& grid)
        : m_builder(builder), m_frame(frame), m_grid(grid)
    {
    }

    [[nodiscard]] GraphicsFrameError error() const noexcept { return m_error; }

    /** Nothing for a field that the points do not have or that has several values at one place. */
    [[nodiscard]] std::optional<GraphicsFieldCopy> copy(const GraphicsField& field)
    {
        if (!field || m_error != GraphicsFrameError::NoError) return std::nullopt;
        std::optional<GraphicsFieldCopy> copied(std::in_place, m_frame, field);
        if (!*copied || !m_grid.agree(copied->reader())) return std::nullopt;
        m_error = copied->reserve(m_builder, m_grid.points.size());
        if (m_error != GraphicsFrameError::NoError) return std::nullopt;
        copied->write(m_grid.points.data(), 0, 0U, m_grid.points.size());
        copied->seal(m_builder);
        return copied;
    }

    /** A color is a channel, not a field with a validity mask. A missing integer suffix stays missing in the copy. */
    [[nodiscard]] std::optional<GraphicsChannelCopy> copyColor(const GraphicsChannelRef& reference,
                                                               const std::size_t count)
    {
        if (m_error != GraphicsFrameError::NoError) return std::nullopt;
        const auto reader = m_frame.read(GraphicsField{reference});
        if (!reader || !m_grid.agree(reader)) return std::nullopt;
        std::optional<GraphicsChannelCopy> copied(std::in_place, reader.samples());
        m_error = copied->reserve(m_builder, count);
        if (m_error != GraphicsFrameError::NoError) return std::nullopt;
        copied->write(m_grid.points.data(), 0, 0U, count);
        copied->seal(m_builder);
        return copied;
    }

private:
    GraphicsFrameAssembler& m_builder;
    const GraphicsFrame& m_frame;
    const GridPoints& m_grid;
    GraphicsFrameError m_error = GraphicsFrameError::NoError;
};

/** Only an alias of the same measurement, with no additional descriptor, is redundant. */
bool repeatsHeight(const GraphicsPointSet& points, const ScalarField& field)
{
    const auto& height = field.values;
    const auto& z = points.z;
    if (height.samples != z.samples || height.scale != z.scale || height.offset != z.offset
        || height.invalidValue != z.invalidValue || height.validity != z.validity)
        return false;
    const auto& descriptor = field.descriptor;
    const bool unspecified = descriptor.id.empty() && descriptor.displayName.empty() && descriptor.unitSymbol.empty()
        && descriptor.domain == MeasurementValueDomain::Native && descriptor.sampleKind == MeasurementSampleKind::GridSample
        && descriptor.bitsPerSample == 0U;
    // This is the descriptor that buildSurfaceMesh gives its alias of Z.
    const bool canonical = descriptor.id == "height" && descriptor.displayName == "Height"
        && descriptor.unitSymbol == graphicsLengthUnitSymbol(points.lengthUnit)
        && descriptor.domain == MeasurementValueDomain::Calibrated && descriptor.sampleKind == MeasurementSampleKind::Point
        && descriptor.bitsPerSample == 0U;
    return unspecified || canonical;
}

/** Integer channels cannot express an isolated missing color as a stored value or a separate mask. A prefix can. */
std::optional<std::size_t> colorPrefix(const GraphicsChannelReader& channel, const GridPoints& grid)
{
    if (channel.isComplete() || channel.channel().type == GraphicsSampleType::Float) return grid.points.size();
    std::size_t count = 0U;
    for (std::size_t i = 0U; i < grid.points.size(); ++i)
    {
        if (channel.exactValue(grid.points[i], 0))
        {
            if (count != i) return std::nullopt;
            ++count;
        }
    }
    // An entirely unavailable channel has no sample storage to copy.
    return count != 0U ? std::optional<std::size_t>(count) : std::nullopt;
}

GraphicsResult<GraphicsRestoredGrid> restore(GraphicsFrameAssembler& builder, const GraphicsFrame& frame,
                                             const GraphicsPointSet& source, const GraphicsTriangleReader* const triangles)
{
    const GraphicsPointReader points(frame, source);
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
    const auto isFloat32 = [&](const GraphicsField& field) {
        const GraphicsChannelReader samples = frame.read(field.samples);
        return samples.channel().type == GraphicsSampleType::Float && samples.channel().bits <= 32U
            && field.scale == 1.0 && field.offset == 0.0;
    };
    if (!x.describe(isFloat32(source.x)) || !y.describe(isFloat32(source.y))
        || x.coordinates.size() > pointCount / y.coordinates.size())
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
    GridPoints gridPoints;
    if (!gridPoints.assign(cells, width * height) || !gridPoints.agree(frame.read(source.z)))
        return GraphicsFrameError::InvalidInput;

    std::array<std::size_t, 3> colorCounts{};
    bool incompleteIntegerColor = false;
    if (source.color)
    {
        for (std::size_t part = 0U; part < colorCounts.size(); ++part)
        {
            const auto& channel = points.color().samples(part);
            const auto count = colorPrefix(channel, gridPoints);
            if (!count)
                return {GraphicsFrameError::InvalidInput, "Integer color has missing samples that cannot be stored in the restored grid."};
            colorCounts[part] = *count;
            incompleteIntegerColor = incompleteIntegerColor || *count != gridPoints.points.size();
        }
    }

    GridFields fields(builder, frame, gridPoints);
    GraphicsRestoredGrid grid;
    RangeFrame& range = grid.range;
    range.width = static_cast<int>(width);
    range.height = static_cast<int>(height);
    range.lengthUnit = points.lengthUnit();
    grid.z = fields.copy(source.z);
    if (x.uniform && y.uniform)
    {
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = x.pitch;
        range.yScale = y.pitch;
        range.xOffset = x.origin;
        range.yOffset = y.origin;
    }
    else
    {
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        grid.x = fields.copy(source.x);
        grid.y = fields.copy(source.y);
    }

    if (source.color)
    {
        grid.red = fields.copyColor(source.color.red, colorCounts[0]);
        grid.green = fields.copyColor(source.color.green, colorCounts[1]);
        grid.blue = fields.copyColor(source.color.blue, colorCounts[2]);
        if (!grid.red || !grid.green || !grid.blue)
        {
            if (fields.error() != GraphicsFrameError::NoError) return fields.error();
            if (incompleteIntegerColor)
                return {GraphicsFrameError::InvalidInput, "Incomplete integer colors do not agree at every restored grid location."};
            grid.red.reset();
            grid.green.reset();
            grid.blue.reset();
        }
    }
    for (const ScalarField& field : source.scalarFields)
    {
        if (field.name == "Height" && repeatsHeight(source, field)) continue;
        auto values = fields.copy(field.values);
        if (!values) continue;
        MeasurementFieldDescriptor descriptor = field.descriptor;
        descriptor.sampleKind = MeasurementSampleKind::GridSample;
        const bool isIntensity = field.name == "Intensity" && !grid.intensity;
        if (isIntensity || (field.name == "Confidence" && !grid.confidence))
        {
            (isIntensity ? grid.intensity : grid.confidence) = std::move(values);
            if (descriptor.isValid()) (isIntensity ? range.intensityField : range.confidenceField) = std::move(descriptor);
            continue;
        }
        ScalarField& added = range.scalarFields.emplace_back();
        added.name = rangeScalarFieldName(range, field.name.empty() ? field.descriptor.id : field.name);
        added.descriptor = std::move(descriptor);
        grid.scalars.push_back(std::move(*values));
    }
    if (fields.error() != GraphicsFrameError::NoError) return fields.error();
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
    const auto error = points.reserve(builder, frameHandle, range, cloud.pointCount, includeColors,
                                      includeColors && includeScalarFields);
    if (error != GraphicsFrameError::NoError) return error;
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
    const auto error = points.reserve(builder, frameHandle, range, validPointCount, true, true);
    if (error != GraphicsFrameError::NoError) return error;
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

GraphicsResult<GraphicsRestoredGrid> GraphicsRangeGeometry::restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsPointCloudHandle& cloud)
{
    return cloud ? restore(builder, cloud.frame(), *cloud, nullptr) : GraphicsFrameError::InvalidInput;
}

GraphicsResult<GraphicsRestoredGrid> GraphicsRangeGeometry::restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsSurfaceHandle& mesh)
{
    const GraphicsTriangleReader triangles(mesh);
    return triangles ? restore(builder, mesh.frame(), *mesh, &triangles) : GraphicsFrameError::InvalidInput;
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
