#include "ImageDisplayTransform.h"

#include "engine/color/ColorLayerCatalog.h"

#include <QColor>
#include <QSize>

#include <algorithm>

namespace
{
[[nodiscard]] int clampByte(const int value) noexcept
{
    return std::clamp(value, 0, 255);
}

[[nodiscard]] QImage copyRgbWithChannelMask(const QImage& source, const quint8 mask)
{
    const int bytesPerPixel = source.format() == QImage::Format_RGB888 ? 3 : 4;
    QImage masked(source.size(), source.format());
    for (int y = 0; y < source.height(); ++y)
    {
        const auto* input = source.constScanLine(y);
        auto* output = masked.scanLine(y);
        for (int x = 0; x < source.width(); ++x)
        {
            const auto* src = input + static_cast<qsizetype>(x) * bytesPerPixel;
            auto* dst = output + static_cast<qsizetype>(x) * bytesPerPixel;
            dst[0] = (mask & 0x01U) != 0U ? src[0] : static_cast<uchar>(0);
            dst[1] = (mask & 0x02U) != 0U ? src[1] : static_cast<uchar>(0);
            dst[2] = (mask & 0x04U) != 0U ? src[2] : static_cast<uchar>(0);
            if (bytesPerPixel == 4)
            {
                dst[3] = src[3];
            }
        }
    }
    return masked;
}
}

void ImageDisplayTransform::setSourceImage(const QImage& image, const quint8 monoSourceBits)
{
    m_sourceImage = image;
    m_declaredMonoSourceBits = monoSourceBits <= 16U ? monoSourceBits : 0U;
    normalizeView();
}

void ImageDisplayTransform::clear()
{
    m_sourceImage = QImage();
    m_argbBuffer = QImage();
    m_monoBuffer = QImage();
    m_view = {};
    m_declaredMonoSourceBits = 0;
}

void ImageDisplayTransform::setView(const ImageColorView view)
{
    m_view = view;
    normalizeView();
}

ImageColorView ImageDisplayTransform::view() const noexcept
{
    return m_view;
}

ColorLayerModel ImageDisplayTransform::viewModel() const
{
    if (m_sourceImage.isNull())
    {
        return ColorLayerModel::Source;
    }

    if (m_sourceImage.format() == QImage::Format_Grayscale16)
    {
        return ColorLayerModel::Mono;
    }

    switch (m_sourceImage.pixelFormat().colorModel())
    {
    case QPixelFormat::RGB:
    case QPixelFormat::BGR:
    case QPixelFormat::Indexed:
        return ColorLayerModel::RGB;
    case QPixelFormat::CMYK:
        return ColorLayerModel::CMYK;
    case QPixelFormat::HSL:
        return ColorLayerModel::HSL;
    case QPixelFormat::HSV:
        return ColorLayerModel::HSV;
    case QPixelFormat::YUV:
        return ColorLayerModel::YUV;
    case QPixelFormat::Grayscale:
        return ColorLayerModel::Mono;
    case QPixelFormat::Alpha:
        return ColorLayerModel::Alpha;
    default:
        break;
    }

    return ColorLayerModel::Source;
}

bool ImageDisplayTransform::hasViewControls() const
{
    const ColorLayerModel model = viewModel();
    if (model == ColorLayerModel::Mono)
    {
        return monoSourceBits() > 8;
    }

    return model != ColorLayerModel::Source;
}

QString ImageDisplayTransform::viewText() const
{
    if (m_view.model == ColorLayerModel::Mono)
    {
        return QStringLiteral("Mono %1")
            .arg(m_view.monoSourceBits);
    }

    const QStringList labels = ColorLayerCatalog::channelLabels(m_view.model);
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

        return text.isEmpty() || m_view.mask == ColorLayerCatalog::allMaskForModel(m_view.model)
             ? ColorLayerCatalog::modelName(m_view.model)
             : text;
    }

    return QStringLiteral("Source");
}

const QImage& ImageDisplayTransform::sourceImage() const noexcept
{
    return m_sourceImage;
}

QImage ImageDisplayTransform::displayImage()
{
    if (m_sourceImage.isNull())
    {
        return {};
    }

    normalizeView();
    if (m_view.model == ColorLayerModel::Source)
    {
        return m_sourceImage;
    }
    const quint8 allMask = ColorLayerCatalog::allMaskForModel(m_view.model);
    if (allMask != 0U && m_view.mask == allMask)
    {
        return m_sourceImage;
    }
    if (m_view.model == ColorLayerModel::RGB
        && (m_sourceImage.format() == QImage::Format_RGB888
            || m_sourceImage.format() == QImage::Format_RGBA8888))
    {
        return copyRgbWithChannelMask(m_sourceImage, m_view.mask);
    }
    if (m_view.model == ColorLayerModel::Mono)
    {
        if (monoSourceBits() <= 8)
        {
            return m_sourceImage;
        }

        return buildMonoWindowImage();
    }
    if (allMask != 0U)
    {
        return buildLayerImage();
    }

    return m_sourceImage;
}

void ImageDisplayTransform::normalizeView()
{
    const ColorLayerModel model = viewModel();
    if (model == ColorLayerModel::Source)
    {
        m_view = {};
        return;
    }
    const bool modelChanged = m_view.model != model;
    if (modelChanged)
    {
        m_view = ColorLayerCatalog::defaultViewForModel(model);
    }

    const quint8 allMask = ColorLayerCatalog::allMaskForModel(model);
    if (allMask != 0U)
    {
        m_view.mask = static_cast<quint8>(m_view.mask & allMask);
        if (m_view.mask == 0U)
        {
            m_view.mask = allMask;
        }
        return;
    }

    if (model == ColorLayerModel::Mono)
    {
        const auto sourceBits = static_cast<quint8>(monoSourceBits());
        m_view.monoSourceBits = sourceBits;
        m_view.monoWindowBits = std::clamp<quint8>(m_view.monoWindowBits, 1U, std::min<quint8>(8U, sourceBits));
        const quint8 maxShift = static_cast<quint8>(sourceBits - m_view.monoWindowBits);
        // Mono10/12/16 is retained as Grayscale16 source data.  The first
        // presentation must still be an 8-bit image, using the significant
        // (MSB) window.  Subsequent frames preserve a user-selected shift.
        m_view.monoShift = modelChanged ? maxShift : std::min(m_view.monoShift, maxShift);
    }
}

void ImageDisplayTransform::ensureArgbBuffer(const QSize& size)
{
    if (m_argbBuffer.size() == size && m_argbBuffer.format() == QImage::Format_ARGB32)
    {
        return;
    }

    m_argbBuffer = QImage(size, QImage::Format_ARGB32);
}

void ImageDisplayTransform::ensureMonoBuffer(const QSize& size)
{
    if (m_monoBuffer.size() == size && m_monoBuffer.format() == QImage::Format_Grayscale8)
    {
        return;
    }

    m_monoBuffer = QImage(size, QImage::Format_Grayscale8);
}

QImage ImageDisplayTransform::buildLayerImage()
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
            case ColorLayerModel::RGB:
                filtered = QColor::fromRgb((m_view.mask & 0x01U) != 0U ? qRed(pixel) : 0,
                                           (m_view.mask & 0x02U) != 0U ? qGreen(pixel) : 0,
                                           (m_view.mask & 0x04U) != 0U ? qBlue(pixel) : 0,
                                           qAlpha(pixel));
                break;
            case ColorLayerModel::CMYK:
            {
                const QColor cmyk = sourceColor.toCmyk();
                filtered = QColor::fromCmyk((m_view.mask & 0x01U) != 0U ? cmyk.cyan() : 0,
                                            (m_view.mask & 0x02U) != 0U ? cmyk.magenta() : 0,
                                            (m_view.mask & 0x04U) != 0U ? cmyk.yellow() : 0,
                                            (m_view.mask & 0x08U) != 0U ? cmyk.black() : 0,
                                            cmyk.alpha());
                break;
            }
            case ColorLayerModel::HSL:
            {
                const QColor hsl = sourceColor.toHsl();
                filtered = QColor::fromHsl((m_view.mask & 0x01U) != 0U ? hsl.hslHue() : 0,
                                           (m_view.mask & 0x02U) != 0U ? hsl.hslSaturation() : 0,
                                           (m_view.mask & 0x04U) != 0U ? hsl.lightness() : 0,
                                           hsl.alpha());
                break;
            }
            case ColorLayerModel::HSV:
            {
                const QColor hsv = sourceColor.toHsv();
                filtered = QColor::fromHsv((m_view.mask & 0x01U) != 0U ? hsv.hsvHue() : 0,
                                           (m_view.mask & 0x02U) != 0U ? hsv.hsvSaturation() : 0,
                                           (m_view.mask & 0x04U) != 0U ? hsv.value() : 0,
                                           hsv.alpha());
                break;
            }
            case ColorLayerModel::YUV:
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
            case ColorLayerModel::Grayscale:
            {
                const int gray = qGray(pixel);
                filtered = QColor::fromRgb(gray, gray, gray, qAlpha(pixel));
                break;
            }
            case ColorLayerModel::Alpha:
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

QImage ImageDisplayTransform::buildMonoWindowImage()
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

int ImageDisplayTransform::monoSourceBits() const noexcept
{
    // A declared width above 8 bits is valid only for a 16-bit container;
    // buildMonoWindowImage() reads each row as quint16 samples.
    if (m_declaredMonoSourceBits != 0U
        && (m_sourceImage.format() == QImage::Format_Grayscale16
            || m_declaredMonoSourceBits <= 8U))
    {
        // The Mono window consumes QImage::Format_Grayscale16 samples.  A
        // producer's external container width must never authorize a shift
        // beyond the 16-bit storage width.
        return std::clamp<int>(m_declaredMonoSourceBits, 1, 16);
    }
    if (m_sourceImage.format() == QImage::Format_Grayscale16)
    {
        return 16;
    }

    return std::min(16, std::max(1, m_sourceImage.depth()));
}
