#include "RangeFrameImageConverter.h"

#include <QSize>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace
{
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#define GRAPHICSENGINE_OMP_PARALLEL_FOR _Pragma("omp parallel for")
#define GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX _Pragma("omp parallel for reduction(min:localMin) reduction(max:localMax)")
#else
#define GRAPHICSENGINE_OMP_PARALLEL_FOR
#define GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX
#endif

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
}

QImage RangeFrameImageConverter::convert(const RangeFrame& frame, const RangeFrameChannel channel)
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

    float minValue = 0.0F;
    float maxValue = 0.0F;
    if (!computeChannelRange(frame, *values, minValue, maxValue))
    {
        clearBuffer();
        return m_buffer;
    }

    const float invRange = (maxValue > minValue)
                         ? (1.0F / (maxValue - minValue))
                         : 0.0F;

    GRAPHICSENGINE_OMP_PARALLEL_FOR
    for (int y = 0; y < frame.height; ++y)
    {
        auto* line = reinterpret_cast<quint16*>(m_buffer.scanLine(y));
        const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);

        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t index = rowOffset + static_cast<std::size_t>(x);
            if ((!frame.validMask.empty() && frame.validMask[index] == 0U) || !std::isfinite((*values)[index]))
            {
                line[x] = 0;
                continue;
            }

            const float value = (*values)[index];
            const float normalized = (invRange > 0.0F)
                                   ? ((value - minValue) * invRange)
                                   : 0.0F;
            const float clamped = std::clamp(normalized, 0.0F, 1.0F);
            line[x] = static_cast<quint16>(clamped * 65535.0F + 0.5F);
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

void RangeFrameImageConverter::clearBuffer()
{
    if (!m_buffer.isNull())
    {
        m_buffer.fill(0);
    }
}

bool RangeFrameImageConverter::computeChannelRange(const RangeFrame& frame,
                                                   const std::vector<float>& values,
                                                   float& minValue,
                                                   float& maxValue) const
{
    bool found = false;
    float localMin = std::numeric_limits<float>::max();
    float localMax = std::numeric_limits<float>::lowest();

    const std::size_t sampleCount = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
    GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX
    for (std::ptrdiff_t indexSigned = 0; indexSigned < static_cast<std::ptrdiff_t>(sampleCount); ++indexSigned)
    {
        const std::size_t index = static_cast<std::size_t>(indexSigned);
        if ((!frame.validMask.empty() && frame.validMask[index] == 0U) || !std::isfinite(values[index]))
        {
            continue;
        }

        const float value = values[index];
        localMin = std::min(localMin, value);
        localMax = std::max(localMax, value);
    }

    found = localMax >= localMin;

    if (!found)
    {
        return false;
    }

    minValue = localMin;
    maxValue = (localMax > localMin) ? localMax : (localMin + 1.0F);
    return true;
}

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR
#undef GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX
