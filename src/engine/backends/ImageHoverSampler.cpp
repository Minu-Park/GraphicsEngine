#include "engine/backends/ImageHoverSampler.h"

#include "engine/backends/NativeImageConversion.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/backends/NativePixelDecoding.h"
#include "graphics/StoredValueText.h"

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
    const GraphicsImageReader& image, const Plan& plan, const QPoint& pixel)
{
    const auto* row = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    return GraphicsCpu::detail::readRgbCodes(row, static_cast<std::size_t>(pixel.x()),
        plan.componentBits, plan.componentCount, plan.bgr, plan.alpha, image.packing);
}

/** BiColor has two original measured codes, not three demosaiced colors. */
[[nodiscard]] GraphicsCpu::detail::BiColorCodes rawBiColorCodes(
    const GraphicsImageReader& image, const Plan& plan, const QPoint& pixel)
{
    const auto* row = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    return GraphicsCpu::detail::readBiColorCodes(row, static_cast<std::size_t>(pixel.x()),
        plan.componentBits, image.packing, image.info.cfa);
}

/** Reads the measured luma and shared original chroma codes, not RGB conversion. */
[[nodiscard]] GraphicsCpu::detail::Ycbcr422Codes rawYcbcrCodes(
    const GraphicsImageReader& image, const Plan& plan, const QPoint& pixel)
{
    const auto* row = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    return GraphicsCpu::detail::readYcbcr422Codes(row, static_cast<std::size_t>(pixel.x()), plan.cbFirst);
}

/** Reads one original CFA sample; never demosaics or maps it to display depth. */
[[nodiscard]] QString rawBayerValueText(const GraphicsImageReader& image, const Plan& plan, const QPoint& pixel)
{
    const auto code = image.code(pixel.x(), pixel.y());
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

/** A number of an image as text: integers in full, floating-point numbers with the digits that they carry, or with few
 * if the text must fit into a pixel. */
[[nodiscard]] QString sampleText(const GraphicsImageReader& image, const std::size_t channel, const QPoint& pixel,
                                 const bool compact = false)
{
    const double value = image.stored(channel, pixel.x(), pixel.y());
    if (!std::isfinite(value)) return QStringLiteral("--");
    const auto& samples = image.channel(channel);
    if (samples.type != GraphicsSampleType::Float && samples.bits > 32U
        && image.info.family == GraphicsImagePixelFamily::Channels)
        if (const auto exact = image.samples(channel).exactValue(pixel.x(), pixel.y()))
            return graphics::storedValueText({*exact, samples.type, samples.bits}, compact);
    return graphics::storedValueText({value, samples.type, samples.bits}, compact);
}

[[nodiscard]] QString channelName(const GraphicsImageReader& image, const std::size_t channel, const QPoint& pixel)
{
    using Role = GraphicsChannelRole;
    switch (image.channel(channel).role)
    {
    case Role::Red: return QStringLiteral("R");
    case Role::Green: return QStringLiteral("G");
    case Role::Blue: return QStringLiteral("B");
    case Role::Alpha: return QStringLiteral("A");
    case Role::Luma: return QStringLiteral("Y");
    case Role::ChromaBlue: return QStringLiteral("Cb");
    case Role::ChromaRed: return QStringLiteral("Cr");
    case Role::Mosaic:
        if (const auto pattern = bayerPatternFor(image.info.cfa))
        {
            const BayerChannel color = bayerChannelAt(*pattern, pixel.x(), pixel.y());
            return color == BayerChannel::Red ? tr("Raw R") : color == BayerChannel::Green ? tr("Raw G") : tr("Raw B");
        }
        return tr("Raw");
    default: return {};
    }
}

/** What the only number of a pixel is: the content that the producer reports, or else the channel that holds it. */
[[nodiscard]] QString contentName(const GraphicsImageReader& image, const GraphicsContentKind reported)
{
    const auto role = image.channel(0U).role;
    const auto content = reported != GraphicsContentKind::Unspecified ? reported
        : role == GraphicsChannelRole::Confidence ? GraphicsContentKind::Confidence
        : role == GraphicsChannelRole::Intensity  ? GraphicsContentKind::Intensity
                                                  : reported;
    switch (content)
    {
    case GraphicsContentKind::Confidence: return tr("Confidence");
    case GraphicsContentKind::Intensity: return tr("Intensity");
    case GraphicsContentKind::DisparityError: return tr("Disparity error code");
    case GraphicsContentKind::Range: return tr("Range code");
    case GraphicsContentKind::Disparity: return tr("Disparity code");
    default: return role == GraphicsChannelRole::Luma ? tr("Luma Y") : tr("Mono");
    }
}

/** The two measured samples of a generic BiColor pixel, in its actual phase. */
[[nodiscard]] QString genericBiColorText(const GraphicsImageReader& image, const QPoint& pixel, const bool compact)
{
    const bool red = GraphicsCpu::detail::biColorComponentLayout(image.info.cfa).isRed(
        static_cast<std::size_t>(pixel.x()));
    const auto green = image.find(GraphicsChannelRole::Green);
    const auto alternating = image.find(red ? GraphicsChannelRole::Red : GraphicsChannelRole::Blue);
    return QStringLiteral("G %1%2%3 %4")
        .arg(green ? sampleText(image, *green, pixel, compact) : QStringLiteral("--"),
             compact ? QStringLiteral("\n") : QStringLiteral(" "),
             red ? QStringLiteral("R") : QStringLiteral("B"),
             alternating ? sampleText(image, *alternating, pixel, compact) : QStringLiteral("--"));
}

/** The stored values of an image that the display shows through a copy. */
[[nodiscard]] QString channelsText(const GraphicsImageReader& image, const QPoint& pixel, const GraphicsContentKind content)
{
    const QString position = tr("X%1 Y%2 | ").arg(pixel.x()).arg(pixel.y());
    if (image.info.scalar) return position + contentName(image, content) + QLatin1Char(' ') + sampleText(image, 0U, pixel);
    if (image.info.biColor()) return position + tr("Raw ") + genericBiColorText(image, pixel, false);
    QStringList parts;
    for (std::size_t i = 0; i < image.channelCount(); ++i)
        parts << (channelName(image, i, pixel) + QLatin1Char(' ') + sampleText(image, i, pixel)).trimmed();
    return position + parts.join(QLatin1Char(' '));
}

[[nodiscard]] QString channelsCompactText(const GraphicsImageReader& image, const QPoint& pixel)
{
    if (image.info.scalar) return sampleText(image, 0U, pixel, true);
    if (image.info.biColor()) return genericBiColorText(image, pixel, true);
    QStringList lines;
    for (std::size_t i = 0; i < image.channelCount(); ++i)
        lines << (channelName(image, i, pixel) + QLatin1Char(' ') + sampleText(image, i, pixel, true)).trimmed();
    return lines.join(QLatin1Char('\n'));
}

[[nodiscard]] unsigned nativeMonoCode(const GraphicsImageReader& image, const QPoint& pixel)
{
    return image.code(pixel.x(), pixel.y());
}
}

namespace ImageHoverSampler
{
QString nativePixelValueText(const GraphicsImageReader& image, const Plan& plan, const QPoint& pixel,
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

    if (image.info.family == GraphicsImagePixelFamily::Channels) return channelsCompactText(image, pixel);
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
        return QString::number(nativeMonoCode(image, pixel));
    case Hover::WideScalar:
    {
        const double value = graphicsImageScalarAt(image, pixel.x(), pixel.y());
        return std::isfinite(value) ? QString::number(value, 'g', plan.floatingScalar ? 4 : 12)
                                    : QStringLiteral("\u2014");
    }
    case Hover::PackedRgb8:
    {
        const auto codes = rawRgbCodes(image, plan, pixel);
        return QStringLiteral("R %1\nG %2\nB %3")
            .arg(codes.red).arg(codes.green).arg(codes.blue);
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

QString rangePixelValueText(const GraphicsRangeReader& range, const RangeFrameChannel& channel,
                            const GraphicsLengthDisplayUnit unit, const QPoint& pixel)
{
    const auto displayUnit = resolveGraphicsLengthUnit(unit, range.lengthUnit());
    const auto physical = range.value(channel, pixel.x(), pixel.y(), displayUnit);
    if (!physical) return QString::fromUtf8("—");
    if (channel != RangeFrameChannel::Range) return QString::number(*physical, 'g', 4);
    const QString symbol = QString::fromUtf8(graphicsLengthUnitSymbol(displayUnit));
    return rangeReadoutNumber(*physical) + (symbol.isEmpty() ? QString() : QStringLiteral("\n") + symbol);
}

QString nativeHoverText(const GraphicsImageReader& image, const Plan& plan, const QPoint& pixel,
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

    if (image.info.family == GraphicsImagePixelFamily::Channels) return channelsText(image, pixel, content);
    switch (plan.hover)
    {
    case Hover::Scalar:
    {
        const unsigned code = nativeMonoCode(image, pixel);
        const QString text = tr("X%1 Y%2 | %3 %4").arg(pixel.x()).arg(pixel.y()).arg(contentName(image, content)).arg(code);
        // The code of a disparity error is a flag, not a measured number.
        if (plan.sampleFormat != QImage::Format_Grayscale16 || content == GraphicsContentKind::DisparityError) return text;
        return text + tr(" (%1)").arg(QString::number(code, 16).rightJustified(4, QLatin1Char('0')).toUpper());
    }
    case Hover::WideScalar:
    {
        return tr("X%1 Y%2 | %3 %4").arg(pixel.x()).arg(pixel.y()).arg(contentName(image, content), sampleText(image, 0U, pixel));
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
        const auto codes = rawRgbCodes(image, plan, pixel);
        return tr("X%1 Y%2 | RGB %3 %4 %5").arg(pixel.x()).arg(pixel.y())
            .arg(codes.red).arg(codes.green).arg(codes.blue);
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
        const auto cropped = croppedNativeSource(image, plan, sampleRect);
        if (!cropped)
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

QString rangeHoverText(const GraphicsRangeHandle& frame,
                       const RangeFrameChannel& channel,
                       const GraphicsLengthDisplayUnit lengthDisplayUnit,
                       const QPoint& pixel)
{
    const QString channelName = rangeChannelName(frame, channel);
    const auto range = GraphicsRangeReader(frame);
    if (pixel.x() < 0 || pixel.y() < 0 || pixel.x() >= range.width() || pixel.y() >= range.height())
    {
        return tr("X%1 Y%2 | %3 --")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(channelName);
    }

    const GraphicsLengthUnit displayUnit = resolveGraphicsLengthUnit(
        lengthDisplayUnit,
        range.lengthUnit());
    QString coordinateText = tr("X%1 Y%2")
        .arg(pixel.x())
        .arg(pixel.y());
    if (const auto position = range.physicalXY(pixel.x(), pixel.y(), displayUnit))
    {
        coordinateText = tr("X%1%2 Y%3%2")
            .arg(rangeReadoutNumber(position.x),
                 lengthUnitSuffix(displayUnit),
                 rangeReadoutNumber(position.y));
    }

    // Read the shared calibrated or auxiliary measurement once in its native
    // unit. Preserve full Height hover's existing millimetre finite check,
    // then convert the same native value directly into the selected unit.
    const auto value = range.value(channel, pixel.x(), pixel.y(), range.lengthUnit());
    if (!value)
    {
        return tr("%1 | %2 --").arg(coordinateText, channelName);
    }

    if (channel == RangeFrameChannel::Range)
    {
        if (!std::isfinite(convertGraphicsLength(*value, range.lengthUnit(), GraphicsLengthUnit::Millimeter)))
            return tr("%1 | %2 --").arg(coordinateText, channelName);
        const double displayValue = convertGraphicsLength(*value, range.lengthUnit(), displayUnit);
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

std::optional<double> rangeChannelValueAt(const GraphicsRangeHandle& frame,
                                          const RangeFrameChannel& channel,
                                          const QPoint& pixel)
{
    if (!frame) return std::nullopt;
    return GraphicsRangeReader(frame).value(channel, pixel.x(), pixel.y(), GraphicsLengthUnit::Millimeter);
}

QString rangeChannelName(const GraphicsRangeHandle& frame, const RangeFrameChannel& channel)
{
    const auto producerName = [&] {
        if (!frame) return std::string();
        if (channel == RangeFrameChannel::Range) return frame->rangeField.displayName;
        if (channel == RangeFrameChannel::Intensity) return frame->intensityField.displayName;
        if (channel == RangeFrameChannel::Confidence) return frame->confidenceField.displayName;
        const ScalarField* const scalar = rangeFrameScalarField(*frame, channel.name());
        return scalar != nullptr ? scalar->descriptor.displayName : std::string();
    }();
    if (!producerName.empty()) return QString::fromStdString(producerName);
    switch (channel.kind())
    {
    case RangeFrameChannel::Range: break;
    case RangeFrameChannel::Intensity: return tr("Intensity");
    case RangeFrameChannel::Confidence: return tr("Confidence");
    case RangeFrameChannel::Scalar: return QString::fromStdString(channel.name());
    }
    return tr("Range");
}
}
