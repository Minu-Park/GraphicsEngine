#include "RangeFrameImageConverter.h"

#include <QSize>

#include <cmath>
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

[[nodiscard]] const std::vector<float>* channelValues(const RangeFrame& frame, const RangeFrameChannel channel) noexcept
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
}

QImage RangeFrameImageConverter::convert(const RangeFrame& frame, const RangeFrameChannel channel,
                                         const RangeImageDisplayOptions& displayOpts)
{
    if (!frame.isValid())
    {
        return {};
    }

    ensureBuffer(frame.width, frame.height);
    m_buffer.detach();
    const std::vector<float>* values = channelValues(frame, channel);
    if (values == nullptr)
    {
        clearBuffer();
        return m_buffer;
    }

    const bool hasValidMask = !frame.validMask.empty();
    if (const auto* rawValues = rawChannelValues(frame, channel))
    {
#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
        for (int y = 0; y < frame.height; ++y)
        {
            auto* line = reinterpret_cast<quint16*>(m_buffer.scanLine(y));
            const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width; ++x)
            {
                const std::size_t index = rowOffset + static_cast<std::size_t>(x);
                line[x] = hasValidMask && frame.validMask[index] == 0U ? 0U : rawValues->at(index);
            }
        }
        return m_buffer;
    }

    // Float-only sources have no native integer codes. Keep the existing
    // physical-value fallback until their adapters provide an explicit raw
    // channel, rather than inventing a 16-bit quantization policy here.
    const bool normalizeRange = channel == RangeFrameChannel::Range;

    // Determine display min/max for Range channel.
    float displayMin = 0.0F;
    float displayMax = 1.0F;

    if (normalizeRange)
    {
        const auto mode = displayOpts.scalarRangeMode;
        const std::size_t totalPixels = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);

        if (mode == RangeImageScalarRangeMode::Fixed)
        {
            displayMin = static_cast<float>(displayOpts.fixedScalarMin);
            displayMax = static_cast<float>(displayOpts.fixedScalarMax);
        }
        else if (mode == RangeImageScalarRangeMode::FirstFrame && m_hasPinnedRange)
        {
            displayMin = m_pinnedMin;
            displayMax = m_pinnedMax;
        }
        else
        {
            // FrameAuto, or FirstFrame on the first frame.
            scanMinMax(*values, frame.validMask, totalPixels, displayMin, displayMax);

            if (mode == RangeImageScalarRangeMode::FirstFrame)
            {
                m_pinnedMin = displayMin;
                m_pinnedMax = displayMax;
                m_hasPinnedRange = true;
            }
        }

        // Guard against zero span.
        if (displayMin >= displayMax)
        {
            displayMax = displayMin + 1.0F;
        }
    }

    const float rangeSpan = displayMax - displayMin;

#pragma omp parallel for if(shouldParallelizeRows(frame.width, frame.height))
    for (int y = 0; y < frame.height; ++y)
    {
        auto* line = reinterpret_cast<quint16*>(m_buffer.scanLine(y));
        const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);

        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t index = rowOffset + static_cast<std::size_t>(x);
            const float value = (*values)[index];
            if ((hasValidMask && frame.validMask[index] == 0U) || !std::isfinite(value))
            {
                line[x] = 0;
                continue;
            }

            if (normalizeRange)
            {
                // Linear map [displayMin, displayMax] → [0, 65535]
                const float normalized = (value - displayMin) / rangeSpan;
                const float clamped = std::fmin(std::fmax(normalized, 0.0F), 1.0F);
                line[x] = static_cast<quint16>(clamped * 65535.0F + 0.5F);
            }
            else
            {
                // Intensity / Confidence: raw uint16 pass-through
                if (value <= 0.0F)
                    line[x] = 0U;
                else if (value >= 65535.0F)
                    line[x] = 65535U;
                else
                    line[x] = static_cast<quint16>(value + 0.5F);
            }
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
                                          float& outMin, float& outMax)
{
    const bool hasValidMask = !validMask.empty();
    float localMin = std::numeric_limits<float>::max();
    float localMax = std::numeric_limits<float>::lowest();

    for (std::size_t i = 0; i < count; ++i)
    {
        if (hasValidMask && validMask[i] == 0U)
            continue;
        const float v = values[i];
        if (!std::isfinite(v))
            continue;
        if (v < localMin) localMin = v;
        if (v > localMax) localMax = v;
    }

    outMin = localMin;
    outMax = localMax;

    // All invalid — provide a safe fallback.
    if (localMin > localMax)
    {
        outMin = 0.0F;
        outMax = 1.0F;
    }
}

void RangeFrameImageConverter::ensureBuffer(const int width, const int height)
{
    if (m_buffer.size() == QSize(width, height)
        && m_buffer.format() == QImage::Format_Grayscale16)
    {
        return;
    }

    m_buffer = QImage(width, height, QImage::Format_Grayscale16);
}

void RangeFrameImageConverter::clearBuffer()
{
    if (!m_buffer.isNull())
    {
        m_buffer.fill(0);
    }
}
