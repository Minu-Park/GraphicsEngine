#include "ImageViewTransform.h"

#include "engine/color/GraphicsColorViewModel.h"

#include <QColor>
#include <QSize>

#include <algorithm>

namespace
{
[[nodiscard]] int clampByte(const int value) noexcept
{
    return std::clamp(value, 0, 255);
}
}

void ImageViewTransform::setSourceImage(const QImage& image)
{
    m_sourceImage = image;
    normalizeView();
}

void ImageViewTransform::clear()
{
    m_sourceImage = QImage();
    m_argbBuffer = QImage();
    m_monoBuffer = QImage();
    m_view = {};
}

void ImageViewTransform::setView(const GraphicsColorView view)
{
    m_view = view;
    normalizeView();
}

GraphicsColorView ImageViewTransform::view() const noexcept
{
    return m_view;
}

GraphicsColorLayerModel ImageViewTransform::viewModel() const
{
    if (m_sourceImage.isNull())
    {
        return GraphicsColorLayerModel::Source;
    }

    if (m_sourceImage.format() == QImage::Format_Grayscale16)
    {
        return GraphicsColorLayerModel::Mono;
    }

    switch (m_sourceImage.pixelFormat().colorModel())
    {
    case QPixelFormat::RGB:
    case QPixelFormat::BGR:
    case QPixelFormat::Indexed:
        return GraphicsColorLayerModel::RGB;
    case QPixelFormat::CMYK:
        return GraphicsColorLayerModel::CMYK;
    case QPixelFormat::HSL:
        return GraphicsColorLayerModel::HSL;
    case QPixelFormat::HSV:
        return GraphicsColorLayerModel::HSV;
    case QPixelFormat::YUV:
        return GraphicsColorLayerModel::YUV;
    case QPixelFormat::Grayscale:
        if (m_sourceImage.depth() > 8)
        {
            return GraphicsColorLayerModel::Mono;
        }
        return GraphicsColorLayerModel::Grayscale;
    case QPixelFormat::Alpha:
        return GraphicsColorLayerModel::Alpha;
    default:
        break;
    }

    return GraphicsColorLayerModel::Source;
}

bool ImageViewTransform::hasViewControls() const
{
    return viewModel() != GraphicsColorLayerModel::Source;
}

QString ImageViewTransform::viewText() const
{
    if (m_view.model == GraphicsColorLayerModel::Mono)
    {
        return QStringLiteral("Mono%1 8-bit LSB+%2")
            .arg(m_view.monoSourceBits)
            .arg(m_view.monoShift);
    }

    const QStringList labels = GraphicsColorViewModel::channelLabels(m_view.model);
    if (!labels.isEmpty())
    {
        QString text;
        for (int index = 0; index < labels.size(); ++index)
        {
            if ((m_view.mask & (1U << index)) != 0U)
            {
                text += labels[index];
            }
        }

        return text.isEmpty() || m_view.mask == GraphicsColorViewModel::allMaskForModel(m_view.model)
             ? GraphicsColorViewModel::modelName(m_view.model)
             : text;
    }

    return QStringLiteral("Source");
}

const QImage& ImageViewTransform::sourceImage() const noexcept
{
    return m_sourceImage;
}

QImage ImageViewTransform::displayImage()
{
    if (m_sourceImage.isNull())
    {
        return {};
    }

    normalizeView();
    if (m_view.model == GraphicsColorLayerModel::Source)
    {
        return m_sourceImage;
    }
    const quint8 allMask = GraphicsColorViewModel::allMaskForModel(m_view.model);
    if (allMask != 0U && m_view.mask == allMask)
    {
        return m_sourceImage;
    }
    if (m_view.model == GraphicsColorLayerModel::Mono)
    {
        return buildMonoWindowImage();
    }
    if (allMask != 0U)
    {
        return buildLayerImage();
    }

    return m_sourceImage;
}

void ImageViewTransform::normalizeView()
{
    const GraphicsColorLayerModel model = viewModel();
    if (model == GraphicsColorLayerModel::Source)
    {
        m_view = {};
        return;
    }
    if (m_view.model != model)
    {
        m_view = GraphicsColorViewModel::defaultViewForModel(model);
    }

    const quint8 allMask = GraphicsColorViewModel::allMaskForModel(model);
    if (allMask != 0U)
    {
        m_view.mask = static_cast<quint8>(m_view.mask & allMask);
        if (m_view.mask == 0U)
        {
            m_view.mask = allMask;
        }
        return;
    }

    if (model == GraphicsColorLayerModel::Mono)
    {
        const auto sourceBits = static_cast<quint8>(monoSourceBits());
        m_view.monoSourceBits = sourceBits;
        m_view.monoWindowBits = std::clamp<quint8>(m_view.monoWindowBits, 1U, std::min<quint8>(8U, sourceBits));
        const quint8 maxShift = static_cast<quint8>(sourceBits - m_view.monoWindowBits);
        m_view.monoShift = std::min(m_view.monoShift, maxShift);
    }
}

void ImageViewTransform::ensureArgbBuffer(const QSize& size)
{
    if (m_argbBuffer.size() == size && m_argbBuffer.format() == QImage::Format_ARGB32)
    {
        return;
    }

    m_argbBuffer = QImage(size, QImage::Format_ARGB32);
}

void ImageViewTransform::ensureMonoBuffer(const QSize& size)
{
    if (m_monoBuffer.size() == size && m_monoBuffer.format() == QImage::Format_Grayscale8)
    {
        return;
    }

    m_monoBuffer = QImage(size, QImage::Format_Grayscale8);
}

QImage ImageViewTransform::buildLayerImage()
{
    ensureArgbBuffer(m_sourceImage.size());
    const QImage source = m_sourceImage.convertToFormat(QImage::Format_ARGB32);

    for (int y = 0; y < m_sourceImage.height(); ++y)
    {
        const auto* sourceLine = reinterpret_cast<const QRgb*>(source.constScanLine(y));
        auto* targetLine = reinterpret_cast<QRgb*>(m_argbBuffer.scanLine(y));
        for (int x = 0; x < m_sourceImage.width(); ++x)
        {
            const QRgb pixel = sourceLine[x];
            const QColor sourceColor(pixel);
            QColor filtered;
            switch (m_view.model)
            {
            case GraphicsColorLayerModel::RGB:
                filtered = QColor::fromRgb((m_view.mask & 0x01U) != 0U ? qRed(pixel) : 0,
                                           (m_view.mask & 0x02U) != 0U ? qGreen(pixel) : 0,
                                           (m_view.mask & 0x04U) != 0U ? qBlue(pixel) : 0,
                                           qAlpha(pixel));
                break;
            case GraphicsColorLayerModel::CMYK:
            {
                const QColor cmyk = sourceColor.toCmyk();
                filtered = QColor::fromCmyk((m_view.mask & 0x01U) != 0U ? cmyk.cyan() : 0,
                                            (m_view.mask & 0x02U) != 0U ? cmyk.magenta() : 0,
                                            (m_view.mask & 0x04U) != 0U ? cmyk.yellow() : 0,
                                            (m_view.mask & 0x08U) != 0U ? cmyk.black() : 0,
                                            cmyk.alpha());
                break;
            }
            case GraphicsColorLayerModel::HSL:
            {
                const QColor hsl = sourceColor.toHsl();
                filtered = QColor::fromHsl((m_view.mask & 0x01U) != 0U ? hsl.hslHue() : 0,
                                           (m_view.mask & 0x02U) != 0U ? hsl.hslSaturation() : 0,
                                           (m_view.mask & 0x04U) != 0U ? hsl.lightness() : 0,
                                           hsl.alpha());
                break;
            }
            case GraphicsColorLayerModel::HSV:
            {
                const QColor hsv = sourceColor.toHsv();
                filtered = QColor::fromHsv((m_view.mask & 0x01U) != 0U ? hsv.hsvHue() : 0,
                                           (m_view.mask & 0x02U) != 0U ? hsv.hsvSaturation() : 0,
                                           (m_view.mask & 0x04U) != 0U ? hsv.value() : 0,
                                           hsv.alpha());
                break;
            }
            case GraphicsColorLayerModel::YUV:
            {
                const int r = qRed(pixel);
                const int g = qGreen(pixel);
                const int b = qBlue(pixel);
                const int yValue = clampByte((77 * r + 150 * g + 29 * b) >> 8);
                const int uValue = clampByte(128 + ((-43 * r - 85 * g + 128 * b) >> 8));
                const int vValue = clampByte(128 + ((128 * r - 107 * g - 21 * b) >> 8));
                const int yy = (m_view.mask & 0x01U) != 0U ? yValue : 0;
                const int uu = (m_view.mask & 0x02U) != 0U ? uValue : 128;
                const int vv = (m_view.mask & 0x04U) != 0U ? vValue : 128;
                filtered = QColor::fromRgb(clampByte(yy + ((359 * (vv - 128)) >> 8)),
                                           clampByte(yy - ((88 * (uu - 128) + 183 * (vv - 128)) >> 8)),
                                           clampByte(yy + ((454 * (uu - 128)) >> 8)),
                                           qAlpha(pixel));
                break;
            }
            case GraphicsColorLayerModel::Grayscale:
            {
                const int gray = qGray(pixel);
                filtered = QColor::fromRgb(gray, gray, gray, qAlpha(pixel));
                break;
            }
            case GraphicsColorLayerModel::Alpha:
            {
                const int alpha = qAlpha(pixel);
                filtered = QColor::fromRgb(alpha, alpha, alpha, 255);
                break;
            }
            default:
                filtered = sourceColor;
                break;
            }
            targetLine[x] = filtered.rgba();
        }
    }

    return m_argbBuffer;
}

QImage ImageViewTransform::buildMonoWindowImage()
{
    ensureMonoBuffer(m_sourceImage.size());
    const quint16 mask = static_cast<quint16>((1U << m_view.monoWindowBits) - 1U);
    const int scaleShift = 8 - static_cast<int>(m_view.monoWindowBits);

    for (int y = 0; y < m_sourceImage.height(); ++y)
    {
        const auto* sourceLine = reinterpret_cast<const quint16*>(m_sourceImage.constScanLine(y));
        auto* targetLine = m_monoBuffer.scanLine(y);
        for (int x = 0; x < m_sourceImage.width(); ++x)
        {
            const quint16 windowValue = static_cast<quint16>((sourceLine[x] >> m_view.monoShift) & mask);
            targetLine[x] = static_cast<uchar>(scaleShift >= 0 ? (windowValue << scaleShift) : windowValue);
        }
    }

    return m_monoBuffer;
}

int ImageViewTransform::monoSourceBits() const noexcept
{
    if (m_sourceImage.format() == QImage::Format_Grayscale16)
    {
        return 16;
    }

    return std::min(16, std::max(1, m_sourceImage.depth()));
}
