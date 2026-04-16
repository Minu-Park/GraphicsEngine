#include "ImageViewBackend.h"

#include "mqit/Modules/GraphicsWidget.h"

#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

ImageViewBackend::ImageViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(new MQIT::GraphicsWidget(this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);
}

void ImageViewBackend::setImage(const QImage& image)
{
    m_widget->setImage(image);
}

void ImageViewBackend::setRangeFrame(const RangeFrame& frame, const GraphicsChannel channel)
{
    if (!frame.isValid())
    {
        m_widget->setImage(QImage());
        return;
    }

    ensureRangeImageBuffer(frame.width, frame.height);
    m_rangeImageBuffer.fill(0);

    float minValue = 0.0F;
    float maxValue = 0.0F;
    if (!computeChannelRange(frame, channel, minValue, maxValue))
    {
        m_widget->setImage(m_rangeImageBuffer);
        return;
    }

    const float invRange = (maxValue > minValue)
                         ? (1.0F / (maxValue - minValue))
                         : 0.0F;

    for (int y = 0; y < frame.height; ++y)
    {
        auto* line = reinterpret_cast<quint16*>(m_rangeImageBuffer.scanLine(y));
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

    m_widget->setImage(m_rangeImageBuffer);
}

void ImageViewBackend::clearData()
{
    m_widget->setImage(QImage());
}

void ImageViewBackend::resetView(const GraphicsDisplayOptions& options)
{
    if (options.fitOnUpdate)
    {
        m_widget->setFit(true);
    }
    else
    {
        m_widget->getView()->resetScale();
    }
}

void ImageViewBackend::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    m_widget->setCrosshair(options.showCrosshair);
    m_widget->setFPSEnable(options.preferPerformanceOverQuality);
}

MQIT::GraphicsWidget* ImageViewBackend::widget() const noexcept
{
    return m_widget;
}

void ImageViewBackend::ensureRangeImageBuffer(const int width, const int height)
{
    if (m_rangeImageBuffer.size() == QSize(width, height)
        && m_rangeImageBuffer.format() == QImage::Format_Grayscale16)
    {
        return;
    }

    m_rangeImageBuffer = QImage(width, height, QImage::Format_Grayscale16);
}

bool ImageViewBackend::computeChannelRange(const RangeFrame& frame,
                                           const GraphicsChannel channel,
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

std::optional<float> ImageViewBackend::channelValueAt(const RangeFrame& frame,
                                                      const GraphicsChannel channel,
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
    case GraphicsChannel::Range:
        return frame.zValues[index];
    case GraphicsChannel::Intensity:
        if (!frame.intensity.empty())
        {
            return frame.intensity[index];
        }
        break;
    case GraphicsChannel::Confidence:
        if (!frame.confidence.empty())
        {
            return frame.confidence[index];
        }
        break;
    }

    return std::nullopt;
}
