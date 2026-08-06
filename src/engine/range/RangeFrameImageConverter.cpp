#include "RangeFrameImageConverter.h"

#include <QSize>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace
{
constexpr std::size_t kRangeOpenMpPixelThreshold = 512U * 1024U;

[[nodiscard]] bool shouldParallelizeRows(const int width, const int height) noexcept
{
    if (width <= 0 || height <= 0)
    {
        return false;
    }

    const std::size_t unsignedWidth = static_cast<std::size_t>(width);
    const std::size_t requiredRows =
        (kRangeOpenMpPixelThreshold + unsignedWidth - 1U) / unsignedWidth;
    return static_cast<std::size_t>(height) >= requiredRows;
}

[[nodiscard]] const std::vector<float>* channelValues(const RangeFrame& frame,
                                                       const RangeFrameChannel channel) noexcept
{
    switch (channel)
    {
    case RangeFrameChannel::Range:
        return &frame.zValues;
    case RangeFrameChannel::Intensity:
        return frame.intensity.empty() ? nullptr : &frame.intensity;
    case RangeFrameChannel::Confidence:
        return frame.confidence.empty() ? nullptr : &frame.confidence;
    }

    return nullptr;
}

[[nodiscard]] const std::vector<std::uint16_t>* rawChannelValues(
    const RangeFrame& frame,
    const RangeFrameChannel channel) noexcept
{
    switch (channel)
    {
    case RangeFrameChannel::Range:
        return frame.rangeRaw.empty() ? nullptr : &frame.rangeRaw;
    case RangeFrameChannel::Intensity:
        return frame.intensityRaw.empty() ? nullptr : &frame.intensityRaw;
    case RangeFrameChannel::Confidence:
        return frame.confidenceRaw.empty() ? nullptr : &frame.confidenceRaw;
    }

    return nullptr;
}

[[nodiscard]] const std::vector<float>* scalarValuesForOptions(
    const RangeFrame& frame,
    const RangeFrameChannel channel,
    const RangeImageDisplayOptions& options) noexcept
{
    switch (options.scalarSource)
    {
    case ScalarFieldSource::Height:
        return &frame.zValues;
    case ScalarFieldSource::Intensity:
        return frame.intensity.empty() ? nullptr : &frame.intensity;
    case ScalarFieldSource::Confidence:
        return frame.confidence.empty() ? nullptr : &frame.confidence;
    case ScalarFieldSource::Scalar:
        return channelValues(frame, channel);
    }

    return nullptr;
}

[[nodiscard]] const std::vector<std::uint16_t>* rawValuesForOptions(
    const RangeFrame& frame,
    const RangeFrameChannel channel,
    const RangeImageDisplayOptions& options) noexcept
{
    switch (options.scalarSource)
    {
    case ScalarFieldSource::Height:
        return frame.rangeRaw.empty() ? nullptr : &frame.rangeRaw;
    case ScalarFieldSource::Intensity:
        return frame.intensityRaw.empty() ? nullptr : &frame.intensityRaw;
    case ScalarFieldSource::Confidence:
        return frame.confidenceRaw.empty() ? nullptr : &frame.confidenceRaw;
    case ScalarFieldSource::Scalar:
        return rawChannelValues(frame, channel);
    }

    return nullptr;
}

[[nodiscard]] bool hasRgb(const RangeFrame& frame, const std::size_t pixelCount) noexcept
{
    return frame.rgb.size() == pixelCount * 3U;
}

[[nodiscard]] bool hasFiniteRange(const std::vector<float>& values,
                                  const std::vector<std::uint8_t>& validMask,
                                  double& outMin,
                                  double& outMax) noexcept
{
    const bool hasValidMask = !validMask.empty();
    bool foundValue = false;
    outMin = std::numeric_limits<double>::max();
    outMax = std::numeric_limits<double>::lowest();
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        if (hasValidMask && validMask[index] == 0U)
        {
            continue;
        }
        const double value = static_cast<double>(values[index]);
        if (!std::isfinite(value))
        {
            continue;
        }
        outMin = std::min(outMin, value);
        outMax = std::max(outMax, value);
        foundValue = true;
    }
    return foundValue;
}

[[nodiscard]] double safeRangeMax(const double minValue, const double maxValue) noexcept
{
    return maxValue > minValue ? maxValue : minValue + 1.0;
}

[[nodiscard]] bool isInvalidSample(const RangeFrame& frame,
                                   const std::size_t index,
                                   const float value) noexcept
{
    return (!frame.validMask.empty() && frame.validMask[index] == 0U)
        || !std::isfinite(value);
}

[[nodiscard]] std::array<double, 3> invalidOrSolidColor(
    const RangeImageDisplayOptions& options,
    const bool invalid) noexcept
{
    return invalid ? options.invalidColor : options.solidColor;
}
}

QImage RangeFrameImageConverter::convert(const RangeFrame& frame,
                                         const RangeFrameChannel channel,
                                         const RangeImageDisplayOptions& displayOpts)
{
    if (!frame.isValid())
    {
        return {};
    }

    const std::size_t pixelCount = static_cast<std::size_t>(frame.width)
        * static_cast<std::size_t>(frame.height);
    const std::vector<float>* selectedValues = scalarValuesForOptions(frame, channel, displayOpts);
    std::vector<float> rawScalarFallback;
    if ((selectedValues == nullptr || selectedValues->size() != pixelCount)
        && displayOpts.scalarSource != ScalarFieldSource::Height)
    {
        if (const auto* rawValues = rawValuesForOptions(frame, channel, displayOpts);
            rawValues != nullptr && rawValues->size() == pixelCount)
        {
            rawScalarFallback.resize(pixelCount);
            std::transform(rawValues->begin(), rawValues->end(), rawScalarFallback.begin(),
                           [](const std::uint16_t value)
                           {
                               return static_cast<float>(value);
                           });
            selectedValues = &rawScalarFallback;
        }
    }

    const bool selectedHasValues = selectedValues != nullptr
        && selectedValues->size() == pixelCount;
    const bool heightHasValues = frame.zValues.size() == pixelCount;
    const bool rgbAvailable = hasRgb(frame, pixelCount);
    const ColorSource resolved = resolveColorSource(displayOpts,
                                                    rgbAvailable,
                                                    selectedHasValues,
                                                    heightHasValues);
    const bool invalidFallback = !isColorSourceAvailable(displayOpts.colorMode,
                                                           rgbAvailable,
                                                           selectedHasValues,
                                                           heightHasValues)
        && displayOpts.missingDataFallback == MissingColorDataFallback::Invalid;

    const std::vector<float>* mappedValues = selectedValues;
    if (resolved == ColorSource::Height)
    {
        mappedValues = &frame.zValues;
    }

    const bool mappedValuesAvailable = mappedValues != nullptr
        && mappedValues->size() == pixelCount;
    const auto* rawValues = rawValuesForOptions(frame, channel, displayOpts);
    const bool preserveAuxiliaryGrayscale = displayOpts.scalarSource == ScalarFieldSource::Scalar
        && channel != RangeFrameChannel::Range;
    const bool preserveNativeGrayscale = resolved == ColorSource::Scalar
        && displayOpts.colorMap == ColorMap::Grayscale
        && displayOpts.scalarRangeMode == ScalarRangeMode::FrameAuto
        && mappedValuesAvailable
        && ((rawValues != nullptr && rawValues->size() == pixelCount)
            || preserveAuxiliaryGrayscale);
    const bool useColorImage = resolved == ColorSource::Rgb
        || (mappedValuesAvailable && displayOpts.colorMap != ColorMap::Grayscale)
        || resolved == ColorSource::Solid;

    ensureBuffer(frame.width,
                 frame.height,
                 useColorImage ? QImage::Format_RGB888 : QImage::Format_Grayscale16);
    m_buffer.detach();

    if (resolved == ColorSource::Solid || !mappedValuesAvailable)
    {
        const auto color = invalidOrSolidColor(displayOpts, invalidFallback);
        if (useColorImage)
        {
#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
            for (int y = 0; y < frame.height; ++y)
            {
                auto* line = m_buffer.scanLine(y);
                for (int x = 0; x < frame.width; ++x)
                {
                    line[x * 3] = static_cast<uchar>(std::clamp(color[0], 0.0, 1.0) * 255.0 + 0.5);
                    line[x * 3 + 1] = static_cast<uchar>(std::clamp(color[1], 0.0, 1.0) * 255.0 + 0.5);
                    line[x * 3 + 2] = static_cast<uchar>(std::clamp(color[2], 0.0, 1.0) * 255.0 + 0.5);
                }
            }
        }
        else
        {
            m_buffer.fill(0);
        }
        return m_buffer;
    }

    if (resolved == ColorSource::Rgb && rgbAvailable)
    {
#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
        for (int y = 0; y < frame.height; ++y)
        {
            auto* line = m_buffer.scanLine(y);
            const std::size_t rowOffset = static_cast<std::size_t>(y)
                * static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width; ++x)
            {
                const std::size_t index = rowOffset + static_cast<std::size_t>(x);
                const bool invalid = !frame.validMask.empty() && frame.validMask[index] == 0U;
                if (invalid)
                {
                    const auto color = displayOpts.invalidColor;
                    line[x * 3] = static_cast<uchar>(std::clamp(color[0], 0.0, 1.0) * 255.0 + 0.5);
                    line[x * 3 + 1] = static_cast<uchar>(std::clamp(color[1], 0.0, 1.0) * 255.0 + 0.5);
                    line[x * 3 + 2] = static_cast<uchar>(std::clamp(color[2], 0.0, 1.0) * 255.0 + 0.5);
                    continue;
                }
                const std::size_t sourceOffset = index * 3U;
                line[x * 3] = frame.rgb[sourceOffset];
                line[x * 3 + 1] = frame.rgb[sourceOffset + 1U];
                line[x * 3 + 2] = frame.rgb[sourceOffset + 2U];
            }
        }
        return m_buffer;
    }

    double displayMin = 0.0;
    double displayMax = 1.0;
    if (displayOpts.scalarRangeMode == ScalarRangeMode::Fixed)
    {
        displayMin = displayOpts.fixedScalarMin;
        displayMax = displayOpts.fixedScalarMax;
    }
    else if (displayOpts.scalarRangeMode == ScalarRangeMode::FirstFrame && m_hasPinnedRange)
    {
        displayMin = m_pinnedMin;
        displayMax = m_pinnedMax;
    }
    else
    {
        if (!hasFiniteRange(*mappedValues, frame.validMask, displayMin, displayMax))
        {
            displayMin = 0.0;
            displayMax = 1.0;
        }
        if (displayOpts.scalarRangeMode == ScalarRangeMode::FirstFrame)
        {
            m_pinnedMin = static_cast<float>(displayMin);
            m_pinnedMax = static_cast<float>(displayMax);
            m_hasPinnedRange = true;
        }
    }
    displayMax = safeRangeMax(displayMin, displayMax);
    const double rangeSpan = displayMax - displayMin;

    if (preserveNativeGrayscale)
    {
#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
        for (int y = 0; y < frame.height; ++y)
        {
            auto* line = reinterpret_cast<quint16*>(m_buffer.scanLine(y));
            const std::size_t rowOffset = static_cast<std::size_t>(y)
                * static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width; ++x)
            {
                const std::size_t index = rowOffset + static_cast<std::size_t>(x);
                const float value = (*mappedValues)[index];
                if (isInvalidSample(frame, index, value))
                {
                    line[x] = 0U;
                }
                else if (rawValues != nullptr && rawValues->size() == pixelCount)
                {
                    line[x] = rawValues->at(index);
                }
                else
                {
                    line[x] = static_cast<quint16>(std::clamp(static_cast<double>(value),
                                                               0.0,
                                                               65535.0));
                }
            }
        }
        return m_buffer;
    }

    if (useColorImage)
    {
#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
        for (int y = 0; y < frame.height; ++y)
        {
            auto* line = m_buffer.scanLine(y);
            const std::size_t rowOffset = static_cast<std::size_t>(y)
                * static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width; ++x)
            {
                const std::size_t index = rowOffset + static_cast<std::size_t>(x);
                const float value = (*mappedValues)[index];
                const bool invalid = isInvalidSample(frame, index, value);
                const auto color = invalid
                    ? displayOpts.invalidColor
                    : sampleGraphicsColorMap(displayOpts.colorMap,
                                             (static_cast<double>(value) - displayMin) / rangeSpan);
                line[x * 3] = static_cast<uchar>(std::clamp(color[0], 0.0, 1.0) * 255.0 + 0.5);
                line[x * 3 + 1] = static_cast<uchar>(std::clamp(color[1], 0.0, 1.0) * 255.0 + 0.5);
                line[x * 3 + 2] = static_cast<uchar>(std::clamp(color[2], 0.0, 1.0) * 255.0 + 0.5);
            }
        }
        return m_buffer;
    }

#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
    for (int y = 0; y < frame.height; ++y)
    {
        auto* line = reinterpret_cast<quint16*>(m_buffer.scanLine(y));
        const std::size_t rowOffset = static_cast<std::size_t>(y)
            * static_cast<std::size_t>(frame.width);
        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t index = rowOffset + static_cast<std::size_t>(x);
            const float value = (*mappedValues)[index];
            if (isInvalidSample(frame, index, value))
            {
                line[x] = 0U;
                continue;
            }
            const double normalized = (static_cast<double>(value) - displayMin) / rangeSpan;
            line[x] = static_cast<quint16>(std::clamp(normalized, 0.0, 1.0) * 65535.0 + 0.5);
        }
    }

    return m_buffer;
}

void RangeFrameImageConverter::resetPinnedRange()
{
    m_pinnedMin = 0.0F;
    m_pinnedMax = 1.0F;
    m_hasPinnedRange = false;
}

void RangeFrameImageConverter::scanMinMax(const std::vector<float>& values,
                                          const std::vector<uint8_t>& validMask,
                                          const std::size_t count,
                                          float& outMin,
                                          float& outMax)
{
    double minValue = 0.0;
    double maxValue = 1.0;
    const std::vector<float> limited(values.begin(), values.begin() + std::min(count, values.size()));
    if (hasFiniteRange(limited, validMask, minValue, maxValue))
    {
        outMin = static_cast<float>(minValue);
        outMax = static_cast<float>(maxValue);
    }
    else
    {
        outMin = 0.0F;
        outMax = 1.0F;
    }
}

void RangeFrameImageConverter::ensureBuffer(const int width,
                                            const int height,
                                            const QImage::Format format)
{
    if (m_buffer.size() == QSize(width, height) && m_buffer.format() == format)
    {
        return;
    }

    m_buffer = QImage(width, height, format);
}

void RangeFrameImageConverter::clearBuffer()
{
    if (!m_buffer.isNull())
    {
        m_buffer.fill(0);
    }
}
