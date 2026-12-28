#include "GraphicsRangeGeometry.h"
#include "data/detail/CartesianAbcRows.h"
#include "graphics/data/GraphicsRangeFrameWriter.h"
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

// The shared RangeFrame predicate keeps pick lookups aligned with this build.
[[nodiscard]] bool isRenderablePoint(const RangeFrame& frame,
                                     const std::size_t index,
                                     const int x,
                                     const int y) noexcept
{
    return frame.physicalPointIsRenderable(index, x, y);
}

/** @brief Maps invalid auxiliary samples to the renderer's NaN color without removing geometry. */
[[nodiscard]] float auxiliaryColorValue(const RangeFrame& frame,
                                        const std::size_t index,
                                        const bool intensity) noexcept
{
    const bool valid = intensity ? frame.intensitySampleIsValid(index)
                                : frame.confidenceSampleIsValid(index);
    return valid ? (intensity ? frame.intensity[index] : frame.confidence[index])
                 : std::numeric_limits<float>::quiet_NaN();
}

// Materialized point and mesh geometry carry the same independent measured
// fields. Only their retained source row indices and output topology differ.
struct RangeAuxiliaryFields
{
    GraphicsWriteRegion<float> intensity;
    GraphicsWriteRegion<float> confidence;
    MeasurementFieldDescriptor intensityDesc;
    MeasurementFieldDescriptor confidenceDesc;

    GraphicsFrameError reserve(GraphicsFrameAssembler& builder, const RangeFrame& frame,
                               const std::size_t sampleCount, const std::size_t pointCount)
    {
        const auto reserveField = [&](const bool isIntensity, const GraphicsSpan<float>& source,
                                      const MeasurementFieldDescriptor& sourceDesc,
                                      GraphicsWriteRegion<float>& region,
                                      MeasurementFieldDescriptor& descriptor) {
            if (source.size() != sampleCount) return GraphicsFrameError::None;
            descriptor = sourceDesc;
            if (!descriptor.isValid())
            {
                descriptor = {isIntensity ? "intensity" : "confidence",
                              isIntensity ? "Intensity" : "Confidence",
                              "", MeasurementValueDomain::Native, MeasurementSampleKind::Point, 0U};
            }
            descriptor.sampleKind = MeasurementSampleKind::Point;
            auto reserved = builder.reserve<float>(pointCount);
            if (!reserved) return reserved.error();
            region = std::move(reserved).value();
            return GraphicsFrameError::None;
        };
        const auto intensityError = reserveField(true, frame.intensity, frame.intensityField,
                                                 intensity, intensityDesc);
        if (intensityError != GraphicsFrameError::None) return intensityError;
        return reserveField(false, frame.confidence, frame.confidenceField,
                            confidence, confidenceDesc);
    }

    void write(const RangeFrame& frame, const std::size_t source, const std::size_t point) const noexcept
    {
        if (intensity.isOpen()) intensity[point] = auxiliaryColorValue(frame, source, true);
        if (confidence.isOpen()) confidence[point] = auxiliaryColorValue(frame, source, false);
    }

    void seal(GraphicsFrameAssembler& builder, std::vector<ScalarField>& fields)
    {
        if (intensity.isOpen())
            fields.push_back({"Intensity", builder.seal(std::move(intensity)), std::move(intensityDesc)});
        if (confidence.isOpen())
            fields.push_back({"Confidence", builder.seal(std::move(confidence)), std::move(confidenceDesc)});
    }
};

struct GridAxis
{
    std::vector<float> coordinates;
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

    [[nodiscard]] std::size_t indexOf(const float coordinate) const
    {
        return std::distance(coordinates.begin(),
                             std::lower_bound(coordinates.begin(), coordinates.end(), coordinate));
    }
};

bool coversGrid(const SurfaceMeshData& mesh,
                const std::size_t width,
                const std::size_t height,
                const GridAxis& x,
                const GridAxis& y)
{
    const auto cells = (width - 1U) * (height - 1U);
    if (mesh.triangles.size() % 6U != 0U || mesh.triangles.size() / 6U != cells)
        return false;

    const auto pointCount = mesh.xyz.size() / 3U;
    std::vector<std::size_t> vertexIndices;
    vertexIndices.reserve(pointCount);
    for (std::size_t base = 0; base < mesh.xyz.size(); base += 3U)
    {
        vertexIndices.push_back(y.indexOf(mesh.xyz[base + 1U]) * width + x.indexOf(mesh.xyz[base]));
    }

    std::vector<unsigned char> covered(cells, 0U);
    for (std::size_t base = 0; base < mesh.triangles.size(); base += 3U)
    {
        std::array<std::size_t, 3> columns{}, rows{};
        for (std::size_t corner = 0; corner < 3U; ++corner)
        {
            const auto vertex = mesh.triangles[base + corner];
            if (vertex >= vertexIndices.size()) return false;
            const auto index = vertexIndices[vertex];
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

GraphicsResult<RangeFrame> restore(GraphicsFrameAssembler& builder,
                                   const GraphicsSpan<float>& xyz,
                                   const GraphicsLengthUnit unit,
                                   const SurfaceMeshData* const mesh)
{
    const auto pointCount = xyz.size() / 3U;
    if (pointCount < 4U || xyz.size() % 3U != 0U)
        return GraphicsFrameError::InvalidInput;

    GridAxis x, y;
    x.coordinates.reserve(pointCount);
    y.coordinates.reserve(pointCount);
    for (std::size_t base = 0; base < xyz.size(); base += 3U)
    {
        if (!std::isfinite(xyz[base]) || !std::isfinite(xyz[base + 1U]) || !std::isfinite(xyz[base + 2U]))
            return GraphicsFrameError::InvalidInput;
        x.coordinates.push_back(xyz[base]);
        y.coordinates.push_back(xyz[base + 1U]);
    }
    if (!x.describe() || !y.describe() || x.coordinates.size() > pointCount / y.coordinates.size())
        return GraphicsFrameError::InvalidInput;

    const auto width = x.coordinates.size();
    const auto height = y.coordinates.size();
    const auto count = width * height;
    if (mesh != nullptr && !coversGrid(*mesh, width, height, x, y))
        return GraphicsFrameError::InvalidInput;

    auto zRegionRes = builder.reserve<float>(count);
    if (!zRegionRes)
        return zRegionRes.error();
    GraphicsWriteRegion<float> zRegion = std::move(zRegionRes).value();
    std::fill_n(zRegion.data(), count, std::numeric_limits<float>::quiet_NaN());

    std::size_t filled = 0U;
    for (std::size_t base = 0; base < xyz.size(); base += 3U)
    {
        const auto index = y.indexOf(xyz[base + 1U]) * width + x.indexOf(xyz[base]);
        float& z = zRegion[index];
        if (std::isnan(z))
        {
            z = xyz[base + 2U];
            ++filled;
        }
        else if (z != xyz[base + 2U])
        {
            return GraphicsFrameError::InvalidInput;
        }
    }
    if (filled != count)
        return GraphicsFrameError::InvalidInput;

    RangeFrame range;
    range.width = static_cast<int>(width);
    range.height = static_cast<int>(height);
    range.lengthUnit = unit;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xScale = x.pitch;
    range.yScale = y.pitch;
    range.xOffset = x.origin;
    range.yOffset = y.origin;
    range.zValues = builder.seal(std::move(zRegion));
    return range;
}
}

namespace
{
std::optional<std::vector<std::size_t>> pointRowStarts(
    const RangeFrame& frame, GraphicsRangeGeometry::detail::ObservedCancellation& stop)
{
    if (stop.requested() || !frame.canDerivePointCloud()) return std::nullopt;
    const auto width = static_cast<std::size_t>(frame.width);
    const auto height = static_cast<std::size_t>(frame.height);
    std::vector<std::size_t> rows(height + 1U, 0U);

    GRAPHICSENGINE_OMP_PARALLEL_FOR
    for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
    {
        if (stop.requested()) continue;
        const auto y = static_cast<std::size_t>(ySigned);
        std::size_t rowCount = 0U;
        for (std::size_t x = 0; x < width; ++x)
        {
            if ((x & 4095U) == 0U && stop.requested()) break;
            const std::size_t index = y * width + x;
            if (!isRenderablePoint(frame, index, static_cast<int>(x), static_cast<int>(y)))
            {
                continue;
            }

            ++rowCount;
        }

        rows[y + 1U] = rowCount;
    }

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
    const RangeFrame& frame, const std::atomic<bool>* cancelled)
{
    ObservedCancellation stop(cancelled);
    return pointRowStarts(frame, stop);
}

GraphicsResult<PointCloudData> GraphicsRangeGeometry::buildPointCloud(
    GraphicsFrameAssembler& builder,
    const RangeFrame& frame,
    const bool includeColors,
    std::vector<std::size_t>* const rowPointStarts,
    const std::atomic<bool>* const cancelled,
    const bool includeScalarFields)
{
    if (rowPointStarts != nullptr)
    {
        rowPointStarts->clear();
    }
    GraphicsRangeGeometry::detail::ObservedCancellation stop(cancelled);
    const auto rows = pointRowStarts(frame, stop);
    if (!rows || stop.requested()) return GraphicsFrameError::InvalidInput;
    const std::size_t validPointCount = rows->back();

    const auto width = static_cast<std::size_t>(frame.width);
    const auto height = static_cast<std::size_t>(frame.height);
    const std::size_t pixelCount = width * height;
    const bool hasRgb = includeColors && frame.rgb.size() == pixelCount * 3U;

    auto xyzRes = builder.reserve<float>(validPointCount * 3U);
    if (!xyzRes)
    {
        return xyzRes.error();
    }
    GraphicsWriteRegion<float> xyzRegion = std::move(xyzRes).value();
    GraphicsWriteRegion<std::uint8_t> rgbRegion;
    if (hasRgb)
    {
        auto rgbRes = builder.reserve<std::uint8_t>(validPointCount * 3U);
        if (!rgbRes)
        {
            return rgbRes.error();
        }
        rgbRegion = std::move(rgbRes).value();
    }
    RangeAuxiliaryFields auxiliary;
    if (includeColors && includeScalarFields)
    {
        const auto error = auxiliary.reserve(builder, frame, pixelCount, validPointCount);
        if (error != GraphicsFrameError::None) return error;
    }

    if (stop.requested()) return GraphicsFrameError::InvalidInput;
    if (rowPointStarts != nullptr) *rowPointStarts = *rows;

    if (validPointCount == pixelCount)
    {
        GRAPHICSENGINE_OMP_PARALLEL_FOR
        for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
        {
            if (GE_POINT_CLOUD_WRITE_STOP(stop, ySigned)) continue;
            const auto y = static_cast<std::size_t>(ySigned);
            for (std::size_t x = 0; x < width; ++x)
            {
                if ((x & 4095U) == 0U && stop.requested()) break;
                const std::size_t index = y * width + x;
                const std::size_t tupleOffset = index * 3U;
                xyzRegion[tupleOffset] = frame.physicalXAt(index, static_cast<int>(x));
                xyzRegion[tupleOffset + 1U] = frame.physicalYAt(index, static_cast<int>(y));
                xyzRegion[tupleOffset + 2U] = frame.physicalZAt(index);
                if (hasRgb)
                {
                    rgbRegion[tupleOffset] = frame.rgb[tupleOffset];
                    rgbRegion[tupleOffset + 1U] = frame.rgb[tupleOffset + 1U];
                    rgbRegion[tupleOffset + 2U] = frame.rgb[tupleOffset + 2U];
                }
                auxiliary.write(frame, index, index);
            }
        }
    }
    else
    {
        GRAPHICSENGINE_OMP_PARALLEL_FOR
        for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
        {
            if (GE_POINT_CLOUD_WRITE_STOP(stop, ySigned)) continue;
            const auto y = static_cast<std::size_t>(ySigned);
            std::size_t out = (*rows)[y];
            for (std::size_t x = 0; x < width; ++x)
            {
                if ((x & 4095U) == 0U && stop.requested()) break;
                const std::size_t index = y * width + x;
                if (!isRenderablePoint(frame, index, static_cast<int>(x), static_cast<int>(y)))
                {
                    continue;
                }

                const std::size_t tupleOffset = out * 3U;
                xyzRegion[tupleOffset] = frame.physicalXAt(index, static_cast<int>(x));
                xyzRegion[tupleOffset + 1U] = frame.physicalYAt(index, static_cast<int>(y));
                xyzRegion[tupleOffset + 2U] = frame.physicalZAt(index);
                if (hasRgb)
                {
                    const std::size_t sourceOffset = index * 3U;
                    rgbRegion[tupleOffset] = frame.rgb[sourceOffset];
                    rgbRegion[tupleOffset + 1U] = frame.rgb[sourceOffset + 1U];
                    rgbRegion[tupleOffset + 2U] = frame.rgb[sourceOffset + 2U];
                }
                auxiliary.write(frame, index, out);
                ++out;
            }
        }
    }

    if (stop.requested())
    {
        if (rowPointStarts) rowPointStarts->clear();
        return GraphicsFrameError::InvalidInput;
    }

    PointCloudData cloud;
    // The length converter leaves Unspecified physical coordinates
    // unchanged; do not label their materialized values as millimetres.
    if (frame.lengthUnit == GraphicsLengthUnit::Unspecified)
        cloud.coordinateUnit = GraphicsLengthUnit::Unspecified;
    cloud.xyz = builder.seal(std::move(xyzRegion));
    if (hasRgb) cloud.rgb = builder.seal(std::move(rgbRegion));
    auxiliary.seal(builder, cloud.scalarFields);
    if (!cloud.isValid())
    {
        if (rowPointStarts) rowPointStarts->clear();
        return GraphicsFrameError::InvalidInput;
    }
    return cloud;
}

GraphicsResult<SurfaceMeshData> GraphicsRangeGeometry::buildSurfaceMesh(
    GraphicsFrameAssembler& builder,
    const RangeFrame& frame)
{
    if (!frame.canDerivePointCloud())
    {
        return GraphicsFrameError::InvalidInput;
    }

    const std::size_t width = static_cast<std::size_t>(frame.width);
    const std::size_t height = static_cast<std::size_t>(frame.height);
    const std::size_t pointCount = width * height;
    const bool hasRgb = frame.rgb.size() == pointCount * 3U;
    std::vector<std::int64_t> pointIds(pointCount, -1);
    std::size_t validPointCount = 0U;

    for (int y = 0; y < frame.height; ++y)
    {
        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * width
                + static_cast<std::size_t>(x);
            if (!frame.validMask.empty() && frame.validMask[index] == 0U)
            {
                continue;
            }
            const float physicalX = frame.physicalXAt(index, x);
            const float physicalY = frame.physicalYAt(index, y);
            const float physicalZ = frame.physicalZAt(index);
            if (!std::isfinite(physicalX) || !std::isfinite(physicalY) || !std::isfinite(physicalZ))
            {
                continue;
            }
            pointIds[index] = static_cast<std::int64_t>(validPointCount++);
        }
    }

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

    auto xyzRes = builder.reserve<float>(validPointCount * 3U);
    if (!xyzRes) return xyzRes.error();
    GraphicsWriteRegion<float> xyzRegion = std::move(xyzRes).value();

    auto triRes = builder.reserve<std::uint32_t>(triangleCount * 3U);
    if (!triRes) return triRes.error();
    GraphicsWriteRegion<std::uint32_t> triRegion = std::move(triRes).value();

    auto scalarRes = builder.reserve<float>(validPointCount);
    if (!scalarRes) return scalarRes.error();
    GraphicsWriteRegion<float> scalarRegion = std::move(scalarRes).value();

    GraphicsWriteRegion<std::uint8_t> rgbRegion;
    if (hasRgb)
    {
        auto rgbRes = builder.reserve<std::uint8_t>(validPointCount * 3U);
        if (!rgbRes) return rgbRes.error();
        rgbRegion = std::move(rgbRes).value();
    }
    RangeAuxiliaryFields auxiliary;
    const auto auxiliaryError = auxiliary.reserve(builder, frame, pointCount, validPointCount);
    if (auxiliaryError != GraphicsFrameError::None) return auxiliaryError;

    for (int y = 0; y < frame.height; ++y)
    {
        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * width
                + static_cast<std::size_t>(x);
            const std::int64_t pointId = pointIds[index];
            if (pointId < 0) continue;

            const auto dst = static_cast<std::size_t>(pointId);
            const std::size_t tupleOffset = dst * 3U;
            const float physicalZ = frame.physicalZAt(index);
            xyzRegion[tupleOffset] = frame.physicalXAt(index, x);
            xyzRegion[tupleOffset + 1U] = frame.physicalYAt(index, y);
            xyzRegion[tupleOffset + 2U] = physicalZ;
            scalarRegion[dst] = physicalZ;
            auxiliary.write(frame, index, dst);
            if (hasRgb)
            {
                const std::size_t colorOffset = index * 3U;
                rgbRegion[tupleOffset] = frame.rgb[colorOffset];
                rgbRegion[tupleOffset + 1U] = frame.rgb[colorOffset + 1U];
                rgbRegion[tupleOffset + 2U] = frame.rgb[colorOffset + 2U];
            }
        }
    }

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

    SurfaceMeshData mesh;
    if (frame.lengthUnit == GraphicsLengthUnit::Unspecified)
        mesh.coordinateUnit = GraphicsLengthUnit::Unspecified;
    mesh.xyz = builder.seal(std::move(xyzRegion));
    mesh.triangles = builder.seal(std::move(triRegion));
    mesh.scalars = builder.seal(std::move(scalarRegion));
    if (hasRgb)
    {
        mesh.rgb = builder.seal(std::move(rgbRegion));
    }
    auxiliary.seal(builder, mesh.scalarFields);
    if (!mesh.isValid())
    {
        return GraphicsFrameError::InvalidInput;
    }
    return mesh;
}

#undef GE_POINT_CLOUD_WRITE_STOP
#undef GRAPHICSENGINE_OMP_PARALLEL_FOR

GraphicsResult<RangeFrame> GraphicsRangeGeometry::restoreGrid(
    GraphicsFrameAssembler& builder, const PointCloudData& cloud)
{
    return restore(builder, cloud.xyz, cloud.coordinateUnit, nullptr);
}

GraphicsResult<RangeFrame> GraphicsRangeGeometry::restoreGrid(
    GraphicsFrameAssembler& builder, const SurfaceMeshData& mesh)
{
    return restore(builder, mesh.xyz, mesh.coordinateUnit, &mesh);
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

std::optional<ProjectionBounds> projectionBounds(
    const GraphicsSpan<float>& xyz)
{
    if (xyz.empty() || xyz.size() % 3 != 0) return std::nullopt;
    ProjectionBounds bounds;
    bounds.low.fill(std::numeric_limits<double>::infinity());
    bounds.high.fill(-std::numeric_limits<double>::infinity());
    for (std::size_t index = 0; index < xyz.size(); ++index)
    {
        const double value = xyz[index];
        if (!std::isfinite(value)) return std::nullopt;
        const auto axis = index % 3;
        bounds.low[axis] = std::min(bounds.low[axis], value);
        bounds.high[axis] = std::max(bounds.high[axis], value);
    }
    return bounds;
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

std::optional<ProjectionLayout> describeProjection(const GraphicsSpan<float>& xyz,
                                                   const ProjectionOptions& options)
{
    const auto axes = projectionAxes(options.plane);
    const auto bounds = projectionBounds(xyz);
    if (!axes || !bounds) return std::nullopt;
    const auto estimate = estimateProjection(*bounds, options);
    if (!estimate.fitsLimit()) return std::nullopt;
    return ProjectionLayout{{static_cast<int>(estimate.width), static_cast<int>(estimate.height)},
                            *axes, bounds->low, bounds->high};
}

GraphicsResult<ProjectionRasterRegions> projectionRaster(
    GraphicsFrameAssembler& builder,
    const ProjectionLayout& layout,
    const double spacing,
    const GraphicsLengthUnit unit)
{
    const auto count = static_cast<std::size_t>(layout.grid.width) * static_cast<std::size_t>(layout.grid.height);
    auto zRes = builder.reserve<float>(count);
    if (!zRes) return zRes.error();
    auto maskRes = builder.reserve<std::uint8_t>(count);
    if (!maskRes) return maskRes.error();

    ProjectionRasterRegions regions;
    regions.range.width = layout.grid.width;
    regions.range.height = layout.grid.height;
    regions.range.lengthUnit = unit;
    regions.range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    regions.range.xOffset = layout.low[layout.axes[0]];
    regions.range.yOffset = layout.low[layout.axes[1]];
    regions.range.xScale = regions.range.yScale = spacing;
    regions.zValues = std::move(zRes).value();
    regions.validMask = std::move(maskRes).value();
    std::fill_n(regions.zValues.data(), count, std::numeric_limits<float>::quiet_NaN());
    std::fill_n(regions.validMask.data(), count, std::uint8_t{0});
    return regions;
}
}

GraphicsResult<RangeFrame> GraphicsRangeGeometry::project(
    GraphicsFrameAssembler& builder, const PointCloudData& cloud, const ProjectionOptions& options,
    const std::atomic_bool* cancelled)
{
    using namespace GraphicsRangeGeometry::detail;
    if (stopRequested(cancelled) || !cloud.isValid()) return GraphicsFrameError::InvalidInput;
    const auto layout = describeProjection(cloud.xyz, options);
    if (!layout || stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;

    auto rasterRes = projectionRaster(builder, *layout, options.spacing, cloud.coordinateUnit);
    if (!rasterRes) return rasterRes.error();
    auto raster = std::move(rasterRes).value();
    auto& range = raster.range;
    const auto [u, v, depth] = layout->axes;
    const bool positive = options.side == ProjectionSide::Positive;
    for (std::size_t base = 0; base < cloud.xyz.size(); base += 3)
    {
        if (base % 12288 == 0 && stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
        const auto column = std::lround((cloud.xyz[base + u] - range.xOffset) / options.spacing);
        const auto row = std::lround((cloud.xyz[base + v] - range.yOffset) / options.spacing);
        const auto index = static_cast<std::size_t>(row) * range.width + column;
        const float z = cloud.xyz[base + depth];
        if (!raster.validMask[index] || (positive ? z > raster.zValues[index] : z < raster.zValues[index]))
        {
            raster.validMask[index] = 1;
            raster.zValues[index] = z;
        }
    }
#ifdef GRAPHICSENGINE_TEST_PROJECTION_CANCEL
    testBeforeProjectionSeal(cancelled);
#endif
    if (stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
    range.zValues = builder.seal(std::move(raster.zValues));
    range.validMask = builder.seal(std::move(raster.validMask));
    return range;
}


bool GraphicsRangeGeometry::canDeriveCartesianAbcView(const GraphicsSampleComponentResource& source) noexcept
{
    return bool(graphics::detail::CartesianAbcRows::describe(source));
}

GraphicsResult<GraphicsFrame> GraphicsRangeGeometry::deriveCartesianAbcView(
    GraphicsFrameContext& context, const GraphicsFrame& frame, std::string_view sourceId, std::string_view rangeId)
{
    const auto sources = frame.sourceComponents();
    const auto source = std::find_if(sources.begin(), sources.end(), [&](const auto& value) {
        return value.descriptor.id == sourceId;
    });
    if (source == sources.end()) return GraphicsFrameError::InvalidInput;
    const auto rows = graphics::detail::CartesianAbcRows::describe(*source);
    if (!rows) return GraphicsFrameError::InvalidInput;
    try
    {
        GraphicsFrameAssembler builder(context);
        builder.revise(frame);
        GraphicsRangeFrameLayout layout{rows->width,rows->height,{}};
        layout.channels.x = layout.channels.y = true;
        GraphicsRangeFrameWriter output(builder,layout);
        if (!output.isValid())
            return output.failure() == GraphicsRangeFrameWriterFailure::SizeLimitExceeded
                ? GraphicsFrameError::Capacity : GraphicsFrameError::Allocation;
        for (int y = 0; y < rows->height; ++y)
        {
            const auto start = static_cast<std::size_t>(y) * static_cast<std::size_t>(rows->width);
            rows->write(y,output.xData() + start,output.yData() + start,output.zData() + start);
        }
        auto range = output.takeFrame();
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        builder.addRange(rangeId,std::move(range),source->descriptor.displayName,source->descriptor.groupId);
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
