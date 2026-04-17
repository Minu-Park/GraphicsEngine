#include "RangeFrameImageConverter.h"

#include <QSize>

#include <algorithm>
#include <cmath>
#include <limits>

QImage RangeFrameImageConverter::convert(const RangeFrame& frame, const RangeFrameChannel channel)
{
    if (!frame.isValid())
    {
        return {};
    }

    ensureBuffer(frame.width, frame.height);
    m_buffer.fill(0);

    float minValue = 0.0F;
    float maxValue = 0.0F;
    if (!computeChannelRange(frame, channel, minValue, maxValue))
    {
        return m_buffer;
    }

    const float invRange = (maxValue > minValue)
                         ? (1.0F / (maxValue - minValue))
                         : 0.0F;

    for (int y = 0; y < frame.height; ++y)
    {
        auto* line = reinterpret_cast<quint16*>(m_buffer.scanLine(y));
        const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);

        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t index = rowOffset + static_cast<std::size_t>(x);
            const auto value = channelValueAt(frame, channel, index);
            if (!value.has_value())
            {
                line[x] = 0;
                continue;
            }

            const float normalized = (invRange > 0.0F)
                                   ? ((*value - minValue) * invRange)
                                   : 0.0F;
            const float clamped = std::clamp(normalized, 0.0F, 1.0F);
            line[x] = static_cast<quint16>(std::lround(clamped * 65535.0F));
        }
    }

    return m_buffer;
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

bool RangeFrameImageConverter::computeChannelRange(const RangeFrame& frame,
                                                   const RangeFrameChannel channel,
                                                   float& minValue,
                                                   float& maxValue) const
{
    bool found = false;
    float localMin = std::numeric_limits<float>::max();
    float localMax = std::numeric_limits<float>::lowest();

    const std::size_t sampleCount = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
    for (std::size_t index = 0; index < sampleCount; ++index)
    {
        const auto value = channelValueAt(frame, channel, index);
        if (!value.has_value())
        {
            continue;
        }

        localMin = std::min(localMin, *value);
        localMax = std::max(localMax, *value);
        found = true;
    }

    if (!found)
    {
        return false;
    }

    minValue = localMin;
    maxValue = (localMax > localMin) ? localMax : (localMin + 1.0F);
    return true;
}

std::optional<float> RangeFrameImageConverter::channelValueAt(const RangeFrame& frame,
                                                              const RangeFrameChannel channel,
                                                              const std::size_t index) const
{
    const std::size_t sampleCount = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
    if (index >= sampleCount)
    {
        return std::nullopt;
    }

    const bool valid = frame.validMask.empty() || frame.validMask[index] != 0U;
    if (!valid)
    {
        return std::nullopt;
    }

    switch (channel)
    {
    case RangeFrameChannel::Range:
        return frame.zValues[index];
    case RangeFrameChannel::Intensity:
        if (!frame.intensity.empty())
        {
            return frame.intensity[index];
        }
        break;
    case RangeFrameChannel::Confidence:
        if (!frame.confidence.empty())
        {
            return frame.confidence[index];
        }
        break;
    }

    return std::nullopt;
}
