#include "ImageViewBackend.h"

#include "graphics/image/ImageViewWidget.h"

#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QVBoxLayout>

#include <cmath>
#include <vector>

ImageViewBackend::ImageViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(new ImageViewWidget(this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);

    connect(m_widget, &ImageViewWidget::hoverInfoChanged, this, &ImageViewBackend::hoverInfoChanged);
    connect(m_widget, &ImageViewWidget::zoomChanged, this, &ImageViewBackend::zoomChanged);
    connect(m_widget, &ImageViewWidget::analysisRequestCreated, this, &ImageViewBackend::analysisRequestCreated);
    connect(m_widget, &ImageViewWidget::analysisViewsClearRequested, this, &ImageViewBackend::analysisViewsClearRequested);
}

void ImageViewBackend::setImage(const QImage& image, const QString& sourcePixelText)
{
    m_sourcePixelText = sourcePixelText;
    m_rangeHoverFrame = nullptr;
    m_widget->setHoverTextProvider({});
    m_viewTransform.setSourceImage(image);
    m_widget->setPixelAspectRatio(1.0); // Normal images use 1:1 pixel aspect
    refreshImageView();
}

void ImageViewBackend::setRangeFrame(const RangeFrame& frame, const RangeFrameChannel channel)
{
    m_sourcePixelText.clear();
    m_viewTransform.clear();
    if (!frame.isValid())
    {
        m_rangeHoverFrame = nullptr;
        m_widget->setHoverTextProvider({});
        m_widget->setHoverSourceImage(QImage());
        m_widget->setImage(QImage());
        return;
    }

    m_rangeHoverFrame = &frame;
    m_rangeHoverChannel = channel;
    m_widget->setHoverTextProvider([this](const QPoint& pixel)
    {
        return rangeHoverText(pixel);
    });

    // Apply physical aspect ratio (yScale / xScale)
    const qreal aspect = (frame.xScaleMm > 0.0) ? (frame.yScaleMm / frame.xScaleMm) : 1.0;
    m_widget->setPixelAspectRatio(aspect);

    const QImage rangeImage = m_rangeImageConverter.convert(frame, channel, m_rangeDisplayOptions);
    m_widget->setHoverSourceImage(rangeImage);
    m_widget->setImage(rangeImage);
}

void ImageViewBackend::setColorView(const ImageColorView view)
{
    const ImageColorView previousView = m_viewTransform.view();
    m_viewTransform.setView(view);
    const ImageColorView nextView = m_viewTransform.view();
    if (previousView.model == nextView.model
        && previousView.mask == nextView.mask
        && previousView.monoShift == nextView.monoShift
        && previousView.monoWindowBits == nextView.monoWindowBits)
    {
        return;
    }

    refreshImageView();
}

void ImageViewBackend::setRangeDisplayOptions(const RangeImageDisplayOptions& options)
{
    m_rangeDisplayOptions = options;
}

void ImageViewBackend::resetRangeDisplayState()
{
    m_rangeImageConverter.resetPinnedRange();
}

void ImageViewBackend::setLineProfileLine(const QLine& line)
{
    m_widget->setLineProfileLineFromExternal(line);
}

void ImageViewBackend::clearData()
{
    m_sourcePixelText.clear();
    m_rangeHoverFrame = nullptr;
    m_viewTransform.clear();
    m_widget->setHoverTextProvider({});
    m_widget->setHoverSourceImage(QImage());
    m_widget->setImage(QImage());
    m_widget->setPixelAspectRatio(1.0);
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
    const QImage& image = !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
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
    const QImage& image = !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
    if (image.isNull())
    {
        return tr("No 2D frame");
    }

    return tr("%1x%2")
        .arg(image.width())
        .arg(image.height());
}

ImageColorView ImageViewBackend::colorView() const noexcept
{
    return m_viewTransform.view();
}

QString ImageViewBackend::colorViewText() const
{
    const QImage& image = !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
    if (image.isNull())
    {
        return m_viewTransform.viewText();
    }

    if (!m_viewTransform.hasViewControls())
    {
        return imageFormatSummary(image);
    }

    if (m_viewTransform.view().model == ColorLayerModel::Mono)
    {
        return tr("Mono %1-bit").arg(image.depth());
    }

    return tr("%1 %2-bit")
        .arg(m_viewTransform.viewText())
        .arg(image.depth());
}

ColorLayerModel ImageViewBackend::colorLayerModel() const
{
    return m_viewTransform.viewModel();
}

bool ImageViewBackend::hasColorLayerView() const
{
    return m_viewTransform.hasViewControls();
}

QString ImageViewBackend::imageFormatSummary(const QImage& image) const
{
    if (!m_sourcePixelText.isEmpty())
    {
        return m_sourcePixelText;
    }

    if (m_rangeHoverFrame != nullptr && m_rangeHoverFrame->isValid())
    {
        return tr("Range2D %1").arg(rangeChannelName());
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

    if (image.pixelFormat().colorModel() == QPixelFormat::Grayscale)
    {
        return tr("Mono %1-bit").arg(image.depth());
    }

    if (image.format() == QImage::Format_Indexed8)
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

QString ImageViewBackend::rangeHoverText(const QPoint& pixel) const
{
    const QString channelName = rangeChannelName();
    const auto value = rangeChannelValueAt(pixel);
    if (!value.has_value())
    {
        return tr("X %1  Y %2  %3 Invalid")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(channelName);
    }

    if (m_rangeHoverChannel == RangeFrameChannel::Range)
    {
        return tr("X %1  Y %2  %3 %4 mm")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(channelName)
            .arg(QString::number(*value, 'f', 3));
    }

    return tr("X %1  Y %2  %3 %4")
        .arg(pixel.x())
        .arg(pixel.y())
        .arg(channelName)
        .arg(QString::number(*value, 'g', 6));
}

std::optional<float> ImageViewBackend::rangeChannelValueAt(const QPoint& pixel) const
{
    if (m_rangeHoverFrame == nullptr
        || !m_rangeHoverFrame->isValid()
        || pixel.x() < 0
        || pixel.y() < 0
        || pixel.x() >= m_rangeHoverFrame->width
        || pixel.y() >= m_rangeHoverFrame->height)
    {
        return std::nullopt;
    }

    const std::size_t index = static_cast<std::size_t>(pixel.y()) * static_cast<std::size_t>(m_rangeHoverFrame->width)
                            + static_cast<std::size_t>(pixel.x());
    if (!m_rangeHoverFrame->validMask.empty() && m_rangeHoverFrame->validMask[index] == 0U)
    {
        return std::nullopt;
    }

    const std::vector<float>* values = nullptr;
    switch (m_rangeHoverChannel)
    {
    case RangeFrameChannel::Range:
        values = &m_rangeHoverFrame->zValues;
        break;
    case RangeFrameChannel::Intensity:
        values = &m_rangeHoverFrame->intensity;
        break;
    case RangeFrameChannel::Confidence:
        values = &m_rangeHoverFrame->confidence;
        break;
    }

    if (values == nullptr || values->empty() || index >= values->size() || !std::isfinite((*values)[index]))
    {
        return std::nullopt;
    }

    return (*values)[index];
}

QString ImageViewBackend::rangeChannelName() const
{
    switch (m_rangeHoverChannel)
    {
    case RangeFrameChannel::Range:
        return tr("Range");
    case RangeFrameChannel::Intensity:
        return tr("Intensity");
    case RangeFrameChannel::Confidence:
        return tr("Confidence");
    }

    return tr("Range");
}

bool ImageViewBackend::hasDisplayableImage() const
{
    return !m_widget->image().isNull();
}

QImage ImageViewBackend::analysisSourceImage() const
{
    return !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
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

void ImageViewBackend::refreshImageView()
{
    m_rangeHoverFrame = nullptr;
    m_widget->setHoverTextProvider({});
    m_widget->setHoverSourceImage(m_viewTransform.sourceImage());
    m_widget->setImage(m_viewTransform.displayImage());
}
