#include "ImageDisplayTransform.h"

#include "engine/backends/ImageConversionPolicy.h"
#include "engine/backends/NativePixelDecoding.h"
#include "engine/color/ColorLayerCatalog.h"

#include <QColor>
#include <QSize>

#include <algorithm>
#include <cstddef>

using namespace NativePixelDecoding;
using namespace ImageDisplayPlan;

namespace
{
[[nodiscard]] bool shouldParallelizeRows(const QSize& size) noexcept
{
    return size.width() > 0 && size.height() > 0
        && static_cast<std::size_t>(size.width()) * static_cast<std::size_t>(size.height())
            >= kStandardOpenMpPixelThreshold;
}

}

void ImageDisplayTransform::setSourceImage(const QImage& image, const quint8 monoSourceBits,
                                           const Decoder sourceKind)
{
    m_sourceImage = image;
    m_declaredMonoSourceBits = monoSourceBits;
    m_plan = resolve(image, monoSourceBits, m_plan.view, sourceKind);
}

void ImageDisplayTransform::setSourceImage(const QImage& image, const Plan& plan)
{
    m_sourceImage = image;
    m_declaredMonoSourceBits = plan.monoSourceBits;
    m_plan = plan.decoder == Decoder::Jpeg || image.isNull()
        ? resolve(image, m_declaredMonoSourceBits, plan.view, plan.decoder)
        : plan;
}

void ImageDisplayTransform::clear()
{
    m_sourceImage = QImage();
    m_outputBuffers.clear();
    m_plan = {};
    m_declaredMonoSourceBits = 0;
}

void ImageDisplayTransform::setView(const ImageColorView view)
{
    const Decoder sourceKind = m_plan.decoder == Decoder::Range ? Decoder::Range : Decoder::QImageSource;
    m_plan = resolve(m_sourceImage, m_declaredMonoSourceBits, view, sourceKind);
}

ImageColorView ImageDisplayTransform::view() const noexcept
{
    return m_plan.view;
}

ColorLayerModel ImageDisplayTransform::viewModel() const
{
    return m_plan.model;
}

bool ImageDisplayTransform::hasViewControls() const
{
    return m_plan.model == ColorLayerModel::Mono
        ? m_plan.monoSourceBits > 8
        : m_plan.model != ColorLayerModel::Source;
}

QString ImageDisplayTransform::viewText() const
{
    if (m_plan.view.model == ColorLayerModel::Mono)
    {
        return QStringLiteral("Mono %1")
            .arg(m_plan.view.monoSourceBits);
    }

    const QStringList labels = ColorLayerCatalog::channelLabels(m_plan.view.model);
    if (!labels.isEmpty())
    {
        QString text;
        for (int index = 0; index < labels.size(); ++index)
        {
            if ((m_plan.view.mask & (1U << index)) != 0U)
            {
                text += labels[index];
            }
        }

        return text.isEmpty() || m_plan.view.mask == ColorLayerCatalog::allMaskForModel(m_plan.view.model)
             ? ColorLayerCatalog::modelName(m_plan.view.model)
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
        return {};

    switch (m_plan.stage)
    {
    case Stage::MonoWindow: return buildMonoWindowImage();
    case Stage::RgbMask: return buildMaskedRgbImage();
    case Stage::ColorLayer: return buildLayerImage();
    case Stage::None: return m_sourceImage;
    }
    return m_sourceImage;
}

QImage ImageDisplayTransform::buildMaskedRgbImage()
{
    const QSize size = m_sourceImage.size();
    QImage& output = m_outputBuffers.acquire(size, m_plan.displayFormat);
    const int bytesPerPixel = m_plan.sampleChannels;
    // Byte offsets of R, G, B; BGR888 stores them in reverse.
    const int redByte = m_plan.sampleBgr ? 2 : 0;
    const int blueByte = 2 - redByte;
    const bool keepRed = (m_plan.view.mask & 0x01U) != 0U;
    const bool keepGreen = (m_plan.view.mask & 0x02U) != 0U;
    const bool keepBlue = (m_plan.view.mask & 0x04U) != 0U;
    const uchar* const sourceBits = m_sourceImage.constBits();
    const qsizetype sourceStride = m_sourceImage.bytesPerLine();
    uchar* const outputBits = output.bits();
    const qsizetype outputStride = output.bytesPerLine();
    const int width = size.width();

#pragma omp parallel for schedule(static) if(shouldParallelizeRows(size))
    for (int y = 0; y < size.height(); ++y)
    {
        const uchar* const input = sourceBits + static_cast<qsizetype>(y) * sourceStride;
        uchar* const line = outputBits + static_cast<qsizetype>(y) * outputStride;
        for (int x = 0; x < width; ++x)
        {
            const uchar* const src = input + static_cast<qsizetype>(x) * bytesPerPixel;
            uchar* const dst = line + static_cast<qsizetype>(x) * bytesPerPixel;
            dst[redByte] = keepRed ? src[redByte] : static_cast<uchar>(0);
            dst[1] = keepGreen ? src[1] : static_cast<uchar>(0);
            dst[blueByte] = keepBlue ? src[blueByte] : static_cast<uchar>(0);
            if (bytesPerPixel == 4)
            {
                dst[3] = src[3];
            }
        }
    }
    return output;
}

QImage ImageDisplayTransform::buildLayerImage()
{
    const QSize size = m_sourceImage.size();
    QImage& output = m_outputBuffers.acquire(size, m_plan.displayFormat);
    // Shallow when the source is already ARGB32.
    const QImage source = m_sourceImage.convertToFormat(QImage::Format_ARGB32);
    const uchar* const sourceBits = source.constBits();
    const qsizetype sourceStride = source.bytesPerLine();
    uchar* const outputBits = output.bits();
    const qsizetype outputStride = output.bytesPerLine();
    const ImageColorView view = m_plan.view;
    const int width = size.width();

    // QColor conversions are pure value operations, so rows are independent.
#pragma omp parallel for schedule(static) if(shouldParallelizeRows(size))
    for (int y = 0; y < size.height(); ++y)
    {
        const auto* sourceLine = reinterpret_cast<const QRgb*>(sourceBits + static_cast<qsizetype>(y) * sourceStride);
        auto* targetLine = reinterpret_cast<QRgb*>(outputBits + static_cast<qsizetype>(y) * outputStride);
        for (int x = 0; x < width; ++x)
        {
            const QRgb pixel = sourceLine[x];
            // Integer models write qRgba() directly; it equals QColor::fromRgb(...).rgba().
            switch (view.model)
            {
            case ColorLayerModel::RGB:
                targetLine[x] = qRgba((view.mask & 0x01U) != 0U ? qRed(pixel) : 0,
                                      (view.mask & 0x02U) != 0U ? qGreen(pixel) : 0,
                                      (view.mask & 0x04U) != 0U ? qBlue(pixel) : 0,
                                      qAlpha(pixel));
                continue;
            case ColorLayerModel::YUV:
            {
                const int r = qRed(pixel);
                const int g = qGreen(pixel);
                const int b = qBlue(pixel);
                const int yValue = clampToByte((77 * r + 150 * g + 29 * b) >> 8);
                const int uValue = clampToByte(128 + ((-43 * r - 85 * g + 128 * b) >> 8));
                const int vValue = clampToByte(128 + ((128 * r - 107 * g - 21 * b) >> 8));
                const int yy = (view.mask & 0x01U) != 0U ? yValue : 0;
                const int uu = (view.mask & 0x02U) != 0U ? uValue : 128;
                const int vv = (view.mask & 0x04U) != 0U ? vValue : 128;
                const auto rgb = ycbcrToRgb(yy, uu, vv);
                targetLine[x] = qRgba(rgb[0], rgb[1], rgb[2], qAlpha(pixel));
                continue;
            }
            case ColorLayerModel::Alpha:
            {
                const int alpha = qAlpha(pixel);
                targetLine[x] = qRgba(alpha, alpha, alpha, 255);
                continue;
            }
            default:
                break;
            }

            // QColor(QRgb) is opaque, matching the previous per-pixel QColor path.
            const QColor sourceColor(pixel);
            QColor filtered;
            switch (view.model)
            {
            case ColorLayerModel::CMYK:
            {
                const QColor cmyk = sourceColor.toCmyk();
                filtered = QColor::fromCmyk((view.mask & 0x01U) != 0U ? cmyk.cyan() : 0,
                                            (view.mask & 0x02U) != 0U ? cmyk.magenta() : 0,
                                            (view.mask & 0x04U) != 0U ? cmyk.yellow() : 0,
                                            (view.mask & 0x08U) != 0U ? cmyk.black() : 0,
                                            cmyk.alpha());
                break;
            }
            case ColorLayerModel::HSL:
            {
                const QColor hsl = sourceColor.toHsl();
                filtered = QColor::fromHsl((view.mask & 0x01U) != 0U ? hsl.hslHue() : 0,
                                           (view.mask & 0x02U) != 0U ? hsl.hslSaturation() : 0,
                                           (view.mask & 0x04U) != 0U ? hsl.lightness() : 0,
                                           hsl.alpha());
                break;
            }
            case ColorLayerModel::HSV:
            {
                const QColor hsv = sourceColor.toHsv();
                filtered = QColor::fromHsv((view.mask & 0x01U) != 0U ? hsv.hsvHue() : 0,
                                           (view.mask & 0x02U) != 0U ? hsv.hsvSaturation() : 0,
                                           (view.mask & 0x04U) != 0U ? hsv.value() : 0,
                                           hsv.alpha());
                break;
            }
            default:
                filtered = sourceColor;
                break;
            }
            targetLine[x] = filtered.rgba();
        }
    }

    return output;
}

QImage ImageDisplayTransform::buildMonoWindowImage()
{
    const QSize size = m_sourceImage.size();
    QImage& output = m_outputBuffers.acquire(size, m_plan.displayFormat);
    const quint16 mask = static_cast<quint16>((1U << m_plan.view.monoWindowBits) - 1U);
    const int scaleShift = 8 - static_cast<int>(m_plan.view.monoWindowBits);
    const int monoShift = m_plan.view.monoShift;
    const uchar* const sourceBits = m_sourceImage.constBits();
    const qsizetype sourceStride = m_sourceImage.bytesPerLine();
    uchar* const outputBits = output.bits();
    const qsizetype outputStride = output.bytesPerLine();
    const int width = size.width();

#pragma omp parallel for schedule(static) if(shouldParallelizeRows(size))
    for (int y = 0; y < size.height(); ++y)
    {
        const auto* sourceLine = reinterpret_cast<const quint16*>(sourceBits + static_cast<qsizetype>(y) * sourceStride);
        uchar* const targetLine = outputBits + static_cast<qsizetype>(y) * outputStride;
        for (int x = 0; x < width; ++x)
        {
            const quint16 windowValue = static_cast<quint16>((sourceLine[x] >> monoShift) & mask);
            targetLine[x] = static_cast<uchar>(scaleShift >= 0 ? (windowValue << scaleShift) : windowValue);
        }
    }

    return output;
}
