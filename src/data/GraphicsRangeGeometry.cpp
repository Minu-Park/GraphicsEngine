#include "GraphicsRangeGeometry.h"

#include "engine/GraphicsFrameBuilder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <vector>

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

GraphicsResult<RangeFrame> restore(GraphicsFrameBuilder& builder,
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
    range.xScale = x.pitch;
    range.yScale = y.pitch;
    range.xOffset = x.origin;
    range.yOffset = y.origin;
    range.zValues = builder.seal(std::move(zRegion));
    return range;
}
}

GraphicsResult<PointCloudData> GraphicsRangeGeometry::buildPointCloud(
    GraphicsFrameBuilder& builder,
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
    if ((cancelled && cancelled->load(std::memory_order_relaxed)) || !frame.canDerivePointCloud())
    {
        return GraphicsFrameError::InvalidInput;
    }

    const auto width = static_cast<std::size_t>(frame.width);
    const auto height = static_cast<std::size_t>(frame.height);
    const std::size_t pixelCount = width * height;
    const bool hasRgb = includeColors && frame.rgb.size() == pixelCount * 3U;
    const bool hasIntensity = includeColors && includeScalarFields
        && frame.intensity.size() == pixelCount;
    const bool hasConfidence = includeColors && includeScalarFields
        && frame.confidence.size() == pixelCount;

    std::vector<std::size_t> rowValidCounts(height, 0U);
    std::size_t validPointCount = 0U;

    GRAPHICSENGINE_OMP_PARALLEL_FOR
    for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
    {
        if (cancelled && cancelled->load(std::memory_order_relaxed)) continue;
        const auto y = static_cast<std::size_t>(ySigned);
        std::size_t rowCount = 0U;
        for (std::size_t x = 0; x < width; ++x)
        {
            if ((x & 4095U) == 0U && cancelled && cancelled->load(std::memory_order_relaxed)) break;
            const std::size_t index = y * width + x;
            if (!isRenderablePoint(frame, index, static_cast<int>(x), static_cast<int>(y)))
            {
                continue;
            }

            ++rowCount;
        }

        rowValidCounts[y] = rowCount;
    }

    if (cancelled && cancelled->load(std::memory_order_relaxed)) return GraphicsFrameError::InvalidInput;
    for (std::size_t y = 0; y < height; ++y)
    {
        validPointCount += rowValidCounts[y];
    }

    if (validPointCount == 0U || validPointCount > (std::numeric_limits<std::size_t>::max)() / 3U)
    {
        return GraphicsFrameError::InvalidInput;
    }

    if (cancelled && cancelled->load(std::memory_order_relaxed))
    {
        return GraphicsFrameError::InvalidInput;
    }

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
    GraphicsWriteRegion<float> intensityRegion;
    MeasurementFieldDescriptor intensityDesc;
    if (hasIntensity)
    {
        intensityDesc = frame.intensityField;
        if (!intensityDesc.isValid())
        {
            intensityDesc = {"intensity", "Intensity", "", MeasurementValueDomain::Native,
                             MeasurementSampleKind::Point, 0U};
        }
        intensityDesc.sampleKind = MeasurementSampleKind::Point;
        auto res = builder.reserve<float>(validPointCount);
        if (!res)
        {
            return res.error();
        }
        intensityRegion = std::move(res).value();
    }
    GraphicsWriteRegion<float> confidenceRegion;
    MeasurementFieldDescriptor confidenceDesc;
    if (hasConfidence)
    {
        confidenceDesc = frame.confidenceField;
        if (!confidenceDesc.isValid())
        {
            confidenceDesc = {"confidence", "Confidence", "", MeasurementValueDomain::Native,
                              MeasurementSampleKind::Point, 0U};
        }
        confidenceDesc.sampleKind = MeasurementSampleKind::Point;
        auto res = builder.reserve<float>(validPointCount);
        if (!res)
        {
            return res.error();
        }
        confidenceRegion = std::move(res).value();
    }

    if (rowPointStarts != nullptr)
    {
        rowPointStarts->resize(height + 1U);
        (*rowPointStarts)[0] = 0U;
        for (std::size_t y = 0; y < height; ++y)
        {
            (*rowPointStarts)[y + 1U] = (*rowPointStarts)[y] + rowValidCounts[y];
        }
    }

    if (validPointCount == pixelCount)
    {
        GRAPHICSENGINE_OMP_PARALLEL_FOR
        for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
        {
            if (cancelled && cancelled->load(std::memory_order_relaxed)) continue;
            const auto y = static_cast<std::size_t>(ySigned);
            for (std::size_t x = 0; x < width; ++x)
            {
                if ((x & 4095U) == 0U && cancelled && cancelled->load(std::memory_order_relaxed)) break;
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
                if (hasIntensity)
                {
                    intensityRegion[index] = auxiliaryColorValue(frame, index, true);
                }
                if (hasConfidence)
                {
                    confidenceRegion[index] = auxiliaryColorValue(frame, index, false);
                }
            }
        }

        if (cancelled && cancelled->load(std::memory_order_relaxed))
        {
            if (rowPointStarts) rowPointStarts->clear();
            return GraphicsFrameError::InvalidInput;
        }
    }
    else
    {
        std::vector<std::size_t> rowOffsets(height, 0U);
        std::size_t offset = 0U;
        for (std::size_t y = 0; y < height; ++y)
        {
            rowOffsets[y] = offset;
            offset += rowValidCounts[y];
        }

        GRAPHICSENGINE_OMP_PARALLEL_FOR
        for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
        {
            if (cancelled && cancelled->load(std::memory_order_relaxed)) continue;
            const auto y = static_cast<std::size_t>(ySigned);
            std::size_t out = rowOffsets[y];
            for (std::size_t x = 0; x < width; ++x)
            {
                if ((x & 4095U) == 0U && cancelled && cancelled->load(std::memory_order_relaxed)) break;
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
                if (hasIntensity)
                {
                    intensityRegion[out] = auxiliaryColorValue(frame, index, true);
                }
                if (hasConfidence)
                {
                    confidenceRegion[out] = auxiliaryColorValue(frame, index, false);
                }
                ++out;
            }
        }

        if (cancelled && cancelled->load(std::memory_order_relaxed))
        {
            if (rowPointStarts) rowPointStarts->clear();
            return GraphicsFrameError::InvalidInput;
        }
    }

    PointCloudData cloud;
    cloud.xyz = builder.seal(std::move(xyzRegion));
    if (hasRgb) cloud.rgb = builder.seal(std::move(rgbRegion));
    if (hasIntensity) cloud.scalarFields.push_back({"Intensity", builder.seal(std::move(intensityRegion)), intensityDesc});
    if (hasConfidence) cloud.scalarFields.push_back({"Confidence", builder.seal(std::move(confidenceRegion)), confidenceDesc});
    if (!cloud.isValid())
    {
        if (rowPointStarts) rowPointStarts->clear();
        return GraphicsFrameError::InvalidInput;
    }
    return cloud;
}

GraphicsResult<SurfaceMeshData> GraphicsRangeGeometry::buildSurfaceMesh(
    GraphicsFrameBuilder& builder,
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
            if (p00 >= 0 && p10 >= 0 && p11 >= 0) ++triangleCount;
            if (p00 >= 0 && p11 >= 0 && p01 >= 0) ++triangleCount;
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
            if (p00 >= 0 && p10 >= 0 && p11 >= 0)
            {
                triRegion[triWrite++] = static_cast<std::uint32_t>(p00);
                triRegion[triWrite++] = static_cast<std::uint32_t>(p10);
                triRegion[triWrite++] = static_cast<std::uint32_t>(p11);
            }
            if (p00 >= 0 && p11 >= 0 && p01 >= 0)
            {
                triRegion[triWrite++] = static_cast<std::uint32_t>(p00);
                triRegion[triWrite++] = static_cast<std::uint32_t>(p11);
                triRegion[triWrite++] = static_cast<std::uint32_t>(p01);
            }
        }
    }

    SurfaceMeshData mesh;
    mesh.xyz = builder.seal(std::move(xyzRegion));
    mesh.triangles = builder.seal(std::move(triRegion));
    mesh.scalars = builder.seal(std::move(scalarRegion));
    if (hasRgb)
    {
        mesh.rgb = builder.seal(std::move(rgbRegion));
    }
    if (!mesh.isValid())
    {
        return GraphicsFrameError::InvalidInput;
    }
    return mesh;
}

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR

GraphicsResult<RangeFrame> GraphicsRangeGeometry::restoreGrid(
    GraphicsFrameBuilder& builder, const PointCloudData& cloud)
{
    return restore(builder, cloud.xyz, cloud.coordinateUnit, nullptr);
}

GraphicsResult<RangeFrame> GraphicsRangeGeometry::restoreGrid(
    GraphicsFrameBuilder& builder, const SurfaceMeshData& mesh)
{
    return restore(builder, mesh.xyz, mesh.coordinateUnit, &mesh);
}
