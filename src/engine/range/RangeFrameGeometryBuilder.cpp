#include "RangeFrameGeometryBuilder.h"

#include "engine/GraphicsFrameBuilder.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace
{
#define GRAPHICSENGINE_OMP_PARALLEL_FOR _Pragma("omp parallel for")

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

}

PointCloudData RangeFrameGeometryBuilder::buildPointCloud(
    const RangeFrame& frame,
    const bool includeColors,
    std::vector<std::size_t>* const rowPointStarts,
    const std::atomic<bool>* const cancelled,
    const bool includeScalarFields)
{
    PointCloudData cloud;
    if (rowPointStarts != nullptr)
    {
        rowPointStarts->clear();
    }
    if ((cancelled && cancelled->load(std::memory_order_relaxed)) || !frame.canDerivePointCloud())
    {
        return cloud;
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

    if (cancelled && cancelled->load(std::memory_order_relaxed)) return {};
    for (std::size_t y = 0; y < height; ++y)
    {
        validPointCount += rowValidCounts[y];
    }

    if (validPointCount == 0U)
    {
        return cloud;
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

    if (cancelled && cancelled->load(std::memory_order_relaxed)) {
        if (rowPointStarts) rowPointStarts->clear();
        return {};
    }
    GraphicsFrameBuilder builder;
    auto xyzRes = builder.reserve<float>(validPointCount * 3U);
    if (!xyzRes)
    {
        if (rowPointStarts) rowPointStarts->clear();
        return {};
    }
    GraphicsWriteRegion<float> xyzRegion = std::move(xyzRes).value();
    GraphicsWriteRegion<std::uint8_t> rgbRegion;
    if (hasRgb)
    {
        auto rgbRes = builder.reserve<std::uint8_t>(validPointCount * 3U);
        if (!rgbRes)
        {
            if (rowPointStarts) rowPointStarts->clear();
            return {};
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
            if (rowPointStarts) rowPointStarts->clear();
            return {};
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
            if (rowPointStarts) rowPointStarts->clear();
            return {};
        }
        confidenceRegion = std::move(res).value();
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

        if (cancelled && cancelled->load(std::memory_order_relaxed)) {
            if (rowPointStarts) rowPointStarts->clear();
            return {};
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

        if (cancelled && cancelled->load(std::memory_order_relaxed)) {
            if (rowPointStarts) rowPointStarts->clear();
            return {};
        }
    }

    cloud.xyz = builder.seal(std::move(xyzRegion));
    if (hasRgb) cloud.rgb = builder.seal(std::move(rgbRegion));
    if (hasIntensity) cloud.scalarFields.push_back({"Intensity", builder.seal(std::move(intensityRegion)), intensityDesc});
    if (hasConfidence) cloud.scalarFields.push_back({"Confidence", builder.seal(std::move(confidenceRegion)), confidenceDesc});
    return cloud;
}

std::optional<SurfaceMeshData> RangeFrameGeometryBuilder::buildSurfaceMesh(const RangeFrame& frame)
{
    if (!frame.canDerivePointCloud())
    {
        return std::nullopt;
    }

    const std::size_t width = static_cast<std::size_t>(frame.width);
    const std::size_t height = static_cast<std::size_t>(frame.height);
    const std::size_t pointCount = width * height;
    const bool hasRgb = frame.rgb.size() == pointCount * 3U;
    std::vector<std::int64_t> pointIds(pointCount, -1);
    std::vector<float> xyz;
    std::vector<float> scalars;
    std::vector<std::uint8_t> rgb;
    std::vector<std::uint32_t> triangles;
    xyz.reserve(pointCount * 3U);
    scalars.reserve(pointCount);
    if (hasRgb)
    {
        rgb.reserve(pointCount * 3U);
    }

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

            pointIds[index] = static_cast<std::int64_t>(xyz.size() / 3U);
            xyz.insert(xyz.end(), {physicalX, physicalY, physicalZ});
            scalars.push_back(physicalZ);
            if (hasRgb)
            {
                const std::size_t colorOffset = index * 3U;
                rgb.insert(rgb.end(), frame.rgb.begin() + static_cast<std::ptrdiff_t>(colorOffset),
                           frame.rgb.begin() + static_cast<std::ptrdiff_t>(colorOffset + 3U));
            }
        }
    }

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
                triangles.insert(triangles.end(), {
                    static_cast<std::uint32_t>(p00),
                    static_cast<std::uint32_t>(p10),
                    static_cast<std::uint32_t>(p11)});
            }
            if (p00 >= 0 && p11 >= 0 && p01 >= 0)
            {
                triangles.insert(triangles.end(), {
                    static_cast<std::uint32_t>(p00),
                    static_cast<std::uint32_t>(p11),
                    static_cast<std::uint32_t>(p01)});
            }
        }
    }

    GraphicsFrameBuilder builder;
    auto xyzSpan = builder.adopt(std::move(xyz));
    auto triSpan = builder.adopt(std::move(triangles));
    auto scalarSpan = builder.adopt(std::move(scalars));
    auto rgbSpan = builder.adopt(std::move(rgb));
    if (!xyzSpan || !triSpan || !scalarSpan || !rgbSpan)
    {
        return std::nullopt;
    }
    SurfaceMeshData mesh;
    mesh.xyz = std::move(xyzSpan).value();
    mesh.triangles = std::move(triSpan).value();
    mesh.scalars = std::move(scalarSpan).value();
    mesh.rgb = std::move(rgbSpan).value();
    return mesh.isValid() ? std::optional<SurfaceMeshData>(std::move(mesh)) : std::nullopt;
}

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR
