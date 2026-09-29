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

/**
 * Finite min/max over valid samples of a width x height grid. Rows are scanned
 * in parallel into per-row partials and combined serially, which avoids
 * OpenMP min/max reductions (not available in MSVC's OpenMP 2.0).
 */
[[nodiscard]] bool hasFiniteRange(const std::vector<float>& values,
                                  const std::vector<std::uint8_t>* validMask,
                                  const int width,
                                  const int height,
                                  std::vector<float>& rowMin,
                                  std::vector<float>& rowMax,
                                  std::vector<std::uint8_t>& rowFound,
                                  double& outMin,
                                  double& outMax)
{
    outMin = std::numeric_limits<double>::max();
    outMax = std::numeric_limits<double>::lowest();
    if (width <= 0 || height <= 0
        || values.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height))
    {
        return false;
    }

    const bool hasValidMask = validMask != nullptr && !validMask->empty();
    // Every row writes its entry below, so resizing reused scratch is enough.
    rowMin.resize(static_cast<std::size_t>(height));
    rowMax.resize(static_cast<std::size_t>(height));
    rowFound.resize(static_cast<std::size_t>(height));
#pragma omp parallel for schedule(static) if(shouldParallelizeRows(width, height))
    for (int y = 0; y < height; ++y)
    {
        const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        float minimum = std::numeric_limits<float>::max();
        float maximum = std::numeric_limits<float>::lowest();
        bool found = false;
        for (int x = 0; x < width; ++x)
        {
            const std::size_t index = rowOffset + static_cast<std::size_t>(x);
            if (hasValidMask && (index >= validMask->size() || (*validMask)[index] == 0U))
            {
                continue;
            }
            const float value = values[index];
            if (!std::isfinite(value))
            {
                continue;
            }
            minimum = std::min(minimum, value);
            maximum = std::max(maximum, value);
            found = true;
        }
        rowMin[static_cast<std::size_t>(y)] = minimum;
        rowMax[static_cast<std::size_t>(y)] = maximum;
        rowFound[static_cast<std::size_t>(y)] = found ? 1U : 0U;
    }

    bool foundValue = false;
    for (std::size_t y = 0; y < rowFound.size(); ++y)
    {
        if (rowFound[y] == 0U)
        {
            continue;
        }
        // Float min/max are exact, so widening afterwards matches a double scan.
        outMin = std::min(outMin, static_cast<double>(rowMin[y]));
        outMax = std::max(outMax, static_cast<double>(rowMax[y]));
        foundValue = true;
    }
    return foundValue;
}

using RgbBytes = std::array<uchar, 3>;

[[nodiscard]] uchar unitToByte(const double value) noexcept
{
    return static_cast<uchar>(std::clamp(value, 0.0, 1.0) * 255.0 + 0.5);
}

[[nodiscard]] RgbBytes colorToBytes(const std::array<double, 3>& color) noexcept
{
    return {unitToByte(color[0]), unitToByte(color[1]), unitToByte(color[2])};
}

/**
 * Rainbow table sampled at kRainbowLutSize evenly spaced normalized values.
 * The steepest channel changes by 4 * 255 levels over [0, 1], so nearest-entry
 * lookup differs from sampleRainbow() by at most one 8-bit level per channel.
 */
[[nodiscard]] const std::vector<RgbBytes>& rainbowLut()
{
    static const std::vector<RgbBytes> table = []()
    {
        constexpr int size = RangeFrameImageConverter::kRainbowLutSize;
        std::vector<RgbBytes> entries(static_cast<std::size_t>(size));
        for (int index = 0; index < size; ++index)
        {
            entries[static_cast<std::size_t>(index)] =
                colorToBytes(sampleRainbow(static_cast<double>(index) / static_cast<double>(size - 1)));
        }
        return entries;
    }();
    return table;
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
    QImage& buffer = acquireBuffer(frame.width, frame.height, QImage::Format_RGB888);
    // Resolve the writable pointer once; scanLine() on a QImage is non-const
    // and must not run concurrently inside the OpenMP rows.
    uchar* const pixels = buffer.bits();
    const qsizetype stride = buffer.bytesPerLine();
    const RgbBytes invalidColor = colorToBytes(kInvalidDataColor);

    if (resolved == ResolvedColorSource::Unavailable
        || (resolved != ResolvedColorSource::Rgb && !mappedValuesAvailable))
    {
#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
        for (int y = 0; y < frame.height; ++y)
        {
            uchar* const line = pixels + static_cast<qsizetype>(y) * stride;
            for (int x = 0; x < frame.width; ++x)
            {
                line[x * 3] = invalidColor[0];
                line[x * 3 + 1] = invalidColor[1];
                line[x * 3 + 2] = invalidColor[2];
            }
        }
        return buffer;
    }

    if (resolved == ResolvedColorSource::Rgb && rgbAvailable)
    {
#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
        for (int y = 0; y < frame.height; ++y)
        {
            uchar* const line = pixels + static_cast<qsizetype>(y) * stride;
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
        return buffer;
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
        if (!hasFiniteRange(*mappedValues, mappedValidityMask, frame.width, frame.height,
                            m_rowMin, m_rowMax, m_rowFound, displayMin, displayMax))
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

    // normalized * (size - 1) maps [0, 1] onto the table; +0.5 picks the nearest entry.
    const std::vector<RgbBytes>& lut = rainbowLut();
    const double lutScale = static_cast<double>(kRainbowLutSize - 1) / rangeSpan;
    const double lutMax = static_cast<double>(kRainbowLutSize - 1);
#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
    for (int y = 0; y < frame.height; ++y)
    {
        uchar* const line = pixels + static_cast<qsizetype>(y) * stride;
        const std::size_t rowOffset = static_cast<std::size_t>(y)
            * static_cast<std::size_t>(frame.width);
        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t index = rowOffset + static_cast<std::size_t>(x);
            const float value = (*mappedValues)[index];
            RgbBytes color = invalidColor;
            if (!isInvalidSample(index, value, mappedValidityMask))
            {
                // `!(p > 0)` also maps a NaN from 0 * inf (degenerate span) to the first entry.
                const double scaled = (static_cast<double>(value) - displayMin) * lutScale;
                const double position = !(scaled > 0.0) ? 0.0 : std::min(scaled, lutMax);
                color = lut[static_cast<std::size_t>(position + 0.5)];
            }
            line[x * 3] = color[0];
            line[x * 3 + 1] = color[1];
            line[x * 3 + 2] = color[2];
        }
    }
    return buffer;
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
    float* const heights = m_heightValues.data();
    const int width = frame.width;
    const int height = count == static_cast<std::size_t>(width) * static_cast<std::size_t>(frame.height)
        ? frame.height
        : 0;
#pragma omp parallel for schedule(static) if(shouldParallelizeRows(width, height))
    for (int y = 0; y < height; ++y)
    {
        const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        for (int x = 0; x < width; ++x)
        {
            // Rainbow/manual ranges retain the engine's canonical rendering unit.
            const std::size_t index = rowOffset + static_cast<std::size_t>(x);
            heights[index] = frame.physicalZAt(index, GraphicsLengthUnit::Millimeter);
        }
    }
}

QImage& RangeFrameImageConverter::acquireBuffer(const int width,
                                                const int height,
                                                const QImage::Format format)
{
    const QSize size(width, height);
    std::size_t slot = m_nextBuffer;
    // Prefer a buffer no returned image still references.
    for (std::size_t attempt = 0; attempt < m_buffers.size(); ++attempt)
    {
        const std::size_t candidate = (m_nextBuffer + attempt) % m_buffers.size();
        const QImage& image = m_buffers[candidate];
        if (image.isNull() || image.size() != size || image.format() != format || image.isDetached())
        {
            slot = candidate;
            break;
        }
    }
    m_nextBuffer = (slot + 1U) % m_buffers.size();

    QImage& buffer = m_buffers[slot];
    if (buffer.size() != size || buffer.format() != format)
    {
        buffer = QImage(width, height, format);
    }
    // A still-shared buffer is copied here so a returned image never changes.
    buffer.detach();
    return buffer;
}
