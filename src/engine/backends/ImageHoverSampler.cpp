#include "engine/backends/ImageHoverSampler.h"

#include "engine/backends/NativeImageConversion.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/backends/NativePixelDecoding.h"

#include <QColor>
#include <QCoreApplication>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

using namespace NativeImageConversion;
using namespace NativePixelDecoding;

namespace
{
GraphicsLengthUnit rangeReadoutValueUnit(const RangeFrame& frame, const GraphicsLengthUnit displayUnit)
{
    return frame.lengthUnit == GraphicsLengthUnit::Unspecified ? frame.lengthUnit : displayUnit;
}

/** Keeps the readouts in the ImageViewBackend translation context they always used. */
[[nodiscard]] QString tr(const char* text)
{
    return QCoreApplication::translate("ImageViewBackend", text);
}

/** A leading-space unit for an annotated readout, or nothing for a unitless source. */
[[nodiscard]] QString lengthUnitSuffix(const GraphicsLengthUnit unit)
{
    const QString symbol = QString::fromUtf8(graphicsLengthUnitSymbol(unit));
    return symbol.isEmpty() ? QString() : QStringLiteral(" ") + symbol;
}

/** Reads one original CFA sample; never demosaics or maps it to display depth. */
[[nodiscard]] QString rawBayerValueText(const GraphicsImage& image, const QPoint& pixel,
                                      const BayerPattern pattern)
{
    const NativeTileLayout layout = nativeTileLayout(image.pixelFormat);
    const auto* line = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    const std::uint32_t code = readComponent(
        line,
        pixel.x(),
        layout.componentBits,
        image.bitAlignment,
        usesWordAlignedComponents(image, layout.componentBits, 1));
    const BayerChannel channel = bayerChannelAt(pattern, pixel.x(), pixel.y());
    const QString channelName = channel == BayerChannel::Red
        ? QStringLiteral("R")
        : (channel == BayerChannel::Green ? QStringLiteral("G") : QStringLiteral("B"));
    return tr("Raw %1 %2").arg(channelName).arg(code);
}
}

namespace ImageHoverSampler
{
QString nativePixelValueText(const GraphicsImage& image, const QPoint& pixel)
{
    if (!image.isValid() || pixel.x() < 0 || pixel.y() < 0
        || pixel.x() >= image.width || pixel.y() >= image.height) return {};
    if (const auto pattern = bayerPatternFor(image.pixelFormat))
        return rawBayerValueText(image, pixel, *pattern);
    if (graphicsImageHasScalar(image.pixelFormat)) {
        const double value = graphicsImageScalarAt(image, pixel.x(), pixel.y());
        return std::isfinite(value) ? QString::number(value, 'g',
            image.pixelFormat == GraphicsImagePixelFormat::Mono32Float ? 4 : 12) : QString::fromUtf8("—");
    }
    const auto format = image.pixelFormat;
    const bool rgb = format == GraphicsImagePixelFormat::RGB24 || format == GraphicsImagePixelFormat::RGBA32;
    const bool bgr = format == GraphicsImagePixelFormat::BGR24 || format == GraphicsImagePixelFormat::BGRA32;
    if (!rgb && !bgr) return {};
    const int channels = format == GraphicsImagePixelFormat::RGBA32 || format == GraphicsImagePixelFormat::BGRA32 ? 4 : 3;
    const auto* code = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride
        + static_cast<std::size_t>(pixel.x()) * channels;
    return QStringLiteral("R %1\nG %2\nB %3").arg(code[bgr ? 2 : 0]).arg(code[1]).arg(code[bgr ? 0 : 2]);
}

QString rangePixelValueText(const RangeFrame* frame, const RangeFrameChannel channel,
                            const GraphicsLengthDisplayUnit unit, const QPoint& pixel)
{
    const auto value = rangeChannelValueAt(frame, channel, pixel);
    if (!value) return QString::fromUtf8("—");
    if (channel != RangeFrameChannel::Range) return QString::number(*value, 'g', 4);
    const auto displayUnit = resolveGraphicsLengthUnit(unit, frame->lengthUnit);
    const auto index = static_cast<std::size_t>(pixel.y()) * frame->width + pixel.x();
    const double physical = frame->physicalZAt(index, rangeReadoutValueUnit(*frame, displayUnit));
    if (!std::isfinite(physical)) return QString::fromUtf8("—");
    const QString symbol = QString::fromUtf8(graphicsLengthUnitSymbol(displayUnit));
    return QString::number(physical, 'g', 4) + (symbol.isEmpty() ? QString() : QStringLiteral("\n") + symbol);
}

QString nativeHoverText(const GraphicsImage& image, const QPoint& pixel)
{

    if (!image.isValid()
        || pixel.x() < 0
        || pixel.y() < 0
        || pixel.x() >= image.width
        || pixel.y() >= image.height)
    {
        return QString();
    }
    if (graphicsImageHasWideScalar(image.pixelFormat)) {
        const double value=graphicsImageScalarAt(image,pixel.x(),pixel.y());
        return tr("X%1 Y%2 | Mono %3").arg(pixel.x()).arg(pixel.y())
            .arg(std::isfinite(value) ? QString::number(value,'g',image.pixelFormat==GraphicsImagePixelFormat::Mono32Float ? 9 : 12) : QStringLiteral("--"));
    }


    if (const std::optional<BayerPattern> pattern = bayerPatternFor(image.pixelFormat))
    {
        // D5: report the raw CFA code and its color, then the displayed RGB.
        QString text = tr("X%1 Y%2 | %3").arg(pixel.x()).arg(pixel.y())
            .arg(rawBayerValueText(image, pixel, *pattern));
        const QRect sampleRect = normalizedNativeTileRect(image, QRect(pixel, QSize(1, 1)));
        const QImage sampleImage = convertBayerTile(image, sampleRect, QSize(), 1, kAllRgbChannels);
        const QPoint localPixel = pixel - sampleRect.topLeft();
        if (!sampleImage.isNull() && sampleImage.rect().contains(localPixel))
        {
            const QColor color = sampleImage.pixelColor(localPixel);
            text += tr(" | RGB %1 %2 %3").arg(color.red()).arg(color.green()).arg(color.blue());
        }
        return text;
    }
    if (image.pixelFormat != GraphicsImagePixelFormat::YCbCr422_8
        && image.pixelFormat != GraphicsImagePixelFormat::YCbCr422_8_CbYCrY)
    {
        const QRect sampleRect = normalizedNativeTileRect(
            image, QRect(pixel, QSize(1, 1)));
        const std::optional<GraphicsImage> cropped = copyNativeTileSource(image, sampleRect);
        if (!cropped.has_value())
        {
            return QString();
        }
        QImage conversionBuffer;
        const QImage sampleImage = convertGraphicsImageToQImage(
            *cropped, conversionBuffer, QSize(), 1);
        const QPoint localPixel = pixel - sampleRect.topLeft();
        if (sampleImage.isNull()
            || localPixel.x() < 0 || localPixel.y() < 0
            || localPixel.x() >= sampleImage.width() || localPixel.y() >= sampleImage.height())
        {
            return tr("X%1 Y%2 | %3")
                .arg(pixel.x())
                .arg(pixel.y())
                .arg(graphicsImageFormatName(image.pixelFormat));
        }
        const NativeTileLayout layout = nativeTileLayout(image.pixelFormat);
        if (sampleImage.format() == QImage::Format_Grayscale16)
        {
            const auto* row = reinterpret_cast<const quint16*>(
                sampleImage.constScanLine(localPixel.y()));
            const quint16 value = row[localPixel.x()];
            return tr("X%1 Y%2 | Mono %3 (%4)")
                .arg(pixel.x())
                .arg(pixel.y())
                .arg(value)
                .arg(QString::number(value, 16).rightJustified(4, QLatin1Char('0')).toUpper());
        }
        const QColor color = sampleImage.pixelColor(localPixel);
        if (layout.componentCount == 1 && !layout.phaseSensitive)
        {
            return tr("X%1 Y%2 | Mono %3")
                .arg(pixel.x())
                .arg(pixel.y())
                .arg(color.value());
        }
        return tr("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(color.red())
            .arg(color.green())
            .arg(color.blue());
    }

    const auto* row = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    const int pairOffset = (pixel.x() & ~1) * 2;
    const bool cbFirst = graphicsImagePixelFormatInfo(image.pixelFormat).cbFirst;
    const int y0 = cbFirst ? row[pairOffset + 1] : row[pairOffset];
    const int cb = cbFirst ? row[pairOffset] : row[pairOffset + 1];
    const int y1 = cbFirst ? row[pairOffset + 3] : row[pairOffset + 2];
    const int cr = cbFirst ? row[pairOffset + 2] : row[pairOffset + 3];
    std::array<uchar, 4> rgba{};
    writeYcbcrPixel(
        rgba.data(),
        (pixel.x() & 1) != 0 ? y1 : y0,
        cb,
        cr,
        ycbcrLookup());
    return tr("X%1 Y%2 | RGB %3 %4 %5")
        .arg(pixel.x())
        .arg(pixel.y())
        .arg(rgba[0])
        .arg(rgba[1])
        .arg(rgba[2]);
}

QString rangeHoverText(const RangeFrame* frame,
                       const RangeFrameChannel channel,
                       const GraphicsLengthDisplayUnit lengthDisplayUnit,
                       const QPoint& pixel)
{
    const QString channelName = rangeChannelName(frame, channel);
    if (frame == nullptr
        || !frame->isValid()
        || pixel.x() < 0
        || pixel.y() < 0
        || pixel.x() >= frame->width
        || pixel.y() >= frame->height)
    {
        return tr("X%1 Y%2 | %3 --")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(channelName);
    }

    const std::size_t index = static_cast<std::size_t>(pixel.y())
        * static_cast<std::size_t>(frame->width)
        + static_cast<std::size_t>(pixel.x());
    const GraphicsLengthUnit displayUnit = resolveGraphicsLengthUnit(
        lengthDisplayUnit,
        frame->lengthUnit);
    const GraphicsLengthUnit valueUnit = rangeReadoutValueUnit(*frame, displayUnit);
    QString coordinateText = tr("X%1 Y%2")
        .arg(pixel.x())
        .arg(pixel.y());
    if (frame->hasPhysicalXY())
    {
        const float x = frame->physicalXAt(index, pixel.x(), valueUnit);
        const float y = frame->physicalYAt(index, pixel.y(), valueUnit);
        if (std::isfinite(x) && std::isfinite(y))
        {
            coordinateText = tr("X%1%2 Y%3%2")
                .arg(QString::number(x, 'g', 8),
                     lengthUnitSuffix(displayUnit),
                     QString::number(y, 'g', 8));
        }
    }

    const auto value = rangeChannelValueAt(frame, channel, pixel);
    if (!value.has_value())
    {
        return tr("%1 | %2 --").arg(coordinateText, channelName);
    }

    if (channel == RangeFrameChannel::Range)
    {
        const float displayValue = frame->physicalZAt(index, valueUnit);
        return tr("%1 | %2 %3%4")
            .arg(coordinateText,
                 channelName,
                 QString::number(displayValue, 'g', 8),
                 lengthUnitSuffix(displayUnit));
    }

    return tr("%1 | %2 %3")
        .arg(coordinateText, channelName, QString::number(*value, 'g', 6));
}

std::optional<float> rangeChannelValueAt(const RangeFrame* frame,
                                         const RangeFrameChannel channel,
                                         const QPoint& pixel)
{
    if (frame == nullptr
        || !frame->isValid()
        || pixel.x() < 0
        || pixel.y() < 0
        || pixel.x() >= frame->width
        || pixel.y() >= frame->height)
    {
        return std::nullopt;
    }

    const std::size_t index = static_cast<std::size_t>(pixel.y()) * static_cast<std::size_t>(frame->width)
                            + static_cast<std::size_t>(pixel.x());
    if (channel == RangeFrameChannel::Range)
    {
        if (!frame->rangeSampleIsValid(index))
        {
            return std::nullopt;
        }
        const float value = frame->physicalZAt(index);
        return std::isfinite(value) ? std::optional<float>(value) : std::nullopt;
    }

    switch (channel)
    {
    case RangeFrameChannel::Range:
        return std::nullopt;
    case RangeFrameChannel::Intensity:
        return frame->intensitySampleIsValid(index)
            ? std::optional<float>(frame->intensity[index])
            : std::nullopt;
    case RangeFrameChannel::Confidence:
        return frame->confidenceSampleIsValid(index)
            ? std::optional<float>(frame->confidence[index])
            : std::nullopt;
    }

    return std::nullopt;
}

QString rangeChannelName(const RangeFrame* frame, const RangeFrameChannel channel)
{
    if (frame != nullptr)
    {
        const MeasurementFieldDescriptor* descriptor = nullptr;
        switch (channel)
        {
        case RangeFrameChannel::Range:
            descriptor = &frame->rangeField;
            break;
        case RangeFrameChannel::Intensity:
            descriptor = &frame->intensityField;
            break;
        case RangeFrameChannel::Confidence:
            descriptor = &frame->confidenceField;
            break;
        }

        if (descriptor != nullptr && !descriptor->displayName.empty())
        {
            return QString::fromStdString(descriptor->displayName);
        }
    }

    switch (channel)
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
}
