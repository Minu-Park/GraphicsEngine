#include "engine/backends/ImageHoverSampler.h"

#include "data/detail/GraphicsRangeSampling.h"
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
/** Keeps the readouts in the ImageViewBackend translation context they always used. */
[[nodiscard]] QString tr(const char* text)
{
    return QCoreApplication::translate("ImageViewBackend", text);
}

/** Explicit coverage is independent of the numeric sample. Absent and measured
 * reports keep the existing formatter; unconfirmed observations have no value
 * label. The caller supplies the report of this exact logical raster grid.
 */
[[nodiscard]] QString rasterCoverageText(const std::optional<GraphicsRasterCoverageView>& coverage,
                                         const QPoint& pixel, bool compact)
{
    if (!coverage || !coverage->report)
        return {};
    const auto state = graphicsRasterCoverageAt(coverage->report->coverage,
        static_cast<std::uint64_t>(pixel.x()), static_cast<std::uint64_t>(pixel.y()));
    if (state == GraphicsRasterSampleCoverage::Unavailable)
        return tr("Unavailable");
    if (state == GraphicsRasterSampleCoverage::Unknown)
        return compact ? tr("Unknown") : tr("Unknown coverage");
    return {};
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
[[nodiscard]] GraphicsCpu::detail::Ycbcr422Codes rawYcbcrCodes(
    const GraphicsImage& image, const Plan& plan, const QPoint& pixel)
{
    const auto* row = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    return GraphicsCpu::detail::readYcbcr422Codes(row, static_cast<std::size_t>(pixel.x()), plan.cbFirst);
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
QString nativePixelValueText(const GraphicsImage& image, const Plan& plan, const QPoint& pixel,
                             const std::optional<GraphicsRasterCoverageView>& coverage)
{
    if (!image.isValid() || pixel.x() < 0 || pixel.y() < 0
        || pixel.x() >= image.width || pixel.y() >= image.height)
        return {};

    // The existing compact native raster formats have measured-value labels.
    // Do not introduce labels for plans which never had a compact readout.
    if (plan.hover != Hover::None && plan.hover != Hover::JpegRaster
        && plan.hover != Hover::Range && plan.hover != Hover::ConvertedSample)
    {
        const auto label = rasterCoverageText(coverage, pixel, true);
        if (!label.isEmpty()) return label;
    }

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
    if (channel != RangeFrameChannel::Range)
    {
        const auto value = rangeChannelValueAt(frame, channel, pixel);
        return value ? QString::number(*value, 'g', 4) : QString::fromUtf8("—");
    }
    const auto displayUnit = resolveGraphicsLengthUnit(unit, frame->lengthUnit);
    const auto physical = GraphicsCpu::detail::rangeValueAt(
        *frame, channel, pixel.x(), pixel.y(), displayUnit);
    if (!physical) return QString::fromUtf8("—");
    const QString symbol = QString::fromUtf8(graphicsLengthUnitSymbol(displayUnit));
    return rangeReadoutNumber(*physical) + (symbol.isEmpty() ? QString() : QStringLiteral("\n") + symbol);
}

QString nativeHoverText(const GraphicsImage& image, const Plan& plan, const QPoint& pixel,
                        const QImage& jpegRaster, const std::optional<GraphicsRasterCoverageView>& coverage,
                        const GraphicsContentKind content)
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

    // Encoded JPEG is handled above; coverage here applies to the supplied
    // native raster grid. Preserve the existing coordinate/readout behavior.
    if (plan.hover != Hover::None && plan.hover != Hover::Range)
    {
        const auto label = rasterCoverageText(coverage, pixel, false);
        if (!label.isEmpty())
            return tr("X%1 Y%2 | %3").arg(pixel.x()).arg(pixel.y()).arg(label);
    }

    switch (plan.hover)
    {
    case Hover::Scalar:
    {
        const unsigned code = nativeMonoCode(image, plan, pixel);
        if (content == GraphicsContentKind::Confidence)
        {
            if (plan.sampleFormat == QImage::Format_Grayscale16)
                return tr("X%1 Y%2 | Confidence %3 (%4)").arg(pixel.x()).arg(pixel.y()).arg(code)
                    .arg(QString::number(code, 16).rightJustified(4, QLatin1Char('0')).toUpper());
            return tr("X%1 Y%2 | Confidence %3").arg(pixel.x()).arg(pixel.y()).arg(code);
        }
        if (content == GraphicsContentKind::Intensity)
        {
            if (plan.sampleFormat == QImage::Format_Grayscale16)
                return tr("X%1 Y%2 | Intensity %3 (%4)").arg(pixel.x()).arg(pixel.y()).arg(code)
                    .arg(QString::number(code, 16).rightJustified(4, QLatin1Char('0')).toUpper());
            return tr("X%1 Y%2 | Intensity %3").arg(pixel.x()).arg(pixel.y()).arg(code);
        }
        if (content == GraphicsContentKind::DisparityError)
            return tr("X%1 Y%2 | Disparity error code %3").arg(pixel.x()).arg(pixel.y()).arg(code);
        if (content == GraphicsContentKind::Range || content == GraphicsContentKind::Disparity)
        {
            const auto label = content == GraphicsContentKind::Range ? tr("Range code") : tr("Disparity code");
            if (plan.sampleFormat == QImage::Format_Grayscale16)
                return tr("X%1 Y%2 | %3 %4 (%5)").arg(pixel.x()).arg(pixel.y()).arg(label).arg(code)
                    .arg(QString::number(code, 16).rightJustified(4, QLatin1Char('0')).toUpper());
            return tr("X%1 Y%2 | %3 %4").arg(pixel.x()).arg(pixel.y()).arg(label).arg(code);
        }
        if (plan.sampleFormat == QImage::Format_Grayscale16)
            return tr("X%1 Y%2 | Mono %3 (%4)").arg(pixel.x()).arg(pixel.y()).arg(code)
                .arg(QString::number(code, 16).rightJustified(4, QLatin1Char('0')).toUpper());
        return tr("X%1 Y%2 | Mono %3").arg(pixel.x()).arg(pixel.y()).arg(code);
    }
    case Hover::WideScalar:
    {
        const double value = graphicsImageScalarAt(image, pixel.x(), pixel.y());
        const auto text = std::isfinite(value)
            ? QString::number(value, 'g', plan.floatingScalar ? 9 : 12)
            : QStringLiteral("--");
        if (plan.floatingScalar && content == GraphicsContentKind::Confidence)
            return tr("X%1 Y%2 | Confidence %3").arg(pixel.x()).arg(pixel.y()).arg(text);
        if (plan.floatingScalar && (content == GraphicsContentKind::Range || content == GraphicsContentKind::Disparity))
        {
            const auto label = content == GraphicsContentKind::Range ? tr("Range code") : tr("Disparity code");
            return tr("X%1 Y%2 | %3 %4").arg(pixel.x()).arg(pixel.y()).arg(label).arg(text);
        }
        return tr("X%1 Y%2 | Mono %3").arg(pixel.x()).arg(pixel.y()).arg(text);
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

    const GraphicsLengthUnit displayUnit = resolveGraphicsLengthUnit(
        lengthDisplayUnit,
        frame->lengthUnit);
    QString coordinateText = tr("X%1 Y%2")
        .arg(pixel.x())
        .arg(pixel.y());
    if (frame->hasPhysicalXY())
    {
        const auto position = GraphicsCpu::detail::rangePhysicalXYAt(
            *frame, pixel.x(), pixel.y(), displayUnit);
        if (position)
        {
            coordinateText = tr("X%1%2 Y%3%2")
                .arg(rangeReadoutNumber(position->x),
                     lengthUnitSuffix(displayUnit),
                     rangeReadoutNumber(position->y));
        }
    }

    // Read the shared calibrated or auxiliary measurement once in its native
    // unit. Preserve full Height hover's existing millimetre finite check,
    // then convert the same native value directly into the selected unit.
    const auto value = GraphicsCpu::detail::rangeValueAt(
        *frame, channel, pixel.x(), pixel.y(), frame->lengthUnit);
    if (!value)
    {
        return tr("%1 | %2 --").arg(coordinateText, channelName);
    }

    if (channel == RangeFrameChannel::Range)
    {
        if (!std::isfinite(convertGraphicsLength(*value, frame->lengthUnit, GraphicsLengthUnit::Millimeter)))
            return tr("%1 | %2 --").arg(coordinateText, channelName);
        const double displayValue = convertGraphicsLength(*value, frame->lengthUnit, displayUnit);
        return tr("%1 | %2 %3%4")
            .arg(coordinateText,
                 channelName,
                 rangeReadoutNumber(displayValue),
                 lengthUnitSuffix(displayUnit));
    }

    return tr("%1 | %2 %3")
        .arg(coordinateText, channelName,
             QString::number(*value, 'g', std::numeric_limits<float>::max_digits10));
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

    return GraphicsCpu::detail::rangeValueAt(
        *frame, channel, pixel.x(), pixel.y(), GraphicsLengthUnit::Millimeter);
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
