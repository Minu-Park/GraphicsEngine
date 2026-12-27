#include "engine/backends/ImageHoverSampler.h"

#include "data/detail/GraphicsRangeCoordinateAccess.h"
#include "engine/backends/NativeImageConversion.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/backends/NativePixelDecoding.h"

#include <QColor>
#include <QCoreApplication>

#include <array>
#include <cmath>
#include <limits>
#include <cstddef>
#include <cstdint>

using namespace NativeImageConversion;
using namespace NativePixelDecoding;
using ImageDisplayPlan::Hover;
using ImageDisplayPlan::Plan;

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

/** Reads a full-depth color sample, independent of the 8-bit presentation raster. */
[[nodiscard]] GraphicsCpu::detail::RgbCodes rawRgbCodes(
    const GraphicsImage& image, const Plan& plan, const QPoint& pixel)
{
    const auto* row = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    return GraphicsCpu::detail::readRgbCodes(row, static_cast<std::size_t>(pixel.x()),
        plan.componentBits, plan.componentCount, plan.bgr, plan.alpha, image.packing);
}

/** BiColor has two original measured codes, not three demosaiced colors. */
[[nodiscard]] GraphicsCpu::detail::BiColorCodes rawBiColorCodes(
    const GraphicsImage& image, const Plan& plan, const QPoint& pixel)
{
    const auto* row = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    return GraphicsCpu::detail::readBiColorCodes(row, static_cast<std::size_t>(pixel.x()),
        plan.componentBits, image.packing, graphicsImagePixelFormatInfo(image.pixelFormat).cfa);
}

/** Reads the measured luma and shared original chroma codes, not RGB conversion. */
[[nodiscard]] graphics::detail::Ycbcr422Codes rawYcbcrCodes(
    const GraphicsImage& image, const Plan& plan, const QPoint& pixel)
{
    const auto* row = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    return graphics::detail::readYcbcr422Codes(row, static_cast<std::size_t>(pixel.x()), plan.cbFirst);
}

/** Reads one original CFA sample; never demosaics or maps it to display depth. */
[[nodiscard]] QString rawBayerValueText(const GraphicsImage& image, const Plan& plan, const QPoint& pixel)
{
    const auto* line = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    const std::uint32_t code = readComponent(
        line,
        pixel.x(),
        plan.componentBits,
        image.packing);
    const BayerChannel channel = bayerChannelAt(plan.bayerPattern, pixel.x(), pixel.y());
    const QString channelName = channel == BayerChannel::Red
        ? QStringLiteral("R")
        : (channel == BayerChannel::Green ? QStringLiteral("G") : QStringLiteral("B"));
    return tr("Raw %1 %2").arg(channelName).arg(code);
}

[[nodiscard]] QString rangeReadoutNumber(const double value)
{
    // Fifteen significant digits preserve a one-nanometre step at a one-metre
    // offset while keeping compact integers and ordinary values unchanged.
    return QString::number(value, 'g', 15);
}

[[nodiscard]] unsigned nativeMonoCode(const GraphicsImage& image, const Plan& plan, const QPoint& pixel)
{
    const auto* line = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    return readComponent(line, pixel.x(), plan.componentBits, image.packing);
}
}

namespace ImageHoverSampler
{
QString nativePixelValueText(const GraphicsImage& image, const Plan& plan, const QPoint& pixel)
{
    if (!image.isValid() || pixel.x() < 0 || pixel.y() < 0
        || pixel.x() >= image.width || pixel.y() >= image.height)
        return {};

    switch (plan.hover)
    {
    case Hover::BayerRaw:
        return rawBayerValueText(image, plan, pixel);
    case Hover::BiColorRaw:
    {
        const auto codes = rawBiColorCodes(image, plan, pixel);
        return QStringLiteral("G %1\n%2 %3").arg(codes.green)
            .arg(codes.red ? QStringLiteral("R") : QStringLiteral("B")).arg(codes.alternating);
    }
    case Hover::YCbCr:
    {
        const auto codes = rawYcbcrCodes(image, plan, pixel);
        return QStringLiteral("Y %1\nCb %2\nCr %3").arg(codes.y).arg(codes.cb).arg(codes.cr);
    }
    case Hover::Scalar:
        return QString::number(nativeMonoCode(image, plan, pixel));
    case Hover::WideScalar:
    {
        const double value = graphicsImageScalarAt(image, pixel.x(), pixel.y());
        return std::isfinite(value) ? QString::number(value, 'g', plan.floatingScalar ? 4 : 12)
                                    : QStringLiteral("\u2014");
    }
    case Hover::PackedRgb8:
    {
        const auto* code = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride
            + static_cast<std::size_t>(pixel.x()) * plan.componentCount;
        return QStringLiteral("R %1\nG %2\nB %3")
            .arg(code[plan.bgr ? 2 : 0]).arg(code[1]).arg(code[plan.bgr ? 0 : 2]);
    }
    case Hover::RgbFullDepth:
    {
        const auto codes = rawRgbCodes(image, plan, pixel);
        QString text = QStringLiteral("R %1\nG %2\nB %3").arg(codes.red).arg(codes.green).arg(codes.blue);
        if (plan.alpha) text += QStringLiteral("\nA %1").arg(codes.alpha);
        return text;
    }
    default:
        return {};
    }
}

QString rangePixelValueText(const RangeFrame* frame, const RangeFrameChannel channel,
                            const GraphicsLengthDisplayUnit unit, const QPoint& pixel)
{
    if (frame == nullptr
        || pixel.x() < 0 || pixel.y() < 0
        || pixel.x() >= frame->width || pixel.y() >= frame->height)
        return QString::fromUtf8("—");
    const auto index = static_cast<std::size_t>(pixel.y())
        * static_cast<std::size_t>(frame->width)
        + static_cast<std::size_t>(pixel.x());
    if (channel != RangeFrameChannel::Range)
    {
        const auto value = rangeChannelValueAt(frame, channel, pixel);
        return value ? QString::number(*value, 'g', 4) : QString::fromUtf8("—");
    }
    if (!frame->rangeSampleIsValid(index)) return QString::fromUtf8("—");
    const auto displayUnit = resolveGraphicsLengthUnit(unit, frame->lengthUnit);
    const double physical = GraphicsRangeGeometry::detail::RangeCoordinateAccess::zAt(
        *frame, index, rangeReadoutValueUnit(*frame, displayUnit));
    if (!std::isfinite(physical)) return QString::fromUtf8("—");
    const QString symbol = QString::fromUtf8(graphicsLengthUnitSymbol(displayUnit));
    return rangeReadoutNumber(physical) + (symbol.isEmpty() ? QString() : QStringLiteral("\n") + symbol);
}

QString nativeHoverText(const GraphicsImage& image, const Plan& plan, const QPoint& pixel,
                        const QImage& jpegRaster)
{
    if (plan.hover == Hover::JpegRaster)
    {
        if (!jpegRaster.rect().contains(pixel))
            return {};
        const QColor color = jpegRaster.pixelColor(pixel);
        if (jpegRaster.pixelFormat().colorModel() == QPixelFormat::Grayscale)
            return tr("X%1 Y%2 | Mono %3").arg(pixel.x()).arg(pixel.y()).arg(color.value());
        return tr("X%1 Y%2 | RGB %3 %4 %5").arg(pixel.x()).arg(pixel.y())
            .arg(color.red()).arg(color.green()).arg(color.blue());
    }
    if (!image.isValid() || pixel.x() < 0 || pixel.y() < 0
        || pixel.x() >= image.width || pixel.y() >= image.height)
        return {};

    switch (plan.hover)
    {
    case Hover::Scalar:
    {
        const unsigned code = nativeMonoCode(image, plan, pixel);
        if (plan.sampleFormat == QImage::Format_Grayscale16)
            return tr("X%1 Y%2 | Mono %3 (%4)").arg(pixel.x()).arg(pixel.y()).arg(code)
                .arg(QString::number(code, 16).rightJustified(4, QLatin1Char('0')).toUpper());
        return tr("X%1 Y%2 | Mono %3").arg(pixel.x()).arg(pixel.y()).arg(code);
    }
    case Hover::WideScalar:
    {
        const double value = graphicsImageScalarAt(image, pixel.x(), pixel.y());
        return tr("X%1 Y%2 | Mono %3").arg(pixel.x()).arg(pixel.y())
            .arg(std::isfinite(value) ? QString::number(value, 'g', plan.floatingScalar ? 9 : 12)
                                      : QStringLiteral("--"));
    }
    case Hover::BayerRaw:
    {
        // D5: report the raw CFA code and its color, then the displayed RGB.
        QString text = tr("X%1 Y%2 | %3").arg(pixel.x()).arg(pixel.y())
            .arg(rawBayerValueText(image, plan, pixel));
        const QRect sampleRect = normalizedNativeTileRect(image, plan, QRect(pixel, QSize(1, 1)));
        const QImage sampleImage = convertBayerTile(image, plan, sampleRect, QSize(), 1, kAllRgbChannels);
        const QPoint localPixel = pixel - sampleRect.topLeft();
        if (!sampleImage.isNull() && sampleImage.rect().contains(localPixel))
        {
            const QColor color = sampleImage.pixelColor(localPixel);
            text += tr(" | RGB %1 %2 %3").arg(color.red()).arg(color.green()).arg(color.blue());
        }
        return text;
    }
    case Hover::PackedRgb8:
    {
        const auto* code = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride
            + static_cast<std::size_t>(pixel.x()) * plan.componentCount;
        return tr("X%1 Y%2 | RGB %3 %4 %5").arg(pixel.x()).arg(pixel.y())
            .arg(code[plan.bgr ? 2 : 0]).arg(code[1]).arg(code[plan.bgr ? 0 : 2]);
    }
    case Hover::RgbFullDepth:
    {
        const auto codes = rawRgbCodes(image, plan, pixel);
        QString text = tr("X%1 Y%2 | RGB %3 %4 %5").arg(pixel.x()).arg(pixel.y())
            .arg(codes.red).arg(codes.green).arg(codes.blue);
        if (plan.alpha) text += tr(" | A %1").arg(codes.alpha);
        return text;
    }
    case Hover::BiColorRaw:
    {
        const auto codes = rawBiColorCodes(image, plan, pixel);
        return tr("X%1 Y%2 | Raw G %3 %4 %5").arg(pixel.x()).arg(pixel.y()).arg(codes.green)
            .arg(codes.red ? QStringLiteral("R") : QStringLiteral("B")).arg(codes.alternating);
    }
    case Hover::ConvertedSample:
    {
        const QRect sampleRect = normalizedNativeTileRect(
            image, plan, QRect(pixel, QSize(1, 1)));
        const std::optional<GraphicsImage> cropped = copyNativeTileSource(image, plan, sampleRect);
        if (!cropped.has_value())
        {
            return QString();
        }
        QImage conversionBuffer;
        const Plan samplePlan = ImageDisplayPlan::forNativeDecode(plan, *cropped, {}, kAllRgbChannels);
        const QImage sampleImage = convertGraphicsImageToQImage(
            *cropped, samplePlan, conversionBuffer, {}, 1);
        const QPoint localPixel = pixel - sampleRect.topLeft();
        if (sampleImage.isNull()
            || localPixel.x() < 0 || localPixel.y() < 0
            || localPixel.x() >= sampleImage.width() || localPixel.y() >= sampleImage.height())
        {
            return tr("X%1 Y%2 | %3")
                .arg(pixel.x())
                .arg(pixel.y())
                .arg(graphicsImageFormatName(image));
        }
        const QColor color = sampleImage.pixelColor(localPixel);
        if (plan.model == ColorLayerModel::Mono)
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
    case Hover::YCbCr:
    {
        const auto codes = rawYcbcrCodes(image, plan, pixel);
        const auto rgb = ycbcrToRgb(codes.y, codes.cb, codes.cr);
        return tr("X%1 Y%2 | YCbCr %3 %4 %5 | RGB %6 %7 %8")
            .arg(pixel.x()).arg(pixel.y())
            .arg(codes.y).arg(codes.cb).arg(codes.cr)
            .arg(rgb[0]).arg(rgb[1]).arg(rgb[2]);
    }
    default:
        return {};
    }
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
        const double x = GraphicsRangeGeometry::detail::RangeCoordinateAccess::xAt(
            *frame, index, pixel.x(), valueUnit);
        const double y = GraphicsRangeGeometry::detail::RangeCoordinateAccess::yAt(
            *frame, index, pixel.y(), valueUnit);
        if (std::isfinite(x) && std::isfinite(y))
        {
            coordinateText = tr("X%1%2 Y%3%2")
                .arg(rangeReadoutNumber(x),
                     lengthUnitSuffix(displayUnit),
                     rangeReadoutNumber(y));
        }
    }

    const auto value = rangeChannelValueAt(frame, channel, pixel);
    if (!value.has_value())
    {
        return tr("%1 | %2 --").arg(coordinateText, channelName);
    }

    if (channel == RangeFrameChannel::Range)
    {
        const double displayValue = GraphicsRangeGeometry::detail::RangeCoordinateAccess::zAt(
            *frame, index, valueUnit);
        return tr("%1 | %2 %3%4")
            .arg(coordinateText,
                 channelName,
                 rangeReadoutNumber(displayValue),
                 lengthUnitSuffix(displayUnit));
    }

    const int digits = channel == RangeFrameChannel::Confidence
        ? std::numeric_limits<float>::max_digits10 : 6;
    return tr("%1 | %2 %3")
        .arg(coordinateText, channelName, QString::number(*value, 'g', digits));
}

std::optional<double> rangeChannelValueAt(const RangeFrame* frame,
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
        const double value = GraphicsRangeGeometry::detail::RangeCoordinateAccess::zAt(
            *frame, index, GraphicsLengthUnit::Millimeter);
        return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
    }

    switch (channel)
    {
    case RangeFrameChannel::Range:
        return std::nullopt;
    case RangeFrameChannel::Intensity:
        return frame->intensitySampleIsValid(index)
            ? std::optional<double>(frame->intensity[index])
            : std::nullopt;
    case RangeFrameChannel::Confidence:
        return frame->confidenceSampleIsValid(index)
            ? std::optional<double>(frame->confidence[index])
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
