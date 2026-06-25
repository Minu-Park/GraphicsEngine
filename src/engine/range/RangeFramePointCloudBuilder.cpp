#include "RangeFramePointCloudBuilder.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace
{
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#define GRAPHICSENGINE_OMP_PARALLEL_FOR _Pragma("omp parallel for")
#else
#define GRAPHICSENGINE_OMP_PARALLEL_FOR
#endif

[[nodiscard]] float rangeFrameWorldX(const RangeFrame& frame, const std::size_t index, const int x) noexcept
{
    if (!frame.xValues.empty())
    {
        return frame.xValues[index];
    }

    return static_cast<float>(frame.xOffsetMm + static_cast<double>(x) * frame.xScaleMm);
}

[[nodiscard]] float rangeFrameWorldY(const RangeFrame& frame, const std::size_t index, const int y) noexcept
{
    if (!frame.yValues.empty())
    {
        return frame.yValues[index];
    }

    return static_cast<float>(frame.yOffsetMm + static_cast<double>(y) * frame.yScaleMm);
}

[[nodiscard]] float rangeFrameWorldZ(const RangeFrame& frame, const std::size_t index) noexcept
{
    return static_cast<float>(frame.zOffsetMm + static_cast<double>(frame.zValues[index]) * frame.zScaleMm);
}

[[nodiscard]] bool isRenderablePoint(const RangeFrame& frame,
                                     const std::size_t index,
                                     const int x,
                                     const int y) noexcept
{
    if (!frame.validMask.empty() && frame.validMask[index] == 0U)
    {
        return false;
    }

    return std::isfinite(rangeFrameWorldX(frame, index, x))
        && std::isfinite(rangeFrameWorldY(frame, index, y))
        && std::isfinite(rangeFrameWorldZ(frame, index));
}

[[nodiscard]] std::uint8_t intensityToRgb8(const float value, const bool useHighByte) noexcept
{
    if (!std::isfinite(value))
    {
        return 0U;
    }

    if (useHighByte)
    {
        const auto clamped = static_cast<std::uint16_t>(
            std::clamp(value, 0.0F, static_cast<float>(std::numeric_limits<std::uint16_t>::max())));
        return static_cast<std::uint8_t>(clamped >> 8U);
    }

    return static_cast<std::uint8_t>(std::clamp(value, 0.0F, 255.0F));
}
}

bool RangeFramePointCloudBuilder::canBuild(const RangeFrame& frame) noexcept
{
    if (!frame.isValid())
    {
        return false;
    }

    if (!std::isfinite(frame.zScaleMm) || !std::isfinite(frame.zOffsetMm))
    {
        return false;
    }

    if (frame.xValues.empty())
    {
        if (!std::isfinite(frame.xScaleMm) || !std::isfinite(frame.xOffsetMm))
        {
            return false;
        }
    }

    if (frame.yValues.empty())
    {
        if (!std::isfinite(frame.yScaleMm) || !std::isfinite(frame.yOffsetMm))
        {
            return false;
        }
    }

    return true;
}

PointCloudData RangeFramePointCloudBuilder::build(const RangeFrame& frame, const bool includeColors)
{
    PointCloudData cloud;
    if (!canBuild(frame))
    {
        return cloud;
    }

    const auto width = static_cast<std::size_t>(frame.width);
    const auto height = static_cast<std::size_t>(frame.height);
    const std::size_t pixelCount = width * height;
    const bool hasRgb = includeColors && frame.rgb.size() == pixelCount * 3U;
    const bool hasIntensity = includeColors && !hasRgb && frame.intensity.size() == pixelCount;
    const bool hasColors = hasRgb || hasIntensity;

    std::vector<std::size_t> rowValidCounts(height, 0U);
    std::vector<float> rowMaxIntensities(height, 0.0F);
    std::size_t validPointCount = 0U;
    float maxIntensity = 0.0F;

    GRAPHICSENGINE_OMP_PARALLEL_FOR
    for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
    {
        const auto y = static_cast<std::size_t>(ySigned);
        std::size_t rowCount = 0U;
        float rowMaxIntensity = 0.0F;
        for (std::size_t x = 0; x < width; ++x)
        {
            const std::size_t index = y * width + x;
            if (!isRenderablePoint(frame, index, static_cast<int>(x), static_cast<int>(y)))
            {
                continue;
            }

            ++rowCount;
            if (hasIntensity && std::isfinite(frame.intensity[index]))
            {
                rowMaxIntensity = std::max(rowMaxIntensity, frame.intensity[index]);
            }
        }

        rowValidCounts[y] = rowCount;
        rowMaxIntensities[y] = rowMaxIntensity;
    }

    for (std::size_t y = 0; y < height; ++y)
    {
        validPointCount += rowValidCounts[y];
        maxIntensity = std::max(maxIntensity, rowMaxIntensities[y]);
    }

    if (validPointCount == 0U)
    {
        return cloud;
    }

    const bool useHighByteIntensity = frame.intensityBits > 8U
        || (frame.intensityBits == 0U && maxIntensity > 255.0F);
    cloud.xyz.resize(validPointCount * 3U);
    if (hasColors)
    {
        cloud.rgb.resize(validPointCount * 3U);
    }

    if (validPointCount == pixelCount)
    {
        GRAPHICSENGINE_OMP_PARALLEL_FOR
        for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
        {
            const auto y = static_cast<std::size_t>(ySigned);
            for (std::size_t x = 0; x < width; ++x)
            {
                const std::size_t index = y * width + x;
                const std::size_t tupleOffset = index * 3U;
                cloud.xyz[tupleOffset] = rangeFrameWorldX(frame, index, static_cast<int>(x));
                cloud.xyz[tupleOffset + 1U] = rangeFrameWorldY(frame, index, static_cast<int>(y));
                cloud.xyz[tupleOffset + 2U] = rangeFrameWorldZ(frame, index);
                if (hasRgb)
                {
                    cloud.rgb[tupleOffset] = frame.rgb[tupleOffset];
                    cloud.rgb[tupleOffset + 1U] = frame.rgb[tupleOffset + 1U];
                    cloud.rgb[tupleOffset + 2U] = frame.rgb[tupleOffset + 2U];
                }
                else if (hasIntensity)
                {
                    const std::uint8_t gray = intensityToRgb8(frame.intensity[index], useHighByteIntensity);
                    cloud.rgb[tupleOffset] = gray;
                    cloud.rgb[tupleOffset + 1U] = gray;
                    cloud.rgb[tupleOffset + 2U] = gray;
                }
            }
        }

        return cloud;
    }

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
        const auto y = static_cast<std::size_t>(ySigned);
        std::size_t out = rowOffsets[y];
        for (std::size_t x = 0; x < width; ++x)
        {
            const std::size_t index = y * width + x;
            if (!isRenderablePoint(frame, index, static_cast<int>(x), static_cast<int>(y)))
            {
                continue;
            }

            const std::size_t tupleOffset = out * 3U;
            cloud.xyz[tupleOffset] = rangeFrameWorldX(frame, index, static_cast<int>(x));
            cloud.xyz[tupleOffset + 1U] = rangeFrameWorldY(frame, index, static_cast<int>(y));
            cloud.xyz[tupleOffset + 2U] = rangeFrameWorldZ(frame, index);
            if (hasRgb)
            {
                const std::size_t sourceOffset = index * 3U;
                cloud.rgb[tupleOffset] = frame.rgb[sourceOffset];
                cloud.rgb[tupleOffset + 1U] = frame.rgb[sourceOffset + 1U];
                cloud.rgb[tupleOffset + 2U] = frame.rgb[sourceOffset + 2U];
            }
            else if (hasIntensity)
            {
                const std::uint8_t gray = intensityToRgb8(frame.intensity[index], useHighByteIntensity);
                cloud.rgb[tupleOffset] = gray;
                cloud.rgb[tupleOffset + 1U] = gray;
                cloud.rgb[tupleOffset + 2U] = gray;
            }
            ++out;
        }
    }

    return cloud;
}

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR
