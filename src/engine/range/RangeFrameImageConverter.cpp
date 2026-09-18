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

[[nodiscard]] RainbowRangeKey rainbowRangeKeyFor(
    const RangeFrameChannel channel,
    const RangeImageDisplayOptions& options) noexcept
{
    switch (options.scalarSource)
    {
    case ScalarFieldSource::Height:
        return RainbowRangeKey::Height;
    case ScalarFieldSource::Intensity:
        return RainbowRangeKey::Intensity;
    case ScalarFieldSource::Confidence:
        return RainbowRangeKey::Confidence;
    case ScalarFieldSource::Scalar:
        switch (channel)
        {
        case RangeFrameChannel::Range:
            // Range2D's range/depth channel shares the canonical Z domain
            // used by Surface3D and PointCloud3D Height coloring.
            return RainbowRangeKey::Height;
        case RangeFrameChannel::Intensity:
            return RainbowRangeKey::Intensity;
        case RangeFrameChannel::Confidence:
            return RainbowRangeKey::Confidence;
        }
    }

    return RainbowRangeKey::Scalar;
}

[[nodiscard]] bool hasRgb(const RangeFrame& frame, const std::size_t pixelCount) noexcept
{
    return frame.rgb.size() == pixelCount * 3U;
}

[[nodiscard]] bool hasFiniteRange(const std::vector<float>& values,
                                  const std::vector<std::uint8_t>* validMask,
                                  double& outMin,
                                  double& outMax) noexcept
{
    const bool hasValidMask = validMask != nullptr && !validMask->empty();
    bool foundValue = false;
    outMin = std::numeric_limits<double>::max();
    outMax = std::numeric_limits<double>::lowest();
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        if (hasValidMask && (index >= validMask->size() || (*validMask)[index] == 0U))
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

[[nodiscard]] const std::vector<std::uint8_t>* validityMaskFor(
    const RangeFrame& frame,
    const RangeFrameChannel channel,
    const ScalarFieldSource scalarSource,
    const ResolvedColorSource resolved) noexcept
{
    if (resolved == ResolvedColorSource::Rgb || resolved == ResolvedColorSource::Unavailable)
    {
        return nullptr;
    }

    if (resolved == ResolvedColorSource::Height
        || scalarSource == ScalarFieldSource::Height)
    {
        return frame.validMask.empty() ? nullptr : &frame.validMask;
    }

    const RangeFrameChannel selectedChannel = scalarSource == ScalarFieldSource::Scalar
        ? channel
        : (scalarSource == ScalarFieldSource::Intensity
               ? RangeFrameChannel::Intensity
               : RangeFrameChannel::Confidence);
    switch (selectedChannel)
    {
    case RangeFrameChannel::Range:
        return frame.validMask.empty() ? nullptr : &frame.validMask;
    case RangeFrameChannel::Intensity:
        return frame.intensityValidMask.empty() ? nullptr : &frame.intensityValidMask;
    case RangeFrameChannel::Confidence:
        return frame.confidenceValidMask.empty() ? nullptr : &frame.confidenceValidMask;
    }

    return nullptr;
}

[[nodiscard]] double safeRangeMax(const double minValue, const double maxValue) noexcept
{
    return maxValue > minValue ? maxValue : minValue + 1.0;
}

[[nodiscard]] bool isInvalidSample(const std::size_t index,
                                   const float value,
                                   const std::vector<std::uint8_t>* validMask) noexcept
{
    return (validMask != nullptr
            && !validMask->empty()
            && (index >= validMask->size() || (*validMask)[index] == 0U))
        || !std::isfinite(value);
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
    const RainbowRangeKey rangeKey = rainbowRangeKeyFor(channel, displayOpts);
    if (m_hasPinnedRange && m_pinnedRangeKey != rangeKey)
    {
        m_hasPinnedRange = false;
    }
    m_pinnedRangeKey = rangeKey;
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
    const ResolvedColorSource resolved = resolveColorSource(displayOpts,
                                                            rgbAvailable,
                                                            selectedHasValues,
                                                            heightHasValues);
    const std::vector<float>* mappedValues = selectedValues;
    const bool rangeChannelUsesHeight = displayOpts.scalarSource == ScalarFieldSource::Scalar
        && channel == RangeFrameChannel::Range;
    if (resolved == ResolvedColorSource::Height
        || (resolved == ResolvedColorSource::Scalar && rangeChannelUsesHeight))
    {
        rebuildHeightValues(frame, pixelCount);
        mappedValues = &m_heightValues;
    }

    const bool mappedValuesAvailable = mappedValues != nullptr
        && mappedValues->size() == pixelCount;
    const std::vector<std::uint8_t>* mappedValidityMask = validityMaskFor(
        frame,
        channel,
        displayOpts.scalarSource,
        resolved);
    const bool useColorImage = true;

    ensureBuffer(frame.width, frame.height, QImage::Format_RGB888);
    m_buffer.detach();

    if (resolved == ResolvedColorSource::Unavailable
        || (resolved != ResolvedColorSource::Rgb && !mappedValuesAvailable))
    {
        const auto color = kInvalidDataColor;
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
        return m_buffer;
    }

    if (resolved == ResolvedColorSource::Rgb && rgbAvailable)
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
        const auto& range = displayOpts.rainbowRanges.at(rangeKey);
        displayMin = range.minimum;
        displayMax = range.maximum;
    }
    else if (displayOpts.scalarRangeMode == ScalarRangeMode::FirstFrame && m_hasPinnedRange)
    {
        displayMin = m_pinnedMin;
        displayMax = m_pinnedMax;
    }
    else
    {
        if (!hasFiniteRange(*mappedValues, mappedValidityMask, displayMin, displayMax))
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
                const bool invalid = isInvalidSample(index, value, mappedValidityMask);
                const auto color = invalid
                    ? kInvalidDataColor
                    : sampleRainbow((static_cast<double>(value) - displayMin) / rangeSpan);
                line[x * 3] = static_cast<uchar>(std::clamp(color[0], 0.0, 1.0) * 255.0 + 0.5);
                line[x * 3 + 1] = static_cast<uchar>(std::clamp(color[1], 0.0, 1.0) * 255.0 + 0.5);
                line[x * 3 + 2] = static_cast<uchar>(std::clamp(color[2], 0.0, 1.0) * 255.0 + 0.5);
            }
        }
        return m_buffer;
    }

    return m_buffer;
}

void RangeFrameImageConverter::resetPinnedRange()
{
    m_pinnedMin = 0.0F;
    m_pinnedMax = 1.0F;
    m_hasPinnedRange = false;
}

void RangeFrameImageConverter::rebuildHeightValues(const RangeFrame& frame,
                                                   const std::size_t count)
{
    m_heightValues.resize(count);
    for (std::size_t index = 0; index < count; ++index)
    {
        // Rainbow/manual ranges retain the engine's canonical rendering unit.
        m_heightValues[index] = frame.physicalZAt(index, GraphicsLengthUnit::Millimeter);
    }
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
    if (hasFiniteRange(limited,
                       validMask.empty() ? nullptr : &validMask,
                       minValue,
                       maxValue))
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
