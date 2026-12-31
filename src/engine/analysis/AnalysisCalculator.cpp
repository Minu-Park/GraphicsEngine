#include "AnalysisCalculator.h"
#include "MeasurementSnapshot.h"
#include "data/detail/GraphicsRasterCoverageReadout.h"
#include "data/GraphicsCpuHistogram.h"
#include "data/GraphicsCpuProcessing.h"
#include "data/detail/GraphicsAnalysisPixelReader.h"
#include "data/GraphicsCpuImageProfile.h"
#include "data/GraphicsCpuProjection.h"
#include "data/GraphicsCpuRangeProfile.h"
#include "data/detail/GraphicsHistogramReduction.h"
#include "data/detail/GraphicsLineSampling.h"
#include "data/detail/GraphicsProjectionSampling.h"
#include "data/GraphicsRangeReader.h"
#include "data/detail/GraphicsRectangleSampling.h"
#include "engine/analysis/HistogramBinPlanner.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

#include <QColor>
#include <QPoint>
#include <QRect>
#include <QRgbaFloat>
#include "engine/GraphicsImageScalar.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace
{
struct SampleChannel
{
    QString name;
    QColor color;
    int index = 0;
    enum class Kind
    {
        Component,
        Gray,
        Raw,
        Luma,
        ChromaBlue,
        ChromaRed,
        RedOrBlue
    } kind = Kind::Component;
    MeasurementFieldIdentity field;
    // Number type and bit count of the stored channel. They come from the
    // channel description, so mixed formats keep their own semantics.
    GraphicsSampleType type = GraphicsSampleType::Unsigned;
    int bits = 0;
};

struct StatisticsAccumulator : GraphicsCpu::detail::StatisticsAccumulator
{
    /** @brief Produces population statistics from the accumulated finite samples. */
    [[nodiscard]] AnalysisStatistics toStatistics(
        const QString& name,
        const MeasurementFieldIdentity& field = {}) const
    {
        AnalysisStatistics stats;
        stats.name = name;
        stats.field = field;
        stats.count = count;
        stats.total = total;
        if (count <= 0)
        {
            return stats;
        }

        stats.minimum = minimum;
        stats.maximum = maximum;
        stats.mean = static_cast<double>(mean);
        stats.stddev = standardDeviation();
        return stats;
    }
};

[[nodiscard]] AnalysisStatistics toAnalysisStatistics(
    const GraphicsCpu::SampleStatistics& samples, const QString& name,
    const MeasurementFieldIdentity& field)
{
    return {name, samples.count, samples.minimum, samples.maximum, samples.mean, samples.stddev, field, samples.total};
}

[[nodiscard]] GraphicsCpu::RectangleRoi rectangleRoi(const AnalysisRegion& region) noexcept
{
    return {region.center.x(), region.center.y(), region.width, region.height, region.angle};
}

/** @brief Visits rotated rectangle pixels with one rounding and inclusion rule. */
template <typename Callback>
void visitRectangleSamples(const AnalysisRegion& region, const int width, const int height, Callback&& callback)
{
    GraphicsCpu::detail::visitRectangleSamples(rectangleRoi(region), width, height,
        [&callback](int x, int y, int column, int row) { callback(QPoint(x, y), column, row); });
}

[[nodiscard]] GraphicsCpu::PixelLine pixelLine(const QLine& line) noexcept
{
    return {line.x1(), line.y1(), line.x2(), line.y2()};
}

/** @brief Collects the rounded source-pixel samples along a Line region. */
[[nodiscard]] QVector<QPoint> lineSamples(const QLine& sourceLine,
                                         const int width,
                                         const int height)
{
    QVector<QPoint> samples;
    const auto sampled = GraphicsCpu::detail::sampledLine(pixelLine(sourceLine), width, height);
    samples.reserve(sampled.count);
    GraphicsCpu::detail::visitLine(sampled, [&samples](int, int x, int y) {
        samples.push_back(QPoint(x, y));
    });
    return samples;
}

/** @brief Visits line or rotated-Rectangle samples without materializing a full-image list. */
template <typename Callback>
void visitAnalysisSamples(const AnalysisRegion& region,
                          const int width,
                          const int height,
                          Callback&& callback)
{
    if (region.shape == AnalysisRegionShape::Line)
    {
        for (const QPoint& point : lineSamples(region.line, width, height))
        {
            callback(point, 0, 0);
        }
        return;
    }

    visitRectangleSamples(region, width, height, std::forward<Callback>(callback));
}

/** @brief Returns whether the QImage storage contract is monochrome, independent of pixel content. */
[[nodiscard]] bool isMonoImage(const QImage& image)
{
    return image.pixelFormat().colorModel() == QPixelFormat::Grayscale
        || image.format() == QImage::Format_Mono
        || image.format() == QImage::Format_MonoLSB;
}

/** @brief Returns whether a QImage stores integer color components at 16 bits. */
[[nodiscard]] bool hasQImage16BitColorComponents(const QImage& image) noexcept
{
    return image.format() == QImage::Format_RGBX64
        || image.format() == QImage::Format_RGBA64
        || image.format() == QImage::Format_RGBA64_Premultiplied;
}

/** @brief Returns whether QImage color components are floating-point values. */
[[nodiscard]] bool hasQImageFloatColorComponents(const QImage& image) noexcept
{
    switch (image.format())
    {
    case QImage::Format_RGBX16FPx4:
    case QImage::Format_RGBA16FPx4:
    case QImage::Format_RGBA16FPx4_Premultiplied:
    case QImage::Format_RGBX32FPx4:
    case QImage::Format_RGBA32FPx4:
    case QImage::Format_RGBA32FPx4_Premultiplied:
        return true;
    default:
        return false;
    }
}

/** @brief Returns the component bit depth exposed by a QImage color format. */
[[nodiscard]] int qImageComponentBits(const QImage& image) noexcept
{
    if (image.format() == QImage::Format_Grayscale16
        || hasQImage16BitColorComponents(image)
        || image.format() == QImage::Format_RGBX16FPx4
        || image.format() == QImage::Format_RGBA16FPx4
        || image.format() == QImage::Format_RGBA16FPx4_Premultiplied)
    {
        return 16;
    }
    if (image.format() == QImage::Format_RGBX32FPx4
        || image.format() == QImage::Format_RGBA32FPx4
        || image.format() == QImage::Format_RGBA32FPx4_Premultiplied)
    {
        return 32;
    }
    return 8;
}

/** @brief Creates decoded measurement fields for the requested QImage color view. */
[[nodiscard]] QVector<SampleChannel> channelsForImage(const QImage& image, const ImageColorView& view)
{
    if (isMonoImage(image) || view.model == ColorLayerModel::Mono || view.model == ColorLayerModel::Grayscale)
    {
        return {{QStringLiteral("Gray"), QColor(40, 40, 40), 0, SampleChannel::Kind::Gray}};
    }
    if (view.model == ColorLayerModel::Alpha && image.hasAlphaChannel())
    {
        return {{QStringLiteral("A"), QColor(100, 100, 100), 3,
                 SampleChannel::Kind::Component}};
    }

    quint8 mask = view.mask == 0U ? 0x07U : view.mask;
    QVector<SampleChannel> channels;
    if ((mask & 0x01U) != 0U)
    {
        channels.push_back({QStringLiteral("R"), QColor(210, 55, 55), 0});
    }
    if ((mask & 0x02U) != 0U)
    {
        channels.push_back({QStringLiteral("G"), QColor(55, 150, 80), 1});
    }
    if ((mask & 0x04U) != 0U)
    {
        channels.push_back({QStringLiteral("B"), QColor(55, 95, 210), 2});
    }
    if ((mask & 0x08U) != 0U && image.hasAlphaChannel())
    {
        channels.push_back({QStringLiteral("A"), QColor(100, 100, 100), 3});
    }

    return channels.isEmpty() ? QVector<SampleChannel>{{QStringLiteral("Gray"), QColor(40, 40, 40), 0}} : channels;
}

[[nodiscard]] QString channelValueDisplayName(const SampleChannel& channel)
{
    if (channel.name == QStringLiteral("Gray"))
    {
        return QStringLiteral("Gray value");
    }
    if (channel.name == QStringLiteral("R"))
    {
        return QStringLiteral("Red value");
    }
    if (channel.name == QStringLiteral("G"))
    {
        return QStringLiteral("Green value");
    }
    if (channel.name == QStringLiteral("B"))
    {
        return QStringLiteral("Blue value");
    }
    if (channel.name == QStringLiteral("A"))
    {
        return QStringLiteral("Alpha value");
    }
    return QStringLiteral("%1 value").arg(channel.name);
}

struct NativeImageFormatInfo
{
    int componentBits = 0;
    int componentCount = 0;
    bool bgr = false;
    bool alpha = false;
    bool monochrome = false;
    bool bayer = false;
    bool biColor = false;
    bool ycbcr = false;
};

/** @brief Describes the component layout needed to read one native pixel format. */
[[nodiscard]] NativeImageFormatInfo nativeImageFormatInfo(
    const GraphicsImageReader& image) noexcept
{
    const GraphicsImageLayout& info = image.info;
    const bool channels = info.family == GraphicsImagePixelFamily::Channels;
    NativeImageFormatInfo layout;
    layout.componentBits = info.componentBits;
    layout.componentCount = info.componentCount;
    layout.bgr = info.bgr;
    layout.alpha = info.alpha;
    layout.monochrome = info.family == GraphicsImagePixelFamily::Mono
        || info.family == GraphicsImagePixelFamily::Binary || (channels && info.scalar);
    layout.biColor = info.biColor();
    layout.bayer = info.family == GraphicsImagePixelFamily::Bayer
        || (channels && info.cfa != GraphicsImageCfaPattern::None && !layout.biColor);
    layout.ycbcr = info.family == GraphicsImagePixelFamily::YCbCr422
        || (channels && image.find(GraphicsChannelRole::Luma)
            && image.find(GraphicsChannelRole::ChromaBlue) && image.find(GraphicsChannelRole::ChromaRed));
    return layout;
}

/** @brief Resolves the source component bit depth, including widened mono storage. */
[[nodiscard]] int nativeSampleBits(const GraphicsImageReader& image,
                                   const NativeImageFormatInfo& info) noexcept
{
    if ((info.monochrome || info.bayer || info.biColor)
        && image.info.type != GraphicsSampleType::Float
        && image.significantBits > 0U)
    {
        return image.significantBits;
    }
    return info.componentBits;
}

/** @brief Creates a descriptor for an exact native image component field. */
[[nodiscard]] MeasurementFieldDescriptor nativeImageField(
    const std::string& id,
    const std::string& displayName,
    const int bits,
    const MeasurementValueDomain domain = MeasurementValueDomain::Native)
{
    return {
        id,
        displayName,
        "",
        domain,
        MeasurementSampleKind::Pixel,
        static_cast<std::uint8_t>(std::clamp(bits, 0, 255))};
}

/** @brief Returns the content kind that the image resource reports, if any. */
[[nodiscard]] GraphicsContentKind reportedContent(const GraphicsImageReader& image) noexcept
{
    return image.handle ? image.handle.descriptor().capture.content : GraphicsContentKind::Unspecified;
}

/** @brief Returns the content that describes the only measured channel, also from its role. */
[[nodiscard]] GraphicsContentKind effectiveContent(const GraphicsImageReader& image) noexcept
{
    const auto reported = reportedContent(image);
    if (reported != GraphicsContentKind::Unspecified) return reported;
    if (image.channelCount() == 0U) return reported;
    switch (image.channel(0U).role)
    {
    case GraphicsChannelRole::Confidence: return GraphicsContentKind::Confidence;
    case GraphicsChannelRole::Intensity: return GraphicsContentKind::Intensity;
    default: return reported;
    }
}

/** @brief Describes a single measured channel whose content is not plain mono. */
struct ContentChannelIdentity
{
    const char* id = nullptr;
    const char* displayName = nullptr;
    QString name;
};

[[nodiscard]] std::optional<ContentChannelIdentity> contentChannelIdentity(const GraphicsContentKind content)
{
    switch (content)
    {
    case GraphicsContentKind::Confidence: return ContentChannelIdentity{"image.confidence", "Confidence", QStringLiteral("Confidence")};
    case GraphicsContentKind::Intensity: return ContentChannelIdentity{"image.intensity", "Intensity", QStringLiteral("Intensity")};
    case GraphicsContentKind::DisparityError:
        return ContentChannelIdentity{"image.disparity-error", "Disparity error code", QStringLiteral("Disparity error code")};
    case GraphicsContentKind::Disparity:
        return ContentChannelIdentity{"image.disparity", "Disparity code", QStringLiteral("Disparity code")};
    case GraphicsContentKind::Range:
        return ContentChannelIdentity{"image.range", "Range code", QStringLiteral("Range code")};
    default: return std::nullopt;
    }
}

/** @brief Creates one native channel from the descriptor of the channel that holds it. */
[[nodiscard]] SampleChannel nativeChannel(
    const GraphicsImageReader& image,
    const std::size_t descriptor,
    const int index,
    const SampleChannel::Kind kind,
    const std::string& id,
    const std::string& displayName,
    const QString& name,
    const QColor& color,
    const int bitsOverride = 0)
{
    const GraphicsImageChannel channel = descriptor < image.channelCount()
        ? image.channel(descriptor) : GraphicsImageChannel{};
    const int bits = bitsOverride > 0 ? bitsOverride : static_cast<int>(channel.bits);
    SampleChannel result{name, color, index, kind, nativeImageField(id, displayName, bits)};
    result.type = result.field.numberType = channel.type;
    result.bits = bits;
    return result;
}

/** @brief Creates measurable channels for a native image without display conversion. */
[[nodiscard]] QVector<SampleChannel> channelsForNativeImage(
    const GraphicsImageReader& image,
    const ImageColorView& view)
{
    const NativeImageFormatInfo info = nativeImageFormatInfo(image);
    const int bits = nativeSampleBits(image, info);
    if (info.componentBits <= 0 || image.channelCount() == 0U)
    {
        return {};
    }
    const auto descriptorFor = [&image](const GraphicsChannelRole role, const std::size_t fallback) {
        return image.find(role).value_or(fallback);
    };

    if (info.ycbcr)
    {
        const quint8 mask = view.mask == 0U ? 0x07U : view.mask;
        QVector<SampleChannel> channels;
        if ((mask & 0x01U) != 0U)
        {
            channels.push_back(nativeChannel(image, descriptorFor(GraphicsChannelRole::Luma, 0U), 0,
                SampleChannel::Kind::Luma, "image.y", "Luma Y", QStringLiteral("Y"), QColor(80, 80, 80)));
        }
        if ((mask & 0x02U) != 0U)
        {
            channels.push_back(nativeChannel(image, descriptorFor(GraphicsChannelRole::ChromaBlue, 1U), 0,
                SampleChannel::Kind::ChromaBlue, "image.cb", "Chroma Cb", QStringLiteral("Cb"), QColor(55, 95, 210)));
        }
        if ((mask & 0x04U) != 0U)
        {
            channels.push_back(nativeChannel(image, descriptorFor(GraphicsChannelRole::ChromaRed, 2U), 0,
                SampleChannel::Kind::ChromaRed, "image.cr", "Chroma Cr", QStringLiteral("Cr"), QColor(210, 55, 55)));
        }
        return channels;
    }

    if (info.monochrome)
    {
        const auto identity = contentChannelIdentity(effectiveContent(image));
        if (identity)
        {
            return {nativeChannel(image, 0U, 0, SampleChannel::Kind::Raw,
                identity->id, identity->displayName, identity->name, QColor(40, 40, 40), bits)};
        }
        if (image.channel(0U).role == GraphicsChannelRole::Luma)
            return {nativeChannel(image, 0U, 0, SampleChannel::Kind::Raw,
                "image.y", "Luma Y", QStringLiteral("Y"), QColor(80, 80, 80), bits)};
        const QString displayName = image.info.family == GraphicsImagePixelFamily::Binary
            ? QStringLiteral("Binary value")
            : QStringLiteral("Gray value");
        return {nativeChannel(image, 0U, 0, SampleChannel::Kind::Raw,
            "image.gray", displayName.toStdString(), QStringLiteral("Gray"), QColor(40, 40, 40), bits)};
    }

    if (info.bayer)
    {
        return {nativeChannel(image, 0U, 0, SampleChannel::Kind::Raw,
            "image.bayer", "Bayer value", QStringLiteral("Raw"), QColor(40, 40, 40), bits)};
    }

    if (info.biColor)
    {
        // Each pixel stores green, and red or blue in turn along the row.
        return {nativeChannel(image, descriptorFor(GraphicsChannelRole::Green, 0U), 1,
                    SampleChannel::Kind::Component, "image.g", "Green value",
                    QStringLiteral("G"), QColor(55, 150, 80), bits),
                nativeChannel(image, descriptorFor(GraphicsChannelRole::Mosaic,
                    descriptorFor(GraphicsChannelRole::Red, 1U)), 0,
                    SampleChannel::Kind::RedOrBlue, "image.rb", "Red or blue value",
                    QStringLiteral("R/B"), QColor(150, 60, 150), bits)};
    }

    if (view.model == ColorLayerModel::Mono
        || view.model == ColorLayerModel::Grayscale)
    {
        SampleChannel gray = nativeChannel(image, 0U, -1, SampleChannel::Kind::Gray,
            "image.gray", "Gray value", QStringLiteral("Gray"), QColor(40, 40, 40), bits);
        gray.field.domain = MeasurementValueDomain::Derived;
        return {gray};
    }

    if (view.model == ColorLayerModel::Alpha && info.alpha)
    {
        return {nativeChannel(image, descriptorFor(GraphicsChannelRole::Alpha, 3U), 3,
            SampleChannel::Kind::Component, "image.a", "Alpha value",
            QStringLiteral("A"), QColor(100, 100, 100), bits)};
    }

    const quint8 mask = view.mask == 0U ? 0x07U : view.mask;
    QVector<SampleChannel> channels;
    const auto addComponent = [&](const std::size_t descriptor,
                                  const QString& name,
                                  const QColor& color,
                                  const int index)
    {
        channels.push_back(nativeChannel(image, descriptor, index,
            SampleChannel::Kind::Component,
            std::string("image.") + name.toLower().toStdString(),
            channelValueDisplayName({name, color, index}).toStdString(),
            name, color));
    };
    if ((mask & 0x01U) != 0U)
    {
        addComponent(descriptorFor(GraphicsChannelRole::Red, 0U),
                     QStringLiteral("R"), QColor(210, 55, 55), 0);
    }
    if ((mask & 0x02U) != 0U)
    {
        addComponent(descriptorFor(GraphicsChannelRole::Green, 1U),
                     QStringLiteral("G"), QColor(55, 150, 80), 1);
    }
    if ((mask & 0x04U) != 0U)
    {
        addComponent(descriptorFor(GraphicsChannelRole::Blue, 2U),
                     QStringLiteral("B"), QColor(55, 95, 210), 2);
    }
    if ((mask & 0x08U) != 0U && info.alpha)
    {
        addComponent(descriptorFor(GraphicsChannelRole::Alpha, 3U),
                     QStringLiteral("A"), QColor(100, 100, 100), 3);
    }
    return channels;
}

/** @brief Creates a field descriptor for a decoded QImage channel. */
[[nodiscard]] MeasurementFieldDescriptor imageChannelField(const QImage& image,
                                                            const SampleChannel& channel)
{
    MeasurementFieldDescriptor field;
    field.id = std::string("image.") + channel.name.toLower().toStdString();
    field.displayName = channelValueDisplayName(channel).toStdString();
    field.domain = MeasurementValueDomain::Decoded;
    field.sampleKind = MeasurementSampleKind::Pixel;
    // Gray from 8-bit RGB stays at 8 bits; float and 16-bit color components
    // keep their component precision.
    field.bitsPerSample = static_cast<std::uint8_t>(
        channel.kind == SampleChannel::Kind::Gray && !isMonoImage(image)
                && !hasQImageFloatColorComponents(image)
                && !hasQImage16BitColorComponents(image)
            ? 8
            : qImageComponentBits(image));
    return field;
}

[[nodiscard]] MeasurementFieldDescriptor imagePathField()
{
    return {
        "image.path-distance",
        "Distance from start",
        "px",
        MeasurementValueDomain::Derived,
        MeasurementSampleKind::Pixel,
        0};
}

[[nodiscard]] MeasurementFieldDescriptor imageRoiAxisField(const bool horizontal)
{
    return {
        horizontal ? "image.roi-width-position" : "image.roi-height-position",
        horizontal ? "Position along ROI width" : "Position along ROI height",
        "px",
        MeasurementValueDomain::Derived,
        MeasurementSampleKind::Pixel,
        0};
}

[[nodiscard]] MeasurementFieldIdentity rangeFieldDescriptor(const GraphicsRangeHandle& range,
                                                               const RangeFrameChannel& channel,
                                                               const GraphicsLengthUnit outputUnit)
{
    MeasurementFieldIdentity field = rangeFrameDescriptor(range, channel);
    if (channel == RangeFrameChannel::Range)
    {
        // Without a unit the values are what the producer says that they are, for example stored codes.
        if (outputUnit != GraphicsLengthUnit::Unspecified) field.domain = MeasurementValueDomain::Calibrated;
        field.unitSymbol = graphicsLengthUnitSymbol(outputUnit);
    }
    return field;
}

[[nodiscard]] MeasurementFieldDescriptor rangePathField(const bool physical,
                                                         const GraphicsLengthUnit outputUnit)
{
    return {
        "range.path-distance",
        "Distance from start",
        physical ? graphicsLengthUnitSymbol(outputUnit) : "px",
        physical ? MeasurementValueDomain::Calibrated : MeasurementValueDomain::Derived,
        MeasurementSampleKind::GridSample,
        0};
}

[[nodiscard]] MeasurementFieldDescriptor rangeRoiAxisField(const bool horizontal,
                                                            const bool physical,
                                                            const GraphicsLengthUnit outputUnit)
{
    return {
        horizontal ? "range.roi-width-position" : "range.roi-height-position",
        horizontal ? "Position along ROI width" : "Position along ROI height",
        physical ? graphicsLengthUnitSymbol(outputUnit) : "px",
        physical ? MeasurementValueDomain::Calibrated : MeasurementValueDomain::Derived,
        MeasurementSampleKind::GridSample,
        0};
}

[[nodiscard]] MeasurementFieldIdentity meanField(
    const MeasurementFieldIdentity& sourceField)
{
    MeasurementFieldIdentity field = sourceField;
    field.id = std::string("analysis.mean.") + sourceField.id;
    field.displayName = std::string("Mean ") + sourceField.displayName;
    field.domain = MeasurementValueDomain::Derived;
    field.sampleKind = MeasurementSampleKind::Scalar;
    return field;
}

[[nodiscard]] MeasurementFieldDescriptor histogramCountField(const bool pixelSamples)
{
    return {
        pixelSamples ? "histogram.pixel-count" : "histogram.sample-count",
        pixelSamples ? "Pixel count" : "Sample count",
        "",
        MeasurementValueDomain::Derived,
        MeasurementSampleKind::Scalar,
        0};
}

[[nodiscard]] QVector<double> cumulativePixelDistances(const QVector<QPoint>& samples)
{
    QVector<double> distances;
    distances.reserve(samples.size());
    GraphicsCpu::detail::PixelPathDistance distance;
    for (qsizetype i = 0; i < samples.size(); ++i)
        distances.push_back(distance.append(static_cast<int>(i), samples[i].x(), samples[i].y()));
    return distances;
}

/**
 * @brief Returns analysis Gray using BT.601 luma at the source component scale.
 *
 * @details Decoded 8-bit, decoded float, and native images use the same
 *          weights; each source keeps its own component scale (0-255, 0-1,
 *          or 0-65535) so the value stays at source precision.
 */
using GraphicsCpu::detail::bt601Luma;

[[nodiscard]] double monoValueAt(const QImage& image, const int x, const int y)
{
    if (image.format() == QImage::Format_Grayscale16)
    {
        const auto* line = reinterpret_cast<const quint16*>(image.constScanLine(y));
        return static_cast<double>(line[x]);
    }

    if (hasQImage16BitColorComponents(image))
    {
        const QRgba64 color = image.pixelColor(x, y).rgba64();
        return bt601Luma(color.red(), color.green(), color.blue());
    }

    const QRgb pixel = image.pixel(x, y);
    return bt601Luma(qRed(pixel), qGreen(pixel), qBlue(pixel));
}

/**
 * @brief Reads the stored straight-alpha components of a float QImage pixel.
 *
 * @details QImage::pixelColor() stores float colors in a QColor, which keeps
 *          16-bit fixed point inside [0, 1] and half floats outside it, so
 *          values above 65504 become infinite. Reading the scanline keeps the
 *          stored value; premultiplied formats are unpremultiplied exactly as
 *          pixelColor() does.
 */
[[nodiscard]] std::array<float, 4> floatComponentsAt(const QImage& image, const int x, const int y) noexcept
{
    const uchar* const line = image.constScanLine(y);
    switch (image.format())
    {
    case QImage::Format_RGBX32FPx4:
    case QImage::Format_RGBA32FPx4:
    case QImage::Format_RGBA32FPx4_Premultiplied:
    {
        QRgbaFloat32 pixel = reinterpret_cast<const QRgbaFloat32*>(line)[x];
        if (image.format() == QImage::Format_RGBA32FPx4_Premultiplied)
        {
            pixel = pixel.unpremultiplied();
        }
        return {pixel.red(), pixel.green(), pixel.blue(), pixel.alpha()};
    }
    default:
    {
        QRgbaFloat16 pixel = reinterpret_cast<const QRgbaFloat16*>(line)[x];
        if (image.format() == QImage::Format_RGBA16FPx4_Premultiplied)
        {
            pixel = pixel.unpremultiplied();
        }
        return {static_cast<float>(pixel.red()), static_cast<float>(pixel.green()),
                static_cast<float>(pixel.blue()), static_cast<float>(pixel.alpha())};
    }
    }
}

[[nodiscard]] double valueAt(const QImage& image,
                             const int x,
                             const int y,
                             const SampleChannel& channel)
{
    if (hasQImageFloatColorComponents(image))
    {
        const std::array<float, 4> components = floatComponentsAt(image, x, y);
        if (channel.name == QStringLiteral("Gray"))
        {
            return bt601Luma(components[0], components[1], components[2]);
        }
        return channel.index >= 0 && channel.index < 4
            ? static_cast<double>(components[static_cast<std::size_t>(channel.index)])
            : std::numeric_limits<double>::quiet_NaN();
    }

    if (isMonoImage(image) || channel.name == QStringLiteral("Gray"))
    {
        return monoValueAt(image, x, y);
    }

    const QColor color = image.pixelColor(x, y);
    const bool highBitInteger = hasQImage16BitColorComponents(image);
    const QRgba64 rgba64 = color.rgba64();
    switch (channel.index)
    {
    case 0:
        return highBitInteger ? rgba64.red() : color.red();
    case 1:
        return highBitInteger ? rgba64.green() : color.green();
    case 2:
        return highBitInteger ? rgba64.blue() : color.blue();
    case 3:
        return highBitInteger ? rgba64.alpha() : color.alpha();
    default:
        return monoValueAt(image, x, y);
    }
}

[[nodiscard]] std::optional<GraphicsCpu::AnalysisPixelChannel> nativeChannel(const SampleChannel& channel) noexcept
{
    using Pixel = GraphicsCpu::AnalysisPixelChannel;
    switch (channel.kind) {
    case SampleChannel::Kind::Raw: return Pixel::Raw;
    case SampleChannel::Kind::Gray:
    case SampleChannel::Kind::Luma: return Pixel::Luma;
    case SampleChannel::Kind::ChromaBlue: return Pixel::ChromaBlue;
    case SampleChannel::Kind::ChromaRed: return Pixel::ChromaRed;
    case SampleChannel::Kind::RedOrBlue: return Pixel::RedOrBlue;
    case SampleChannel::Kind::Component:
        switch (channel.index) {
        case 0: return Pixel::Red;
        case 1: return Pixel::Green;
        case 2: return Pixel::Blue;
        case 3: return Pixel::Alpha;
        default: return std::nullopt;
        }
    }
    return std::nullopt;
}

/** @brief Returns the representable histogram range for a decoded image field. */
[[nodiscard]] std::pair<double, double> fixedHistogramRange(const QImage& image, const SampleChannel& channel)
{
    if (isMonoImage(image) || channel.name == QStringLiteral("Gray"))
    {
        if (image.format() == QImage::Format_Grayscale16
            || hasQImage16BitColorComponents(image))
        {
            return std::pair<double, double>(0.0, 65535.0);
        }

        if (hasQImageFloatColorComponents(image))
        {
            return std::pair<double, double>(0.0, 1.0);
        }

        return std::pair<double, double>(0.0, 255.0);
    }

    if (hasQImage16BitColorComponents(image))
    {
        return std::pair<double, double>(0.0, 65535.0);
    }

    if (hasQImageFloatColorComponents(image))
    {
        return std::pair<double, double>(0.0, 1.0);
    }

    return std::pair<double, double>(0.0, 255.0);
}

struct ImageAnalysisSource
{
    std::variant<QImage, GraphicsImageReader> payload;
    QVector<SampleChannel> channels;
    std::optional<GraphicsRasterCoverageView> coverage;

    /** @brief Reports whether this source has a valid payload and measurable channels. */
    [[nodiscard]] bool isValid() const noexcept
    {
        if (channels.isEmpty())
        {
            return false;
        }
        if (const auto* image = std::get_if<QImage>(&payload))
        {
            return !image->isNull();
        }
        return std::get<GraphicsImageReader>(payload).isValid();
    }

    /** @brief Returns the source width in pixels. */
    [[nodiscard]] int width() const noexcept
    {
        if (const auto* image = std::get_if<QImage>(&payload))
        {
            return image->width();
        }
        return std::get<GraphicsImageReader>(payload).width;
    }

    /** @brief Returns the source height in pixels. */
    [[nodiscard]] int height() const noexcept
    {
        if (const auto* image = std::get_if<QImage>(&payload))
        {
            return image->height();
        }
        return std::get<GraphicsImageReader>(payload).height;
    }

    // Line and ROI visitors supply in-bounds coordinates. Bind the native
    // layout and channel once per series, not at each visited pixel.
    [[nodiscard]] auto pixelReader(const SampleChannel& channel) const noexcept
    {
        const auto* decoded = std::get_if<QImage>(&payload);
        GraphicsCpu::detail::AnalysisPixelReader native;
        if (!decoded) {
            if (const auto sample = nativeChannel(channel))
                native = GraphicsCpu::detail::AnalysisPixelReader(std::get<GraphicsImageReader>(payload), *sample);
        }
        return [decoded, native, &channel, coverage = coverage](int x, int y) {
            const double value = decoded ? ::valueAt(*decoded, x, y, channel) : native.sampleInBounds(x, y);
            if (!coverage) return value;
            const auto result = graphicsRasterScalarReadout(coverage,
                static_cast<std::uint64_t>(x), static_cast<std::uint64_t>(y),
                std::isfinite(value) ? std::optional<double>(value) : std::nullopt);
            return result.measuredValue.value_or(std::numeric_limits<double>::quiet_NaN());
        };
    }

    /** @brief Reports whether the values of one channel are floating-point numbers. */
    [[nodiscard]] bool hasFloatChannel(const SampleChannel& channel) const noexcept
    {
        if (const auto* image = std::get_if<QImage>(&payload))
        {
            return hasQImageFloatColorComponents(*image);
        }
        return channel.type == GraphicsSampleType::Float;
    }

    /** @brief Returns the exact representable range used to construct histogram bins. */
    [[nodiscard]] std::pair<double, double> histogramRange(
        const SampleChannel& channel) const noexcept
    {
        if (const auto* image = std::get_if<QImage>(&payload))
        {
            return fixedHistogramRange(*image, channel);
        }

        const int bits = channel.bits > 0 ? channel.bits : static_cast<int>(std::get<GraphicsImageReader>(payload).info.componentBits);
        if (channel.type == GraphicsSampleType::Float) return {0.0,1.0};
        if (channel.type == GraphicsSampleType::Signed)
        {
            if (bits > 0 && bits <= 63)
            {
                const double half = std::ldexp(1.0, bits - 1);
                return {-half, half - 1.0};
            }
            if (bits == 64)
            {
                const double half = std::ldexp(1.0, 63);
                return {-half, half};
            }
            return {0.0, 0.0};
        }
        return {0.0, bits > 0 ? std::ldexp(1.0, bits) - 1.0 : 0.0};
    }
};

/** @brief Returns whether one image channel carries integral source codes. */
[[nodiscard]] bool isIntegerImageChannel(const ImageAnalysisSource& source,
                                         const SampleChannel& channel) noexcept
{
    if (channel.field.bitsPerSample == 0U
        || channel.field.sampleKind != MeasurementSampleKind::Pixel
        || (channel.field.domain != MeasurementValueDomain::Native
            && channel.field.domain != MeasurementValueDomain::Decoded))
    {
        return false;
    }

    // Derived Gray retains unrounded BT.601 luma, so it is not one-to-one
    // source-code bins. Only an integral monochrome source keeps exact bins.
    if (channel.kind == SampleChannel::Kind::Gray)
    {
        const auto* image = std::get_if<QImage>(&source.payload);
        return image != nullptr && isMonoImage(*image)
            && !hasQImageFloatColorComponents(*image);
    }
    return !source.hasFloatChannel(channel);
}

/** @brief Returns a dense exact code count when the representable domain is bounded. */
[[nodiscard]] int discreteImageBinCount(const MeasurementFieldDescriptor& field) noexcept
{
    if (field.bitsPerSample == 0U || field.bitsPerSample > 16U)
    {
        return 0;
    }
    return 1 << field.bitsPerSample;
}

/** @brief Describes the aggregate axis used when multiple image channels are plotted. */
[[nodiscard]] MeasurementFieldIdentity imageAggregateField(
    const ImageAnalysisSource& source)
{
    if (source.channels.size() == 1)
    {
        return source.channels.front().field;
    }

    int bits = 0;
    if (const auto* image = std::get_if<QImage>(&source.payload))
    {
        bits = qImageComponentBits(*image);
    }
    else
    {
        // The axis of several channels is only labelled; each series keeps
        // the bits and type of its own channel.
        for (const SampleChannel& channel : source.channels)
            bits = std::max(bits, channel.bits);
    }
    return nativeImageField(
        "image.component-value", "Component value", bits, MeasurementValueDomain::Derived);
}

/** @brief Wraps a decoded image and attaches its selected channel descriptors. */
[[nodiscard]] ImageAnalysisSource makeImageAnalysisSource(
    const QImage& image,
    const ImageColorView& view)
{
    ImageAnalysisSource source;
    source.payload = image;
    source.channels = channelsForImage(image, view);
    for (SampleChannel& channel : source.channels)
    {
        channel.field = imageChannelField(image, channel);
        channel.bits = channel.field.bitsPerSample;
        channel.type = channel.field.numberType = hasQImageFloatColorComponents(image)
            ? GraphicsSampleType::Float : GraphicsSampleType::Unsigned;
    }
    return source;
}

/** @brief Wraps a native payload, decoding only compressed JPEG input when required. */
[[nodiscard]] ImageAnalysisSource makeImageAnalysisSource(
    const GraphicsImageReader& image,
    const ImageColorView& view)
{
    if (image.info.family == GraphicsImagePixelFamily::Jpeg
        && image.data() != nullptr
        && image.size() != 0
        && image.size() <= static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        const QImage decoded = QImage::fromData(
            reinterpret_cast<const uchar*>(image.data()),
            static_cast<int>(image.size()),
            "JPEG");
        if (!decoded.isNull())
        {
            return makeImageAnalysisSource(decoded, view);
        }
    }

    ImageAnalysisSource source;
    source.payload = image;
    source.channels = channelsForNativeImage(image, view);
    return source;
}

void appendStatisticsFromValues(AnalysisDataset& data,
                                const QString& name,
                                const MeasurementFieldIdentity& field,
                                const QVector<double>& values)
{
    if (values.isEmpty())
    {
        return;
    }

    StatisticsAccumulator accumulator;
    for (const double value : values)
    {
        accumulator.add(value);
    }

    data.statistics.push_back(accumulator.toStatistics(name, field));
}

void appendStatistics(AnalysisDataset& data, const AnalysisSeries& series)
{
    appendStatisticsFromValues(data, series.name, series.field, series.y);
}

[[nodiscard]] AnalysisDataset buildLineProfile(const ImageAnalysisSource& source,
                                            const AnalysisRequest& request)
{
    AnalysisDataset data;
    data.mode = AnalysisMode::LineProfile;
    data.title = QStringLiteral("Line Profile");
    data.region = request.region;

    const int width = source.width(), height = source.height();
    if (width <= 0 || height <= 0)
    {
        return data;
    }
    const auto requested = pixelLine(request.region.line);
    const auto line = GraphicsCpu::detail::profileLine(requested, width, height).reported;
    data.region.line = QLine(line.x1, line.y1, line.x2, line.y2);

    const QVector<SampleChannel>& channels = source.channels;
    data.xField = imagePathField();
    data.xLabel = QString::fromStdString(data.xField.displayName);
    if (channels.size() == 1)
    {
        data.yField = channels.front().field;
    }
    else
    {
        data.yField = imageAggregateField(source);
    }
    data.yLabel = QString::fromStdString(data.yField.displayName);
    if (const auto* image = std::get_if<GraphicsImageReader>(&source.payload);
        !source.coverage && image && graphicsImageHasScalar(image->info) && channels.size() == 1
        && channels.front().kind == SampleChannel::Kind::Raw)
    {
        if (const auto profile = GraphicsCpu::profileImageLine(*image, requested))
        {
            const auto& channel = channels.front();
            AnalysisSeries series;
            series.name = channel.name;
            series.color = channel.color;
            series.field = channel.field;
            series.x = QVector<double>(profile->distance.begin(), profile->distance.end());
            series.y = QVector<double>(profile->values.begin(), profile->values.end());
            data.statistics.push_back(toAnalysisStatistics(profile->statistics, series.name, series.field));
            data.series.push_back(std::move(series));
            return data;
        }
    }
    const auto samples = lineSamples(data.region.line, width, height);
    const QVector<double> pathDistances = cumulativePixelDistances(samples);
    for (const SampleChannel& channel : channels)
    {
        AnalysisSeries series;
        series.name = channel.name;
        series.color = channel.color;
        series.field = channel.field;
        series.x.reserve(samples.size());
        series.y.reserve(samples.size());
        const auto readPixel = source.pixelReader(channel);

        for (int index = 0; index < samples.size(); ++index)
        {
            const QPoint& point = samples[index];
            series.x.push_back(pathDistances[index]);
            series.y.push_back(readPixel(point.x(), point.y()));
        }

        appendStatistics(data, series);
        data.series.push_back(series);
    }

    return data;
}

[[nodiscard]] AnalysisDataset buildLineProfile(const GraphicsRangeHandle& frameHandle,
                                         const RangeFrameChannel& channel,
                                         const AnalysisRequest& request,
                                         const GraphicsLengthUnit outputUnit)
{
    const RangeFrame& frame = *frameHandle;
    AnalysisDataset data;
    data.mode = AnalysisMode::LineProfile;
    data.title = QStringLiteral("Line Profile");
    const MeasurementFieldIdentity sourceField = rangeFieldDescriptor(frameHandle, channel, outputUnit);
    data.yField = sourceField;
    data.yLabel = QString::fromStdString(sourceField.displayName);
    if (channel == RangeFrameChannel::Range)
    {
        data.yUnit = outputUnit;
        data.statisticsUnit = outputUnit;
    }
    data.region = request.region;

    const auto& line = request.region.line;
    const auto profile = GraphicsCpu::profileRangeLine(GraphicsRangeReader(frameHandle), channel, outputUnit,
        {line.x1(), line.y1(), line.x2(), line.y2()});
    if (!profile)
    {
        return data;
    }

    data.xField = rangePathField(profile->distanceUnit.has_value(), outputUnit);
    data.xLabel = QString::fromStdString(data.xField.displayName);
    data.xUnit = profile->distanceUnit;
    if (profile->endpoints)
    {
        const auto& ends = *profile->endpoints;
        data.lineCoordinateUnit = profile->distanceUnit;
        data.lineStartCoordinate = QPointF(ends.x1, ends.y1);
        data.lineEndCoordinate = QPointF(ends.x2, ends.y2);
    }

    const auto& reported = profile->line;
    data.region.line = QLine(reported.x1, reported.y1, reported.x2, reported.y2);
    AnalysisSeries series;
    series.name = data.yLabel;
    series.color = QColor(40, 40, 40);
    series.field = sourceField;
    series.x = QVector<double>(profile->distance.begin(), profile->distance.end());
    series.y = QVector<double>(profile->values.begin(), profile->values.end());
    data.statistics.push_back(toAnalysisStatistics(profile->statistics, series.name, sourceField));
    data.series.push_back(std::move(series));
    return data;
}

void appendHistogramSeries(AnalysisDataset& data, AnalysisSeries&& series)
{
    if (data.hasXRange)
    {
        data.minX = std::min(data.minX, series.binEdges.front());
        data.maxX = std::max(data.maxX, series.binEdges.back());
    }
    else
    {
        data.minX = series.binEdges.front();
        data.maxX = series.binEdges.back();
        data.hasXRange = true;
    }
    data.series.push_back(std::move(series));
}

void appendCpuHistogram(AnalysisDataset& data, const GraphicsCpu::HistogramAnalysis& result,
                        const QString& name, const QColor& color, const MeasurementFieldIdentity& field,
                        bool integralSourceValues)
{
    if (result.statistics.total == 0) return;
    data.statistics.push_back(toAnalysisStatistics(result.statistics, name, field));
    if (!result.plan.valid) return;
    AnalysisSeries series;
    series.name = name;
    series.color = color;
    series.field = field;
    initializeHistogramSeries(result.plan, series);
    series.hasIntegralSourceValues = integralSourceValues;
    for (int bin = 0; bin < result.plan.bins; ++bin)
    {
        series.binCounts[bin] = result.binCounts[static_cast<std::size_t>(bin)];
        series.y[bin] = static_cast<double>(series.binCounts[bin]);
    }
    appendHistogramSeries(data, std::move(series));
}

template <typename Visit>
void appendSampledHistogram(AnalysisDataset& data, const HistogramBinPlanInput& input,
                            const QString& name, const QColor& color, const MeasurementFieldIdentity& field,
                            const Visit& visit)
{
    AnalysisSeries series;
    const auto reduced = GraphicsCpu::detail::reduceHistogram(input, visit, [&](const HistogramBinPlan& plan) {
        series.name = name;
        series.color = color;
        series.field = field;
        series.hasIntegralSourceValues = input.integralCodes;
        initializeHistogramSeries(plan, series);
        return series.binCounts.data();
    });
    if (!reduced || reduced.value().statistics.total == 0) return;
    const auto& histogram = reduced.value();
    data.statistics.push_back(toAnalysisStatistics(histogram.statistics, name, field));
    if (!histogram.plan.valid) return;
    for (int bin = 0; bin < histogram.plan.bins; ++bin)
    {
        series.y[bin] = static_cast<double>(series.binCounts[bin]);
    }
    appendHistogramSeries(data, std::move(series));
}

[[nodiscard]] AnalysisDataset buildHistogram(const ImageAnalysisSource& source,
                                          const AnalysisRequest& request)
{
    AnalysisDataset data;
    data.mode = request.mode;
    data.title = QStringLiteral("Histogram");
    data.region = request.region;

    const QVector<SampleChannel>& channels = source.channels;
    data.xField = imageAggregateField(source);
    data.yField = histogramCountField(true);
    data.xLabel = QString::fromStdString(data.xField.displayName);
    data.yLabel = QString::fromStdString(data.yField.displayName);
    for (const SampleChannel& channel : channels)
    {
        const std::pair<double, double> fixedRange = source.histogramRange(channel);
        const double minimum = fixedRange.first;
        const double rangeMaximum = fixedRange.second;
        if (!std::isfinite(minimum) || !std::isfinite(rangeMaximum)
            || rangeMaximum < minimum)
        {
            continue;
        }

        const bool integerChannel = isIntegerImageChannel(source, channel);
        const int denseExactBinCount = integerChannel ? discreteImageBinCount(channel.field) : 0;
        const bool wideIntegerChannel = integerChannel && denseExactBinCount == 0;
        // Float components may lie outside the declared [0, 1] domain (D6).
        const bool floatChannel = !integerChannel && source.hasFloatChannel(channel);
        HistogramBinPlanInput planInput;
        planInput.rules = HistogramBinRules::ImageChannel;
        planInput.domain = floatChannel
            ? HistogramDomainRule::DeclaredUnlessObservedOutside
            : (wideIntegerChannel ? HistogramDomainRule::ObservedCodes
                                  : HistogramDomainRule::Declared);
        planInput.declaredMinimum = minimum;
        planInput.declaredMaximum = rangeMaximum;
        planInput.integralCodes = integerChannel;
        planInput.denseExactBinCount = denseExactBinCount;
        planInput.mode = request.histogramBinMode;
        planInput.requestedBins = request.bins;
        planInput.requestedWidth = request.histogramBinWidth;

        if (!source.coverage && request.region.shape == AnalysisRegionShape::Rectangle
            && channel.kind == SampleChannel::Kind::Raw)
        {
            if (const auto* image = std::get_if<GraphicsImageReader>(&source.payload);
                image && graphicsImageHasScalar(image->info))
            {
                const auto result = GraphicsCpu::histogramRectangle(*image, rectangleRoi(request.region), planInput);
                if (result) appendCpuHistogram(data, result.value(), channel.name, channel.color, channel.field, integerChannel);
                continue;
            }
        }

        const auto readPixel = source.pixelReader(channel);
        appendSampledHistogram(data, planInput, channel.name, channel.color, channel.field, [&](const auto& add) {
            visitAnalysisSamples(request.region, source.width(), source.height(), [&](const QPoint& point, int, int) {
                add(readPixel(point.x(), point.y()));
            });
        });
    }

    return data;
}

[[nodiscard]] AnalysisDataset buildHistogram(const GraphicsRangeHandle& frameHandle,
                                          const RangeFrameChannel& channel,
                                          const AnalysisRequest& request,
                                          const GraphicsLengthUnit outputUnit)
{
    const RangeFrame& frame = *frameHandle;
    AnalysisDataset data;
    data.mode = request.mode;
    data.title = QStringLiteral("Histogram");
    const MeasurementFieldIdentity sourceField = rangeFieldDescriptor(frameHandle, channel, outputUnit);
    data.xField = sourceField;
    data.xLabel = QString::fromStdString(sourceField.displayName);
    if (channel == RangeFrameChannel::Range)
    {
        data.xUnit = outputUnit;
        data.statisticsUnit = outputUnit;
    }
    data.yField = histogramCountField(false);
    data.yLabel = QString::fromStdString(data.yField.displayName);
    data.region = request.region;

    const bool customWidth = request.histogramBinMode == HistogramBinMode::Width
        && std::isfinite(request.histogramBinWidth)
        && request.histogramBinWidth > 0.0;
    double width = request.histogramBinWidth;
    if (customWidth && request.histogramBinUnit.has_value()
        && *request.histogramBinUnit != outputUnit)
    {
        width = convertGraphicsLength(width, *request.histogramBinUnit, outputUnit);
    }

    const GraphicsRangeReader range(frameHandle);
    if (request.region.shape == AnalysisRegionShape::Rectangle)
    {
        const auto result = GraphicsCpu::histogramRectangle(range, channel, outputUnit, rectangleRoi(request.region),
            request.histogramBinMode, request.bins, width);
        if (result) appendCpuHistogram(data, result.value(), QString::fromStdString(sourceField.displayName),
            QColor(40, 40, 40), sourceField, false);
        return data;
    }

    HistogramBinPlanInput planInput;
    planInput.rules = HistogramBinRules::RangeField;
    planInput.domain = HistogramDomainRule::ObservedValues;
    planInput.mode = request.histogramBinMode;
    planInput.requestedBins = request.bins;
    planInput.requestedWidth = width;
    appendSampledHistogram(data, planInput, data.xLabel, QColor(40, 40, 40),
        sourceField, [&](const auto& add) {
            visitAnalysisSamples(request.region, frame.width, frame.height, [&](const QPoint& point, int, int) {
                add(range.value(channel, point.x(), point.y(), outputUnit).value_or(
                    std::numeric_limits<double>::quiet_NaN()));
            });
        });
    return data;
}

void appendProjectionAxis(AnalysisDataset& data, const GraphicsCpu::ProjectionAxis& axis,
                          const QString& name, const QColor& color, const MeasurementFieldIdentity& field,
                          AnalysisSeriesRole role)
{
    AnalysisSeries series;
    series.name = name;
    series.color = color;
    series.role = role;
    series.field = field;
    const auto bins = static_cast<qsizetype>(axis.bins.size());
    series.x.reserve(bins);
    series.y.reserve(bins);
    series.sampleCounts.reserve(bins);
    series.totalSampleCounts.reserve(bins);
    for (const auto& bin : axis.bins)
    {
        series.x.push_back(bin.position);
        series.y.push_back(bin.mean);
        series.sampleCounts.push_back(bin.count);
        series.totalSampleCounts.push_back(bin.total);
    }
    data.statistics.push_back(toAnalysisStatistics(axis.statistics, name, field));
    data.series.push_back(std::move(series));
}

[[nodiscard]] AnalysisDataset buildProjectionProfile(const ImageAnalysisSource& source,
                                                       const AnalysisRequest& request)
{
    AnalysisDataset data;
    data.mode = request.mode;
    data.title = QStringLiteral("Projection");
    data.region = request.region;
    if (!source.isValid()) return data;

    const auto roi = rectangleRoi(request.region);
    const auto* native = std::get_if<GraphicsImageReader>(&source.payload);
    for (const auto& channel : source.channels)
    {
        // Channels and decoding remain a presentation/source decision.
        const auto readPixel = source.pixelReader(channel);
        const auto projection = !source.coverage && native && graphicsImageHasScalar(native->info)
            && channel.kind == SampleChannel::Kind::Raw
            ? GraphicsCpu::projectRectangle(*native, roi)
            : std::optional(GraphicsCpu::detail::projectRectangleSamples(
                roi, source.width(), source.height(), readPixel));
        if (!projection || projection->total == 0) continue;
        if (!data.hasExactSourceSampleCounts)
        {
            data.hasExactSourceSampleCounts = true;
            data.xField = imageRoiAxisField(true);
            data.projectionYField = imageRoiAxisField(false);
            data.xLabel = QString::fromStdString(data.xField.displayName);
            data.yField = meanField(imageAggregateField(source));
            data.yLabel = QString::fromStdString(data.yField.displayName);
        }
        data.sourceSampleTotal += projection->total;
        data.sourceSampleValid += projection->count;
        appendProjectionAxis(data, projection->horizontal, QStringLiteral("%1 X").arg(channel.name),
                             channel.color, channel.field, AnalysisSeriesRole::ProjectionX);
        appendProjectionAxis(data, projection->vertical, QStringLiteral("%1 Y").arg(channel.name),
                             channel.color.lighter(135), channel.field, AnalysisSeriesRole::ProjectionY);
    }
    return data;
}

[[nodiscard]] AnalysisDataset buildProjectionProfile(const GraphicsRangeHandle& frameHandle,
                                                       const RangeFrameChannel& channel,
                                                       const AnalysisRequest& request,
                                                       const GraphicsLengthUnit outputUnit)
{
    const RangeFrame& frame = *frameHandle;
    AnalysisDataset data;
    data.mode = request.mode;
    data.title = QStringLiteral("Projection");
    const MeasurementFieldIdentity sourceField = rangeFieldDescriptor(frameHandle, channel, outputUnit);
    data.yField = meanField(sourceField);
    data.yLabel = QString::fromStdString(data.yField.displayName);
    if (channel == RangeFrameChannel::Range)
    {
        data.yUnit = outputUnit;
        data.statisticsUnit = outputUnit;
    }
    data.region = request.region;

    const auto projection = GraphicsCpu::projectRectangle(GraphicsRangeReader(frameHandle), channel, outputUnit, rectangleRoi(request.region));
    if (!projection || projection->total == 0) return data;

    data.hasExactSourceSampleCounts = true;
    data.sourceSampleTotal = projection->total;
    data.sourceSampleValid = projection->count;
    data.xUnit = projection->coordinateUnit;
    data.xField = rangeRoiAxisField(true, data.xUnit.has_value(), outputUnit);
    data.projectionYField = rangeRoiAxisField(false, data.xUnit.has_value(), outputUnit);
    data.xLabel = QString::fromStdString(data.xField.displayName);

    const QString title = QString::fromStdString(sourceField.displayName);
    appendProjectionAxis(data, projection->horizontal, QStringLiteral("%1 X").arg(title),
                         QColor(40, 40, 40), sourceField, AnalysisSeriesRole::ProjectionX);
    appendProjectionAxis(data, projection->vertical, QStringLiteral("%1 Y").arg(title),
                         QColor(95, 95, 95), sourceField, AnalysisSeriesRole::ProjectionY);
    return data;
}

[[nodiscard]] AnalysisDataset buildMeasure(const ImageAnalysisSource& source,
                                        const AnalysisRequest& request)
{
    AnalysisDataset data;
    data.mode = request.mode;
    data.title = QStringLiteral("Measure");
    data.region = request.region;

    const QVector<SampleChannel>& channels = source.channels;
    // The native single-plane reducer does not choose UI channels or
    // decode compressed, packed or derived-color data.
    if (!source.coverage && request.region.shape == AnalysisRegionShape::Rectangle && channels.size() == 1
        && channels.front().kind == SampleChannel::Kind::Raw)
    {
        if (const auto* image = std::get_if<GraphicsImageReader>(&source.payload);
            image && graphicsImageHasScalar(image->info))
        {
            const auto measured = GraphicsCpu::measureRectangle(*image, rectangleRoi(request.region));
            if (measured)
            {
                data.statistics.push_back(toAnalysisStatistics(
                    measured.value(), channels.front().name, channels.front().field));
                return data;
            }
        }
    }
    for (const SampleChannel& channel : channels)
    {
        const MeasurementFieldIdentity field = channel.field;
        StatisticsAccumulator accumulator;
        const auto readPixel = source.pixelReader(channel);
        visitAnalysisSamples(request.region, source.width(), source.height(), [&](const QPoint& point, int, int)
        {
            accumulator.add(readPixel(point.x(), point.y()));
        });
        data.statistics.push_back(accumulator.toStatistics(channel.name, field));
    }

    return data;
}

[[nodiscard]] AnalysisDataset buildMeasure(const GraphicsRangeHandle& frameHandle,
                                         const RangeFrameChannel& channel,
                                         const AnalysisRequest& request,
                                         const GraphicsLengthUnit outputUnit)
{
    const RangeFrame& frame = *frameHandle;
    AnalysisDataset data;
    data.mode = request.mode;
    data.title = QStringLiteral("Measure");
    data.region = request.region;

    const MeasurementFieldIdentity field = rangeFieldDescriptor(frameHandle, channel, outputUnit);
    const GraphicsRangeReader range(frameHandle);
    const auto statistics = [&]
    {
        if (request.region.shape == AnalysisRegionShape::Rectangle)
        {
            const auto measured = GraphicsCpu::measureRectangle(range, channel, outputUnit, rectangleRoi(request.region));
            if (measured)
            {
                return toAnalysisStatistics(measured.value(), QString::fromStdString(field.displayName), field);
            }
        }

        StatisticsAccumulator accumulator;
        visitAnalysisSamples(request.region, frame.width, frame.height,
                             [&range, channel, outputUnit, &accumulator](const QPoint& point,
                                                                          const int,
                                                                          const int)
        {
            accumulator.add(range.value(channel, point.x(), point.y(), outputUnit));
        });
        return accumulator.toStatistics(QString::fromStdString(field.displayName), field);
    }();
    if (statistics.total > 0U)
    {
        data.statistics.push_back(statistics);
        if (channel == RangeFrameChannel::Range)
        {
            data.statisticsUnit = outputUnit;
        }
    }
    return data;
}
}

QString AnalysisCalculator::unsupportedReason(const AnalysisRequest& request)
{
    if (request.region.shape == AnalysisRegionShape::Polygon
        || request.region.shape == AnalysisRegionShape::Ellipse)
    {
        return QStringLiteral(
            "Polygon and Ellipse analysis are unsupported until exact mask sampling is defined.");
    }
    if (request.mode == AnalysisMode::ProjectionProfile
        && request.region.shape != AnalysisRegionShape::Rectangle)
    {
        return QStringLiteral("Projection requires a Rectangle analysis region.");
    }
    if (request.mode == AnalysisMode::LineProfile
        && request.region.shape != AnalysisRegionShape::Line)
    {
        return QStringLiteral("Line Profile requires a Line analysis region.");
    }
    return {};
}

namespace
{
/** @brief Dispatches the operation once while each source binds its own field/unit arguments. */
template <typename Line, typename Histogram, typename Projection, typename Measure>
AnalysisDataset dispatchAnalysis(const AnalysisRequest& request, const Line& line,
                                 const Histogram& histogram, const Projection& projection, const Measure& measure)
{
    switch (request.mode)
    {
    case AnalysisMode::LineProfile: return line();
    case AnalysisMode::Histogram: return histogram();
    case AnalysisMode::ProjectionProfile: return projection();
    case AnalysisMode::Measure: return measure();
    }
    AnalysisDataset data;
    data.mode = request.mode;
    return data;
}
}
namespace {
/** @brief Applies one image-source dispatch to decoded and native scalar accessors. */
template <typename Image>
AnalysisDataset calculateImage(const Image& image, const AnalysisRequest& request,
                               const std::optional<GraphicsRasterCoverageView> coverage = std::nullopt)
{
    if (!AnalysisCalculator::unsupportedReason(request).isEmpty())
    {
        AnalysisDataset data;
        data.mode = request.mode;
        return data;
    }
    ImageAnalysisSource source = makeImageAnalysisSource(image, request.colorView);
    source.coverage = coverage;
    if (!source.isValid())
    {
        AnalysisDataset data;
        data.mode = request.mode;
        return data;
    }

    return dispatchAnalysis(request,
        [&] { return buildLineProfile(source, request); },
        [&] { return buildHistogram(source, request); },
        [&] { return buildProjectionProfile(source, request); },
        [&] { return buildMeasure(source, request); });
}

}

AnalysisDataset AnalysisCalculator::fromImage(const QImage& image, const AnalysisRequest& request)
{
    return calculateImage(image, request);
}

AnalysisDataset AnalysisCalculator::fromGraphicsImage(const GraphicsImageReader& image, const AnalysisRequest& request)
{
    return calculateImage(image, request);
}
AnalysisDataset AnalysisCalculator::fromSnapshotImage(
    const MeasurementSnapshot& snapshot, const AnalysisRequest& request)
{
    if (snapshot.kind == MeasurementSnapshotKind::Image && snapshot.nativeImage)
        return calculateImage(snapshot.nativeImage, request, snapshot.imageRasterCoverage());
    AnalysisDataset data;
    data.mode = request.mode;
    return data;
}

AnalysisDataset AnalysisCalculator::fromRangeFrame(const GraphicsRangeHandle& frame,
                                           const RangeFrameChannel& channel,
                                           const AnalysisRequest& request,
                                           const GraphicsLengthDisplayUnit displayUnit)
{
    if (!unsupportedReason(request).isEmpty())
    {
        AnalysisDataset data;
        data.mode = request.mode;
        return data;
    }
    if (!frame || !frame->isValid())
    {
        AnalysisDataset data;
        data.mode = request.mode;
        return data;
    }

    const GraphicsLengthUnit outputUnit = resolveGraphicsLengthUnit(displayUnit, frame->lengthUnit);
    return dispatchAnalysis(request,
        [&] { return buildLineProfile(frame, channel, request, outputUnit); },
        [&] { return buildHistogram(frame, channel, request, outputUnit); },
        [&] { return buildProjectionProfile(frame, channel, request, outputUnit); },
        [&] { return buildMeasure(frame, channel, request, outputUnit); });
}
