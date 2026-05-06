#include "RangeFrameImageConverter.h"

#include <QSize>

#include <cmath>
#include <vector>

namespace
{
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#define GRAPHICSENGINE_OMP_PARALLEL_FOR _Pragma("omp parallel for")
#else
#define GRAPHICSENGINE_OMP_PARALLEL_FOR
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

    const bool hasValidMask = !frame.validMask.empty();
    const bool useLowByteRangeDisplay = channel == RangeFrameChannel::Range;

    GRAPHICSENGINE_OMP_PARALLEL_FOR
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

            if (value <= 0.0F)
            {
                line[x] = 0U;
            }
            else if (value >= 65535.0F)
            {
                line[x] = 65535U;
            }
            else if (useLowByteRangeDisplay)
            {
                const auto raw = static_cast<quint16>(value + 0.5F);
                const auto lowByte = static_cast<quint16>(raw & 0x00FFU);
                line[x] = static_cast<quint16>(lowByte * 257U);
            }
            else
            {
                line[x] = static_cast<quint16>(value + 0.5F);
            }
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

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR
