#include "RangeFramePointCloudBuilder.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace
{
#define GRAPHICSENGINE_OMP_PARALLEL_FOR _Pragma("omp parallel for")

[[nodiscard]] float rangeFrameWorldX(const RangeFrame& frame, const std::size_t index, const int x) noexcept
{
    return frame.worldXAt(index, x, GraphicsLengthUnit::Millimeter);
}

[[nodiscard]] float rangeFrameWorldY(const RangeFrame& frame, const std::size_t index, const int y) noexcept
{
    return frame.worldYAt(index, y, GraphicsLengthUnit::Millimeter);
}

[[nodiscard]] float rangeFrameWorldZ(const RangeFrame& frame, const std::size_t index) noexcept
{
    return frame.worldZAt(index, GraphicsLengthUnit::Millimeter);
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

}

bool RangeFramePointCloudBuilder::canBuild(const RangeFrame& frame) noexcept
{
    if (!frame.isValid())
    {
        return false;
    }

    if (!std::isfinite(frame.zScale) || !std::isfinite(frame.zOffset))
    {
        return false;
    }

    if (frame.xValues.empty())
    {
        if (!std::isfinite(frame.xScale) || !std::isfinite(frame.xOffset))
        {
            return false;
        }
    }

    if (frame.yValues.empty())
    {
        if (!std::isfinite(frame.yScale) || !std::isfinite(frame.yOffset))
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
    const bool hasIntensity = includeColors && frame.intensity.size() == pixelCount;
    const bool hasConfidence = includeColors && frame.confidence.size() == pixelCount;

    std::vector<std::size_t> rowValidCounts(height, 0U);
    std::size_t validPointCount = 0U;

    GRAPHICSENGINE_OMP_PARALLEL_FOR
    for (std::ptrdiff_t ySigned = 0; ySigned < static_cast<std::ptrdiff_t>(height); ++ySigned)
    {
        const auto y = static_cast<std::size_t>(ySigned);
        std::size_t rowCount = 0U;
        for (std::size_t x = 0; x < width; ++x)
        {
            const std::size_t index = y * width + x;
            if (!isRenderablePoint(frame, index, static_cast<int>(x), static_cast<int>(y)))
            {
                continue;
            }

            ++rowCount;
        }

        rowValidCounts[y] = rowCount;
    }

    for (std::size_t y = 0; y < height; ++y)
    {
        validPointCount += rowValidCounts[y];
    }

    if (validPointCount == 0U)
    {
        return cloud;
    }

    cloud.xyz.resize(validPointCount * 3U);
    if (hasRgb)
    {
        cloud.rgb.resize(validPointCount * 3U);
    }
    if (hasIntensity)
    {
        MeasurementFieldDescriptor field = frame.intensityField;
        if (!field.isValid())
        {
            field = {"intensity", "Intensity", "", MeasurementValueDomain::Native,
                     MeasurementSampleKind::Point, 0U};
        }
        cloud.scalarFields.push_back({"Intensity", std::vector<float>(validPointCount), field});
    }
    if (hasConfidence)
    {
        MeasurementFieldDescriptor field = frame.confidenceField;
        if (!field.isValid())
        {
            field = {"confidence", "Confidence", "", MeasurementValueDomain::Native,
                     MeasurementSampleKind::Point, 0U};
        }
        cloud.scalarFields.push_back({"Confidence", std::vector<float>(validPointCount), field});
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
                for (ScalarField& field : cloud.scalarFields)
                {
                    const auto& sourceValues = field.name == "Intensity"
                        ? frame.intensity
                        : frame.confidence;
                    field.values[index] = sourceValues[index];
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
            for (ScalarField& field : cloud.scalarFields)
            {
                const auto& sourceValues = field.name == "Intensity"
                    ? frame.intensity
                    : frame.confidence;
                field.values[out] = sourceValues[index];
            }
            ++out;
        }
    }

    return cloud;
}

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR
