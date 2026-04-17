#include "ImageViewBackend.h"

#include "graphics/ImageViewWidget.h"

#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

ImageViewBackend::ImageViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(new ImageViewWidget(this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);

    connect(m_widget, &ImageViewWidget::hoverInfoChanged, this, &ImageViewBackend::hoverInfoChanged);
    connect(m_widget, &ImageViewWidget::zoomChanged, this, &ImageViewBackend::zoomChanged);
}

void ImageViewBackend::setImage(const QImage& image, const QString& sourcePixelText)
{
    m_sourcePixelText = sourcePixelText;
    m_widget->setImage(image);
}

void ImageViewBackend::setRangeFrame(const RangeFrame& frame, const GraphicsChannel channel)
{
    // RangeFrame is normalized into a displayable grayscale image here so the
    // lightweight 2D widget can stay QImage-based and sensor-agnostic.
    m_sourcePixelText.clear();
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
    m_sourcePixelText.clear();
    m_widget->setImage(QImage());
}

void ImageViewBackend::resetView(const GraphicsDisplayOptions& options)
{
    if (options.fitOnUpdate)
    {
        m_widget->setFitMode(true);
    }
    else
    {
        m_widget->resetZoom();
    }
}

void ImageViewBackend::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    if (options.fitOnUpdate && !m_widget->image().isNull())
    {
        m_widget->setFitMode(true);
    }
}

void ImageViewBackend::saveCurrentImage(QWidget* dialogParent) const
{
    const QImage& image = m_widget->image();
    if (image.isNull())
    {
        return;
    }

    QWidget* parentWidget = dialogParent != nullptr ? dialogParent : m_widget;
    const QString filePath = QFileDialog::getSaveFileName(parentWidget,
                                                          tr("Save current image"),
                                                          QDir::currentPath() + "/untitled.png",
                                                          tr("Image (*.png *.jpg *.bmp *.tif *.tiff)"));
    if (filePath.isEmpty())
    {
        return;
    }

    if (image.save(filePath))
    {
        QMessageBox::information(parentWidget, parentWidget->windowTitle(), tr("The current image was saved."));
    }
    else
    {
        QMessageBox::critical(parentWidget, parentWidget->windowTitle(), tr("Failed to save the current image."));
    }
}

QString ImageViewBackend::statusSummary() const
{
    const QImage& image = m_widget->image();
    if (image.isNull())
    {
        return tr("No 2D frame");
    }

    return tr("%1x%2 | %3")
        .arg(image.width())
        .arg(image.height())
        .arg(imageFormatSummary(image));
}

QString ImageViewBackend::imageFormatSummary(const QImage& image) const
{
    if (!m_sourcePixelText.isEmpty())
    {
        return m_sourcePixelText;
    }

    QString colorFormat;
    switch (image.pixelFormat().colorModel())
    {
    case QPixelFormat::RGB:
        colorFormat = QStringLiteral("RGB");
        break;
    case QPixelFormat::BGR:
        colorFormat = QStringLiteral("BGR");
        break;
    case QPixelFormat::Indexed:
        colorFormat = QStringLiteral("Indexed");
        break;
    case QPixelFormat::Grayscale:
        colorFormat = QStringLiteral("Grayscale");
        break;
    case QPixelFormat::CMYK:
        colorFormat = QStringLiteral("CMYK");
        break;
    case QPixelFormat::HSL:
        colorFormat = QStringLiteral("HSL");
        break;
    case QPixelFormat::HSV:
        colorFormat = QStringLiteral("HSV");
        break;
    case QPixelFormat::YUV:
        colorFormat = QStringLiteral("YUV");
        break;
    case QPixelFormat::Alpha:
        colorFormat = QStringLiteral("Alpha");
        break;
    default:
        colorFormat = QStringLiteral("Unknown");
        break;
    }

    if (image.pixelFormat().colorModel() == QPixelFormat::Grayscale
        || image.format() == QImage::Format_Indexed8)
    {
        return tr("Mono %1-bit").arg(image.depth());
    }

    const int channelCount = image.pixelFormat().channelCount();
    if (channelCount > 0)
    {
        return tr("%1 %2-bit").arg(colorFormat).arg(image.depth());
    }

    return tr("%1").arg(colorFormat);
}

bool ImageViewBackend::hasDisplayableImage() const
{
    return !m_widget->image().isNull();
}

qreal ImageViewBackend::zoomPercent() const noexcept
{
    return m_widget->zoomPercent();
}

ImageViewWidget* ImageViewBackend::widget() const noexcept
{
    return m_widget;
}

QAction* ImageViewBackend::actionZoomIn() const noexcept
{
    return m_widget->actionZoomIn();
}

QAction* ImageViewBackend::actionZoomOut() const noexcept
{
    return m_widget->actionZoomOut();
}

QAction* ImageViewBackend::actionOriginal() const noexcept
{
    return m_widget->actionOriginal();
}

QAction* ImageViewBackend::actionFit() const noexcept
{
    return m_widget->actionFit();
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
