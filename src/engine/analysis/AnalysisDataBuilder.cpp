#include "AnalysisDataBuilder.h"

#include <QColor>
#include <QPoint>
#include <QRect>
#include <QRgbaFloat>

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
        ChromaRed
    } kind = Kind::Component;
    MeasurementFieldDescriptor field;
};

struct StatisticsAccumulator
{
    std::uint64_t count = 0;
    std::uint64_t total = 0;
    double minimum = std::numeric_limits<double>::max();
    double maximum = std::numeric_limits<double>::lowest();
    long double mean = 0.0L;
    long double squaredDeviationSum = 0.0L;

    /** @brief Adds one source observation and reduces its finite value. */
    void add(const double value)
    {
        ++total;
        addFinite(value);
    }

    /** @brief Adds an optional source observation without treating invalid data as zero. */
    void add(const std::optional<double>& value)
    {
        ++total;
        if (value.has_value())
        {
            addFinite(*value);
        }
    }

    /** @brief Produces population statistics from the accumulated finite samples. */
    [[nodiscard]] AnalysisStatistics toStatistics(
        const QString& name,
        const MeasurementFieldDescriptor& field = {}) const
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
        const long double variance = std::max(
            0.0L,
            squaredDeviationSum / static_cast<long double>(count));
        stats.stddev = static_cast<double>(std::sqrt(variance));
        return stats;
    }

private:
    /** @brief Applies Welford's update after the observation count is recorded. */
    void addFinite(const double value)
    {
        if (!std::isfinite(value))
        {
            return;
        }

        ++count;
        minimum = std::min(minimum, value);
        maximum = std::max(maximum, value);
        const long double delta = static_cast<long double>(value) - mean;
        mean += delta / static_cast<long double>(count);
        const long double adjustedDelta = static_cast<long double>(value) - mean;
        squaredDeviationSum += delta * adjustedDelta;
    }
};

struct RectanglePixelSample
{
    QPoint point;
    int column = 0;
    int row = 0;
};

[[nodiscard]] QRect imageRect(const QImage& image)
{
    return QRect(0, 0, image.width(), image.height());
}

[[nodiscard]] QRect rangeFrameRect(const RangeFrame& frame)
{
    return QRect(0, 0, frame.width, frame.height);
}

/** @brief Resolves a Rectangle center, falling back to the complete source image. */
[[nodiscard]] QPointF rectangleCenterForSource(const AnalysisRegion& region,
                                               const int width,
                                               const int height)
{
    if (std::isfinite(region.center.x()) && std::isfinite(region.center.y())
        && region.width > 0.0 && region.height > 0.0)
    {
        return region.center;
    }

    return QPointF((static_cast<double>(width) - 1.0) / 2.0,
                   (static_cast<double>(height) - 1.0) / 2.0);
}

/** @brief Resolves a positive Rectangle width in source-pixel units. */
[[nodiscard]] double rectangleWidthForSource(const AnalysisRegion& region, const int width)
{
    return std::isfinite(region.width) && region.width > 0.0
        ? region.width
        : static_cast<double>(width);
}

/** @brief Resolves a positive Rectangle height in source-pixel units. */
[[nodiscard]] double rectangleHeightForSource(const AnalysisRegion& region, const int height)
{
    return std::isfinite(region.height) && region.height > 0.0
        ? region.height
        : static_cast<double>(height);
}

/** @brief Normalizes a screen-clockwise Rectangle angle to [-180, 180) degrees. */
[[nodiscard]] double normalizedRectangleAngle(const AnalysisRegion& region) noexcept
{
    if (!std::isfinite(region.angle))
    {
        return 0.0;
    }

    double angle = std::fmod(region.angle + 180.0, 360.0);
    if (angle < 0.0)
    {
        angle += 360.0;
    }
    return angle - 180.0;
}

/** @brief Collects source pixel centers inside a rotated Rectangle and assigns local bins. */
[[nodiscard]] QVector<RectanglePixelSample> rectangleSamples(const AnalysisRegion& region,
                                                              const int width,
                                                              const int height)
{
    QVector<RectanglePixelSample> samples;
    if (width <= 0 || height <= 0)
    {
        return samples;
    }

    const QPointF center = rectangleCenterForSource(region, width, height);
    const double rectangleWidth = rectangleWidthForSource(region, width);
    const double rectangleHeight = rectangleHeightForSource(region, height);
    constexpr double kPi = 3.14159265358979323846;
    const double angle = normalizedRectangleAngle(region) * (kPi / 180.0);
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    const double halfWidth = rectangleWidth / 2.0;
    const double halfHeight = rectangleHeight / 2.0;
    const int columnCount = std::max(1, static_cast<int>(std::ceil(rectangleWidth)));
    const int rowCount = std::max(1, static_cast<int>(std::ceil(rectangleHeight)));
    const double tolerance = 1.0e-9;

    samples.reserve(width * height);
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            const double deltaX = static_cast<double>(x) - center.x();
            const double deltaY = static_cast<double>(y) - center.y();
            // Positive angle is clockwise because image Y grows downward.
            const double localX = deltaX * cosine + deltaY * sine;
            const double localY = -deltaX * sine + deltaY * cosine;
            if (std::abs(localX) > halfWidth + tolerance
                || std::abs(localY) > halfHeight + tolerance)
            {
                continue;
            }

            const int column = std::clamp(
                static_cast<int>(std::floor(localX + halfWidth)), 0, columnCount - 1);
            const int row = std::clamp(
                static_cast<int>(std::floor(localY + halfHeight)), 0, rowCount - 1);
            samples.push_back({QPoint(x, y), column, row});
        }
    }
    return samples;
}

/** @brief Collects the rounded source-pixel samples along a Line region. */
[[nodiscard]] QVector<QPoint> lineSamples(const QLine& sourceLine,
                                           const int width,
                                           const int height)
{
    QVector<QPoint> samples;
    if (width <= 0 || height <= 0)
    {
        return samples;
    }

    QLine line = sourceLine;
    if (line.isNull())
    {
        const int y = (height - 1) / 2;
        line = QLine(0, y, width - 1, y);
    }
    line = QLine(QPoint(std::clamp(line.x1(), 0, width - 1),
                       std::clamp(line.y1(), 0, height - 1)),
                 QPoint(std::clamp(line.x2(), 0, width - 1),
                       std::clamp(line.y2(), 0, height - 1)));

    const int steps = std::max(std::abs(line.dx()), std::abs(line.dy())) + 1;
    samples.reserve(steps);
    for (int index = 0; index < steps; ++index)
    {
        const double t = steps == 1
            ? 0.0
            : static_cast<double>(index) / static_cast<double>(steps - 1);
        const QPoint point(
            static_cast<int>(std::round(static_cast<double>(line.x1())
                                        + static_cast<double>(line.dx()) * t)),
            static_cast<int>(std::round(static_cast<double>(line.y1())
                                        + static_cast<double>(line.dy()) * t)));
        if (QRect(0, 0, width, height).contains(point))
        {
            samples.push_back(point);
        }
    }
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

    if (width <= 0 || height <= 0)
    {
        return;
    }

    const QPointF center = rectangleCenterForSource(region, width, height);
    const double rectangleWidth = rectangleWidthForSource(region, width);
    const double rectangleHeight = rectangleHeightForSource(region, height);
    constexpr double kPi = 3.14159265358979323846;
    const double angle = normalizedRectangleAngle(region) * (kPi / 180.0);
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    const double halfWidth = rectangleWidth / 2.0;
    const double halfHeight = rectangleHeight / 2.0;
    const int columnCount = std::max(1, static_cast<int>(std::ceil(rectangleWidth)));
    const int rowCount = std::max(1, static_cast<int>(std::ceil(rectangleHeight)));
    constexpr double kTolerance = 1.0e-9;

    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            const double deltaX = static_cast<double>(x) - center.x();
            const double deltaY = static_cast<double>(y) - center.y();
            const double localX = deltaX * cosine + deltaY * sine;
            const double localY = -deltaX * sine + deltaY * cosine;
            if (std::abs(localX) > halfWidth + kTolerance
                || std::abs(localY) > halfHeight + kTolerance)
            {
                continue;
            }

            const int column = std::clamp(
                static_cast<int>(std::floor(localX + halfWidth)), 0, columnCount - 1);
            const int row = std::clamp(
                static_cast<int>(std::floor(localY + halfHeight)), 0, rowCount - 1);
            callback(QPoint(x, y), column, row);
        }
    }
}

[[nodiscard]] QPoint clampImagePoint(const QImage& image, const QPoint& point)
{
    return QPoint(std::clamp(point.x(), 0, image.width() - 1),
                  std::clamp(point.y(), 0, image.height() - 1));
}

[[nodiscard]] QPoint clampRangeFramePoint(const RangeFrame& frame, const QPoint& point)
{
    return QPoint(std::clamp(point.x(), 0, frame.width - 1),
                  std::clamp(point.y(), 0, frame.height - 1));
}

[[nodiscard]] QString rangeChannelName(const RangeFrameChannel channel)
{
    switch (channel)
    {
    case RangeFrameChannel::Range:
        return QStringLiteral("Range");
    case RangeFrameChannel::Intensity:
        return QStringLiteral("Intensity");
    case RangeFrameChannel::Confidence:
        return QStringLiteral("Confidence");
    }

    return QStringLiteral("Range");
}

[[nodiscard]] std::optional<double> rangeChannelValueAt(const RangeFrame& frame,
                                                        const RangeFrameChannel channel,
                                                        const int x,
                                                        const int y,
                                                        const GraphicsLengthUnit outputUnit)
{
    if (x < 0 || y < 0 || x >= frame.width || y >= frame.height)
    {
        return std::nullopt;
    }

    const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width)
                            + static_cast<std::size_t>(x);
    switch (channel)
    {
    case RangeFrameChannel::Range:
        if (!frame.rangeSampleIsValid(index))
        {
            return std::nullopt;
        }

        {
            const float value = frame.physicalZAt(index, outputUnit);
            return std::isfinite(value) ? std::optional<double>(static_cast<double>(value))
                                        : std::nullopt;
        }
    case RangeFrameChannel::Intensity:
        if (!frame.intensitySampleIsValid(index))
        {
            return std::nullopt;
        }
        return static_cast<double>(frame.intensity[index]);
    case RangeFrameChannel::Confidence:
        if (!frame.confidenceSampleIsValid(index))
        {
            return std::nullopt;
        }
        return static_cast<double>(frame.confidence[index]);
    }

    return std::nullopt;
}

[[nodiscard]] float rangeLineAxisValue(const RangeFrame& frame,
                                       const int x,
                                       const int y,
                                       const bool useXCoordinate,
                                       const GraphicsLengthUnit outputUnit) noexcept
{
    const std::size_t index = static_cast<std::size_t>(y)
        * static_cast<std::size_t>(frame.width)
        + static_cast<std::size_t>(x);
    return useXCoordinate
        ? frame.physicalXAt(index, x, outputUnit)
        : frame.physicalYAt(index, y, outputUnit);
}

/** @brief Reads calibrated X/Y coordinates at one RangeFrame pixel. */
[[nodiscard]] std::optional<QPointF> rangeXYAt(const RangeFrame& frame,
                                               const QPoint& point,
                                               const GraphicsLengthUnit outputUnit) noexcept
{
    const QPoint clamped = clampRangeFramePoint(frame, point);
    if (clamped.x() < 0 || clamped.y() < 0)
    {
        return std::nullopt;
    }

    const std::size_t index = static_cast<std::size_t>(clamped.y())
        * static_cast<std::size_t>(frame.width)
        + static_cast<std::size_t>(clamped.x());
    const float x = frame.physicalXAt(index, clamped.x(), outputUnit);
    const float y = frame.physicalYAt(index, clamped.y(), outputUnit);
    if (!std::isfinite(x) || !std::isfinite(y))
    {
        return std::nullopt;
    }
    return QPointF(static_cast<double>(x), static_cast<double>(y));
}

/** @brief Projects a calibrated sample onto a Rectangle-local physical axis. */
[[nodiscard]] std::optional<double> rangeLocalAxisValue(
    const RangeFrame& frame,
    const AnalysisRegion& region,
    const QPoint& point,
    const bool useXCoordinate,
    const GraphicsLengthUnit outputUnit) noexcept
{
    const QPointF center = rectangleCenterForSource(region, frame.width, frame.height);
    const QPoint centerPoint = clampRangeFramePoint(
        frame,
        QPoint(static_cast<int>(std::round(center.x())),
               static_cast<int>(std::round(center.y()))));
    const std::optional<QPointF> centerPhysical = rangeXYAt(frame, centerPoint, outputUnit);
    const std::optional<QPointF> samplePhysical = rangeXYAt(frame, point, outputUnit);
    if (!centerPhysical.has_value() || !samplePhysical.has_value())
    {
        return std::nullopt;
    }

    constexpr double kPi = 3.14159265358979323846;
    const double angle = normalizedRectangleAngle(region) * (kPi / 180.0);
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    const QPointF pixelAxis = useXCoordinate
        ? QPointF(cosine, sine)
        : QPointF(-sine, cosine);
    const QPoint axisPoint = clampRangeFramePoint(
        frame,
        QPoint(static_cast<int>(std::round(center.x() + pixelAxis.x())),
               static_cast<int>(std::round(center.y() + pixelAxis.y()))));
    const std::optional<QPointF> axisPhysical = rangeXYAt(frame, axisPoint, outputUnit);

    QPointF physicalAxis = pixelAxis;
    if (axisPhysical.has_value())
    {
        physicalAxis = *axisPhysical - *centerPhysical;
    }
    const double axisLength = std::hypot(physicalAxis.x(), physicalAxis.y());
    if (!std::isfinite(axisLength) || axisLength <= 1.0e-12)
    {
        physicalAxis = pixelAxis;
    }
    else
    {
        physicalAxis /= axisLength;
    }

    const QPointF delta = *samplePhysical - *centerPhysical;
    const double origin = useXCoordinate ? centerPhysical->x() : centerPhysical->y();
    const double value = origin + delta.x() * physicalAxis.x() + delta.y() * physicalAxis.y();
    return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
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
    const GraphicsImagePixelFormat format) noexcept
{
    switch (format)
    {
    case GraphicsImagePixelFormat::Mono8: return {8, 1, false, false, true};
    case GraphicsImagePixelFormat::Mono10Packed: return {10, 1, false, false, true};
    case GraphicsImagePixelFormat::Mono12Packed: return {12, 1, false, false, true};
    case GraphicsImagePixelFormat::Mono14Packed: return {14, 1, false, false, true};
    case GraphicsImagePixelFormat::Mono16: return {16, 1, false, false, true};
    case GraphicsImagePixelFormat::Mono32: return {32, 1, false, false, true};
    case GraphicsImagePixelFormat::Binary: return {1, 1, false, false, true};
    case GraphicsImagePixelFormat::RGB24: return {8, 3};
    case GraphicsImagePixelFormat::BGR24: return {8, 3, true};
    case GraphicsImagePixelFormat::RGBA32: return {8, 4, false, true};
    case GraphicsImagePixelFormat::BGRA32: return {8, 4, true, true};
    case GraphicsImagePixelFormat::RGBX32: return {8, 4};
    case GraphicsImagePixelFormat::RGB30:
    case GraphicsImagePixelFormat::RGB10Packed: return {10, 3};
    case GraphicsImagePixelFormat::BGR10Packed: return {10, 3, true};
    case GraphicsImagePixelFormat::RGB12Packed: return {12, 3};
    case GraphicsImagePixelFormat::BGR12Packed: return {12, 3, true};
    case GraphicsImagePixelFormat::RGB14Packed: return {14, 3};
    case GraphicsImagePixelFormat::BGR14Packed: return {14, 3, true};
    case GraphicsImagePixelFormat::RGBA10Packed: return {10, 4, false, true};
    case GraphicsImagePixelFormat::RGBX10Packed: return {10, 4};
    case GraphicsImagePixelFormat::BGRA10Packed: return {10, 4, true, true};
    case GraphicsImagePixelFormat::RGBA12Packed: return {12, 4, false, true};
    case GraphicsImagePixelFormat::RGBX12Packed: return {12, 4};
    case GraphicsImagePixelFormat::BGRA12Packed: return {12, 4, true, true};
    case GraphicsImagePixelFormat::RGBA14Packed: return {14, 4, false, true};
    case GraphicsImagePixelFormat::RGBX14Packed: return {14, 4};
    case GraphicsImagePixelFormat::BGRA14Packed: return {14, 4, true, true};
    case GraphicsImagePixelFormat::RGB48: return {16, 3};
    case GraphicsImagePixelFormat::BGR48: return {16, 3, true};
    case GraphicsImagePixelFormat::RGBA64: return {16, 4, false, true};
    case GraphicsImagePixelFormat::RGBX64: return {16, 4};
    case GraphicsImagePixelFormat::BGRA64: return {16, 4, true, true};
    case GraphicsImagePixelFormat::YCbCr422_8:
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY: return {8, 2, false, false, false, false, false, true};
    case GraphicsImagePixelFormat::BayerGR8:
    case GraphicsImagePixelFormat::BayerRG8:
    case GraphicsImagePixelFormat::BayerGB8:
    case GraphicsImagePixelFormat::BayerBG8: return {8, 1, false, false, false, true};
    case GraphicsImagePixelFormat::BayerGR10:
    case GraphicsImagePixelFormat::BayerRG10:
    case GraphicsImagePixelFormat::BayerGB10:
    case GraphicsImagePixelFormat::BayerBG10: return {10, 1, false, false, false, true};
    case GraphicsImagePixelFormat::BayerGR12:
    case GraphicsImagePixelFormat::BayerRG12:
    case GraphicsImagePixelFormat::BayerGB12:
    case GraphicsImagePixelFormat::BayerBG12: return {12, 1, false, false, false, true};
    case GraphicsImagePixelFormat::BayerGR14:
    case GraphicsImagePixelFormat::BayerRG14:
    case GraphicsImagePixelFormat::BayerGB14:
    case GraphicsImagePixelFormat::BayerBG14: return {14, 1, false, false, false, true};
    case GraphicsImagePixelFormat::BayerGR16:
    case GraphicsImagePixelFormat::BayerRG16:
    case GraphicsImagePixelFormat::BayerGB16:
    case GraphicsImagePixelFormat::BayerBG16: return {16, 1, false, false, false, true};
    case GraphicsImagePixelFormat::BiColorRGBG8:
    case GraphicsImagePixelFormat::BiColorGRGB8:
    case GraphicsImagePixelFormat::BiColorBGRG8:
    case GraphicsImagePixelFormat::BiColorGBGR8: return {8, 1, false, false, false, false, true};
    case GraphicsImagePixelFormat::BiColorRGBG10:
    case GraphicsImagePixelFormat::BiColorGRGB10:
    case GraphicsImagePixelFormat::BiColorBGRG10:
    case GraphicsImagePixelFormat::BiColorGBGR10: return {10, 1, false, false, false, false, true};
    case GraphicsImagePixelFormat::BiColorRGBG12:
    case GraphicsImagePixelFormat::BiColorGRGB12:
    case GraphicsImagePixelFormat::BiColorBGRG12:
    case GraphicsImagePixelFormat::BiColorGBGR12: return {12, 1, false, false, false, false, true};
    case GraphicsImagePixelFormat::Unknown:
    case GraphicsImagePixelFormat::Raw:
    case GraphicsImagePixelFormat::Jpeg:
        return {};
    }
    return {};
}

/** @brief Resolves the source component bit depth, including widened mono storage. */
[[nodiscard]] int nativeSampleBits(const GraphicsImage& image,
                                   const NativeImageFormatInfo& info) noexcept
{
    if ((info.monochrome || info.bayer || info.biColor)
        && image.declaredMonoSourceBits > 0U
        && image.declaredMonoSourceBits <= 32U)
    {
        return image.declaredMonoSourceBits;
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

/** @brief Reads one little-endian 16-bit native sample. */
[[nodiscard]] std::uint16_t readNativeLittleEndian16(const std::uint8_t* data) noexcept
{
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0])
        | (static_cast<std::uint16_t>(data[1]) << 8U));
}

/** @brief Reads one little-endian 32-bit native sample. */
[[nodiscard]] std::uint32_t readNativeLittleEndian32(const std::uint8_t* data) noexcept
{
    return static_cast<std::uint32_t>(data[0])
        | (static_cast<std::uint32_t>(data[1]) << 8U)
        | (static_cast<std::uint32_t>(data[2]) << 16U)
        | (static_cast<std::uint32_t>(data[3]) << 24U);
}

/** @brief Reads a component from a least-significant-bit-first packed stream. */
[[nodiscard]] std::uint32_t readNativePackedBits(
    const std::uint8_t* data,
    const std::size_t bitOffset,
    const int bitCount) noexcept
{
    const std::size_t byteOffset = bitOffset / 8U;
    const int bitShift = static_cast<int>(bitOffset % 8U);
    const int byteCount = (bitShift + bitCount + 7) / 8;
    std::uint32_t packed = 0U;
    for (int byte = 0; byte < byteCount; ++byte)
    {
        packed |= static_cast<std::uint32_t>(data[byteOffset + static_cast<std::size_t>(byte)])
            << (byte * 8);
    }
    return (packed >> bitShift) & ((1U << bitCount) - 1U);
}

/** @brief Reads one native component while honoring packed or word-aligned layout. */
[[nodiscard]] std::uint32_t readNativeComponent(
    const GraphicsImage& image,
    const NativeImageFormatInfo& info,
    const int x,
    const int y,
    const int componentIndex) noexcept
{
    const std::uint8_t* row = image.data()
        + static_cast<std::size_t>(y) * static_cast<std::size_t>(image.stride);
    const int bits = info.componentBits;
    const bool wordAligned = image.bitAlignment != GraphicsImageBitAlignment::Packed
        && bits > 8 && bits < 16
        && static_cast<std::size_t>(image.stride)
            >= static_cast<std::size_t>(image.width)
                * static_cast<std::size_t>(info.componentCount) * 2U;
    const int componentOffset = x * info.componentCount + componentIndex;
    if (bits == 8)
    {
        return row[componentOffset];
    }
    if (bits == 16)
    {
        return readNativeLittleEndian16(row + static_cast<std::size_t>(componentOffset) * 2U);
    }
    if (bits == 32)
    {
        return readNativeLittleEndian32(row + static_cast<std::size_t>(componentOffset) * 4U);
    }
    if (wordAligned)
    {
        const std::uint32_t value = readNativeLittleEndian16(
            row + static_cast<std::size_t>(componentOffset) * 2U);
        if (image.bitAlignment == GraphicsImageBitAlignment::LeastSignificant)
        {
            return value & ((1U << bits) - 1U);
        }
        return value >> (16 - bits);
    }
    return readNativePackedBits(
        row,
        static_cast<std::size_t>(componentOffset) * static_cast<std::size_t>(bits),
        bits);
}

/** @brief Maps a logical RGB channel to the byte/component order in the payload. */
[[nodiscard]] std::uint8_t nativeRgbComponentIndex(
    const NativeImageFormatInfo& info,
    const int logicalIndex) noexcept
{
    if (!info.bgr || logicalIndex == 1 || logicalIndex >= 3)
    {
        return static_cast<std::uint8_t>(logicalIndex);
    }
    return static_cast<std::uint8_t>(logicalIndex == 0 ? 2 : 0);
}

/** @brief Reads the Y, Cb, or Cr sample represented by a YCbCr 4:2:2 pixel. */
[[nodiscard]] std::uint32_t nativeYuvComponent(
    const GraphicsImage& image,
    const int x,
    const int y,
    const SampleChannel::Kind kind) noexcept
{
    const std::uint8_t* row = image.data()
        + static_cast<std::size_t>(y) * static_cast<std::size_t>(image.stride);
    const bool cbFirst = image.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8_CbYCrY;
    const int pairOffset = (x & ~1) * 2;
    const int y0 = cbFirst ? row[pairOffset + 1] : row[pairOffset];
    const int cb = cbFirst ? row[pairOffset] : row[pairOffset + 1];
    const int y1 = cbFirst ? row[pairOffset + 3] : row[pairOffset + 2];
    const int cr = cbFirst ? row[pairOffset + 2] : row[pairOffset + 3];
    switch (kind)
    {
    case SampleChannel::Kind::ChromaBlue:
        return static_cast<std::uint32_t>(cb);
    case SampleChannel::Kind::ChromaRed:
        return static_cast<std::uint32_t>(cr);
    case SampleChannel::Kind::Luma:
    case SampleChannel::Kind::Component:
    case SampleChannel::Kind::Gray:
    case SampleChannel::Kind::Raw:
        return static_cast<std::uint32_t>((x & 1) == 0 ? y0 : y1);
    }
    return 0U;
}

/** @brief Creates measurable channels for a native image without display conversion. */
[[nodiscard]] QVector<SampleChannel> channelsForNativeImage(
    const GraphicsImage& image,
    const ImageColorView& view)
{
    const NativeImageFormatInfo info = nativeImageFormatInfo(image.pixelFormat);
    const int bits = nativeSampleBits(image, info);
    if (info.componentBits <= 0)
    {
        return {};
    }

    if (info.ycbcr)
    {
        const quint8 mask = view.mask == 0U ? 0x07U : view.mask;
        QVector<SampleChannel> channels;
        if ((mask & 0x01U) != 0U)
        {
            channels.push_back(
                {QStringLiteral("Y"), QColor(80, 80, 80), 0, SampleChannel::Kind::Luma,
                 nativeImageField("image.y", "Luma Y", bits)});
        }
        if ((mask & 0x02U) != 0U)
        {
            channels.push_back(
                {QStringLiteral("Cb"), QColor(55, 95, 210), 0,
                 SampleChannel::Kind::ChromaBlue,
                 nativeImageField("image.cb", "Chroma Cb", bits)});
        }
        if ((mask & 0x04U) != 0U)
        {
            channels.push_back(
                {QStringLiteral("Cr"), QColor(210, 55, 55), 0,
                 SampleChannel::Kind::ChromaRed,
                 nativeImageField("image.cr", "Chroma Cr", bits)});
        }
        return channels;
    }

    if (info.monochrome)
    {
        const QString displayName = image.pixelFormat == GraphicsImagePixelFormat::Binary
            ? QStringLiteral("Binary value")
            : QStringLiteral("Gray value");
        return {{QStringLiteral("Gray"), QColor(40, 40, 40), 0,
                 SampleChannel::Kind::Raw,
                 nativeImageField("image.gray", displayName.toStdString(), bits)}};
    }

    if (info.bayer || info.biColor)
    {
        const QString displayName = info.bayer
            ? QStringLiteral("Bayer value")
            : QStringLiteral("BiColor value");
        const std::string id = info.bayer ? "image.bayer" : "image.bicolor";
        return {{QStringLiteral("Raw"), QColor(40, 40, 40), 0,
                 SampleChannel::Kind::Raw,
                 nativeImageField(id, displayName.toStdString(), bits)}};
    }

    if (view.model == ColorLayerModel::Mono
        || view.model == ColorLayerModel::Grayscale)
    {
        return {{QStringLiteral("Gray"), QColor(40, 40, 40), -1,
                 SampleChannel::Kind::Gray,
                 nativeImageField(
                     "image.gray", "Gray value", bits, MeasurementValueDomain::Derived)}};
    }

    if (view.model == ColorLayerModel::Alpha && info.alpha)
    {
        return {{QStringLiteral("A"), QColor(100, 100, 100), 3,
                 SampleChannel::Kind::Component,
                 nativeImageField("image.a", "Alpha value", bits)}};
    }

    const quint8 mask = view.mask == 0U ? 0x07U : view.mask;
    QVector<SampleChannel> channels;
    const auto addComponent = [&channels, bits](const QString& name,
                                                 const QColor& color,
                                                 const int index)
    {
        channels.push_back({name,
                            color,
                            index,
                            SampleChannel::Kind::Component,
                            nativeImageField(
                                std::string("image.") + name.toLower().toStdString(),
                                channelValueDisplayName({name, color, index}).toStdString(),
                                bits)});
    };
    if ((mask & 0x01U) != 0U)
    {
        addComponent(QStringLiteral("R"), QColor(210, 55, 55), 0);
    }
    if ((mask & 0x02U) != 0U)
    {
        addComponent(QStringLiteral("G"), QColor(55, 150, 80), 1);
    }
    if ((mask & 0x04U) != 0U)
    {
        addComponent(QStringLiteral("B"), QColor(55, 95, 210), 2);
    }
    if ((mask & 0x08U) != 0U && info.alpha)
    {
        addComponent(QStringLiteral("A"), QColor(100, 100, 100), 3);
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
    // Gray from 8-bit RGB is rounded to 8 bits; gray from float components
    // keeps the component precision.
    field.bitsPerSample = static_cast<std::uint8_t>(
        channel.kind == SampleChannel::Kind::Gray && !isMonoImage(image)
                && !hasQImageFloatColorComponents(image)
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

[[nodiscard]] MeasurementFieldDescriptor rangeFieldDescriptor(const RangeFrame& frame,
                                                               const RangeFrameChannel channel,
                                                               const GraphicsLengthUnit outputUnit)
{
    MeasurementFieldDescriptor field;
    switch (channel)
    {
    case RangeFrameChannel::Range:
        field = frame.rangeField;
        break;
    case RangeFrameChannel::Intensity:
        field = frame.intensityField;
        break;
    case RangeFrameChannel::Confidence:
        field = frame.confidenceField;
        break;
    }

    if (!field.isValid())
    {
        field.id = channel == RangeFrameChannel::Range
            ? "range"
            : (channel == RangeFrameChannel::Intensity ? "intensity" : "confidence");
        field.displayName = rangeChannelName(channel).toStdString();
        field.sampleKind = MeasurementSampleKind::GridSample;
    }

    if (channel == RangeFrameChannel::Range)
    {
        field.domain = MeasurementValueDomain::Calibrated;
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

[[nodiscard]] MeasurementFieldDescriptor meanField(
    const MeasurementFieldDescriptor& sourceField)
{
    MeasurementFieldDescriptor field = sourceField;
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
    double distance = 0.0;
    for (int index = 0; index < samples.size(); ++index)
    {
        if (index > 0)
        {
            distance += std::hypot(
                static_cast<double>(samples[index].x() - samples[index - 1].x()),
                static_cast<double>(samples[index].y() - samples[index - 1].y()));
        }
        distances.push_back(distance);
    }
    return distances;
}

[[nodiscard]] double monoValueAt(const QImage& image, const int x, const int y)
{
    if (image.format() == QImage::Format_Grayscale16)
    {
        const auto* line = reinterpret_cast<const quint16*>(image.constScanLine(y));
        return static_cast<double>(line[x]);
    }

    return static_cast<double>(qGray(image.pixel(x, y)));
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
            // qGray() weights without its 8-bit rounding, so a float gray
            // image reads back its own value.
            return (11.0 * components[0] + 16.0 * components[1] + 5.0 * components[2]) / 32.0;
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
        return qGray(color.rgb());
    }
}

/** @brief Returns one exact native image field value at a source pixel. */
[[nodiscard]] double nativeValueAt(const GraphicsImage& image,
                                   const int x,
                                   const int y,
                                   const SampleChannel& channel) noexcept
{
    if (!image.isValid() || x < 0 || y < 0 || x >= image.width || y >= image.height)
    {
        return std::numeric_limits<double>::quiet_NaN();
    }

    const NativeImageFormatInfo info = nativeImageFormatInfo(image.pixelFormat);
    if (info.componentBits <= 0)
    {
        return std::numeric_limits<double>::quiet_NaN();
    }

    if (info.ycbcr)
    {
        return static_cast<double>(nativeYuvComponent(image, x, y, channel.kind));
    }

    if (channel.kind == SampleChannel::Kind::Gray)
    {
        const std::uint32_t red = readNativeComponent(
            image, info, x, y, nativeRgbComponentIndex(info, 0));
        const std::uint32_t green = readNativeComponent(
            image, info, x, y, nativeRgbComponentIndex(info, 1));
        const std::uint32_t blue = readNativeComponent(
            image, info, x, y, nativeRgbComponentIndex(info, 2));
        return (299.0 * static_cast<double>(red)
                + 587.0 * static_cast<double>(green)
                + 114.0 * static_cast<double>(blue))
            / 1000.0;
    }

    const int componentIndex = info.monochrome || info.bayer || info.biColor
        ? 0
        : static_cast<int>(nativeRgbComponentIndex(info, channel.index));
    return static_cast<double>(readNativeComponent(image, info, x, y, componentIndex));
}

/** @brief Returns the representable histogram range for a decoded image field. */
[[nodiscard]] std::pair<double, double> fixedHistogramRange(const QImage& image, const SampleChannel& channel)
{
    if (isMonoImage(image) || channel.name == QStringLiteral("Gray"))
    {
        if (image.format() == QImage::Format_Grayscale16)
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
    std::variant<QImage, GraphicsImage> payload;
    QVector<SampleChannel> channels;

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
        return std::get<GraphicsImage>(payload).isValid();
    }

    /** @brief Returns the source width in pixels. */
    [[nodiscard]] int width() const noexcept
    {
        if (const auto* image = std::get_if<QImage>(&payload))
        {
            return image->width();
        }
        return std::get<GraphicsImage>(payload).width;
    }

    /** @brief Returns the source height in pixels. */
    [[nodiscard]] int height() const noexcept
    {
        if (const auto* image = std::get_if<QImage>(&payload))
        {
            return image->height();
        }
        return std::get<GraphicsImage>(payload).height;
    }

    /** @brief Reads one channel value without changing the source representation. */
    [[nodiscard]] double valueAt(const int x,
                                 const int y,
                                 const SampleChannel& channel) const noexcept
    {
        if (const auto* image = std::get_if<QImage>(&payload))
        {
            return ::valueAt(*image, x, y, channel);
        }
        return nativeValueAt(std::get<GraphicsImage>(payload), x, y, channel);
    }

    /** @brief Reports whether channel values are read from float components. */
    [[nodiscard]] bool hasFloatComponents() const noexcept
    {
        const auto* image = std::get_if<QImage>(&payload);
        return image != nullptr && hasQImageFloatColorComponents(*image);
    }

    /** @brief Returns the exact representable range used to construct histogram bins. */
    [[nodiscard]] std::pair<double, double> histogramRange(
        const SampleChannel& channel) const noexcept
    {
        if (const auto* image = std::get_if<QImage>(&payload))
        {
            return fixedHistogramRange(*image, channel);
        }

        const NativeImageFormatInfo info = nativeImageFormatInfo(
            std::get<GraphicsImage>(payload).pixelFormat);
        const int bits = nativeSampleBits(std::get<GraphicsImage>(payload), info);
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

    // A derived grayscale view applies a weighted RGB conversion and therefore
    // must not be advertised as one-to-one source-code bins even though its
    // result is numerically integral after rounding.
    if (channel.kind == SampleChannel::Kind::Gray)
    {
        const auto* image = std::get_if<QImage>(&source.payload);
        return image != nullptr && isMonoImage(*image)
            && !hasQImageFloatColorComponents(*image);
    }
    if (const auto* image = std::get_if<QImage>(&source.payload))
    {
        return !hasQImageFloatColorComponents(*image);
    }
    return true;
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
[[nodiscard]] MeasurementFieldDescriptor imageAggregateField(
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
        const NativeImageFormatInfo info = nativeImageFormatInfo(
            std::get<GraphicsImage>(source.payload).pixelFormat);
        bits = nativeSampleBits(std::get<GraphicsImage>(source.payload), info);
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
    }
    return source;
}

/** @brief Wraps a native payload, decoding only compressed JPEG input when required. */
[[nodiscard]] ImageAnalysisSource makeImageAnalysisSource(
    const GraphicsImage& image,
    const ImageColorView& view)
{
    if (image.pixelFormat == GraphicsImagePixelFormat::Jpeg
        && image.data() != nullptr
        && image.size > 0U
        && image.size <= static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        const QImage decoded = QImage::fromData(
            reinterpret_cast<const uchar*>(image.data()),
            static_cast<int>(image.size),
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

void appendStatisticsFromValues(AnalysisData& data,
                                const QString& name,
                                const MeasurementFieldDescriptor& field,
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

void appendStatistics(AnalysisData& data, const AnalysisSeries& series)
{
    appendStatisticsFromValues(data, series.name, series.field, series.y);
}

[[nodiscard]] AnalysisData buildLineProfile(const ImageAnalysisSource& source,
                                            const AnalysisRequest& request)
{
    AnalysisData data;
    data.mode = AnalysisMode::LineProfile;
    data.title = QStringLiteral("Line Profile");
    data.region = request.region;

    const QRect roi(0, 0, source.width(), source.height());
    if (roi.isEmpty())
    {
        return data;
    }

    QLine line = request.region.line;
    if (line.isNull())
    {
        const int y = roi.center().y();
        line = QLine(roi.left(), y, roi.right(), y);
    }
    else
    {
        line = QLine(
            QPoint(std::clamp(line.x1(), 0, source.width() - 1),
                   std::clamp(line.y1(), 0, source.height() - 1)),
            QPoint(std::clamp(line.x2(), 0, source.width() - 1),
                   std::clamp(line.y2(), 0, source.height() - 1)));
    }
    data.region.line = line;

    const QVector<QPoint> samples = lineSamples(line, source.width(), source.height());
    if (samples.isEmpty())
    {
        return data;
    }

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
    const QVector<double> pathDistances = cumulativePixelDistances(samples);
    for (const SampleChannel& channel : channels)
    {
        AnalysisSeries series;
        series.name = channel.name;
        series.color = channel.color;
        series.field = channel.field;
        series.x.reserve(samples.size());
        series.y.reserve(samples.size());

        for (int index = 0; index < samples.size(); ++index)
        {
            const QPoint& point = samples[index];
            series.x.push_back(pathDistances[index]);
            series.y.push_back(source.valueAt(point.x(), point.y(), channel));
        }

        appendStatistics(data, series);
        data.series.push_back(series);
    }

    return data;
}

[[nodiscard]] AnalysisData buildLineProfile(const RangeFrame& frame,
                                         const RangeFrameChannel channel,
                                         const AnalysisRequest& request,
                                         const GraphicsLengthUnit outputUnit)
{
    AnalysisData data;
    data.mode = AnalysisMode::LineProfile;
    data.title = QStringLiteral("Line Profile");
    const MeasurementFieldDescriptor sourceField = rangeFieldDescriptor(frame, channel, outputUnit);
    data.yField = sourceField;
    data.yLabel = QString::fromStdString(sourceField.displayName);
    if (channel == RangeFrameChannel::Range)
    {
        data.yUnit = outputUnit;
        data.statisticsUnit = outputUnit;
    }
    data.region = request.region;

    if (!frame.isValid())
    {
        return data;
    }

    const QRect roi = rangeFrameRect(frame);
    if (roi.isEmpty())
    {
        return data;
    }

    QLine line = request.region.line;
    if (line.isNull())
    {
        const int y = roi.center().y();
        line = QLine(roi.left(), y, roi.right(), y);
    }
    else
    {
        line = QLine(clampRangeFramePoint(frame, line.p1()), clampRangeFramePoint(frame, line.p2()));
    }

    const QVector<QPoint> samples = lineSamples(line, frame.width, frame.height);
    if (samples.isEmpty())
    {
        return data;
    }

    bool usePhysicalAxis = frame.hasPhysicalXY();
    QVector<std::optional<QPointF>> physicalCoordinates;
    if (usePhysicalAxis)
    {
        physicalCoordinates.reserve(samples.size());
        for (const QPoint& point : samples)
        {
            physicalCoordinates.push_back(rangeXYAt(frame, point, outputUnit));
            if (!physicalCoordinates.back().has_value())
            {
                usePhysicalAxis = false;
            }
        }
    }

    data.xField = rangePathField(usePhysicalAxis, outputUnit);
    data.xLabel = QString::fromStdString(data.xField.displayName);
    if (usePhysicalAxis)
    {
        data.xUnit = outputUnit;

        const std::optional<QPointF> start = rangeXYAt(frame, line.p1(), outputUnit);
        const std::optional<QPointF> end = rangeXYAt(frame, line.p2(), outputUnit);
        if (start.has_value() && end.has_value())
        {
            data.lineCoordinateUnit = outputUnit;
            data.lineStartCoordinate = start;
            data.lineEndCoordinate = end;
        }
    }
    data.region.line = line;

    AnalysisSeries series;
    series.name = rangeChannelName(channel);
    series.color = QColor(40, 40, 40);
    series.field = sourceField;
    series.x.reserve(samples.size());
    series.y.reserve(samples.size());

    StatisticsAccumulator accumulator;
    double pathDistance = 0.0;
    std::optional<QPointF> previousPhysical;
    for (int index = 0; index < samples.size(); ++index)
    {
        const QPoint& point = samples[index];
        if (usePhysicalAxis)
        {
            const QPointF& physical = *physicalCoordinates[index];
            if (previousPhysical.has_value())
            {
                pathDistance += std::hypot(physical.x() - previousPhysical->x(),
                                           physical.y() - previousPhysical->y());
            }
            previousPhysical = physical;
        }
        else if (index > 0)
        {
            pathDistance += std::hypot(
                static_cast<double>(point.x() - samples[index - 1].x()),
                static_cast<double>(point.y() - samples[index - 1].y()));
        }

        series.x.push_back(pathDistance);
        const auto value = rangeChannelValueAt(frame, channel, point.x(), point.y(), outputUnit);
        accumulator.add(value);
        series.y.push_back(value.value_or(std::numeric_limits<double>::quiet_NaN()));
    }

    data.statistics.push_back(accumulator.toStatistics(series.name, sourceField));
    data.series.push_back(series);
    return data;
}

/**
 * @brief Gives a constant observed value a finite histogram window.
 *
 * @details A constant field is still a valid measurement, so its one occupied
 *          bin stays visible instead of producing an empty plot. The window is
 *          centered on @p value where representable.
 * @return False when no finite, non-empty window exists.
 */
[[nodiscard]] bool centeredConstantWindow(const double value, double& minimum, double& maximum) noexcept
{
    const double halfSpan = std::max(0.5, std::abs(value) * 0.5);
    minimum = value - halfSpan;
    maximum = value + halfSpan;
    if (!std::isfinite(minimum) || !std::isfinite(maximum) || !(maximum > minimum))
    {
        if (value > 0.0)
        {
            minimum = value * 0.5;
            maximum = value;
        }
        else
        {
            minimum = value;
            maximum = value * 0.5;
        }
    }
    const double span = maximum - minimum;
    return std::isfinite(span) && span > 0.0;
}

[[nodiscard]] AnalysisData buildHistogram(const ImageAnalysisSource& source,
                                          const AnalysisRequest& request)
{
    AnalysisData data;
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
        const bool floatChannel = !integerChannel && source.hasFloatComponents();
        const bool statisticsPrecomputed = wideIntegerChannel || floatChannel;
        StatisticsAccumulator accumulator;
        if (statisticsPrecomputed)
        {
            // Every visited sample is an observation; a non-finite one is
            // counted as invalid (total but not count), never dropped.
            visitAnalysisSamples(request.region, source.width(), source.height(),
                                 [&source, &channel, &accumulator](
                                     const QPoint& point, const int, const int)
            {
                accumulator.add(source.valueAt(point.x(), point.y(), channel));
            });
            if (accumulator.count <= 0)
            {
                if (accumulator.total > 0U)
                {
                    data.statistics.push_back(accumulator.toStatistics(channel.name, channel.field));
                }
                continue;
            }
        }

        double histogramMinimum = minimum;
        double histogramMaximum = rangeMaximum;
        int observedExactBinCount = 0;
        bool observedDomain = wideIntegerChannel;
        if (floatChannel
            && (accumulator.minimum < minimum || accumulator.maximum > rangeMaximum))
        {
            // D6: keep the declared [0, 1] bins only when every finite sample
            // lies inside it; otherwise bin the observed finite range.
            histogramMinimum = accumulator.minimum;
            histogramMaximum = accumulator.maximum;
            if (!(histogramMaximum > histogramMinimum)
                && !centeredConstantWindow(histogramMinimum, histogramMinimum, histogramMaximum))
            {
                continue;
            }
            observedDomain = true;
        }
        if (wideIntegerChannel)
        {
            const double observedSpan = accumulator.maximum - accumulator.minimum + 1.0;
            const bool integralBounds = std::isfinite(observedSpan)
                && observedSpan >= 1.0
                && std::floor(accumulator.minimum) == accumulator.minimum
                && std::floor(accumulator.maximum) == accumulator.maximum;
            if (integralBounds && observedSpan <= 65536.0)
            {
                observedExactBinCount = static_cast<int>(observedSpan);
                histogramMinimum = accumulator.minimum;
                histogramMaximum = accumulator.maximum;
            }
            else
            {
                // A wide integer domain cannot be materialized one code per
                // bin. Keep the observed domain and aggregate it explicitly;
                // the output is still an exact count of source samples.
                histogramMinimum = accumulator.minimum;
                histogramMaximum = accumulator.maximum;
            }
        }

        const int exactBinCount = denseExactBinCount > 0
            ? denseExactBinCount
            : observedExactBinCount;
        const bool useDiscreteBins = (request.histogramBinMode == HistogramBinMode::Exact
                                      || request.histogramBinMode == HistogramBinMode::Automatic)
            && exactBinCount > 0;
        int bins = std::clamp(request.bins, 1, 65536);
        double width = 0.0;
        bool discreteBins = false;

        if (useDiscreteBins)
        {
            bins = exactBinCount;
            width = 1.0;
            histogramMinimum -= 0.5;
            histogramMaximum += 0.5;
            discreteBins = true;
        }
        else if (request.histogramBinMode == HistogramBinMode::Width
                 && std::isfinite(request.histogramBinWidth)
                 && request.histogramBinWidth > 0.0)
        {
            width = request.histogramBinWidth;
            histogramMinimum = std::floor(histogramMinimum / width) * width;
            // Integral codes occupy [code, code + 1); a continuous field ends
            // at its representable maximum.
            const double domainSpan = histogramMaximum - histogramMinimum
                + (integerChannel ? 1.0 : 0.0);
            const double requiredBinsReal = std::ceil(domainSpan / width);
            const int requiredBins = requiredBinsReal >= 65536.0
                ? 65536
                : std::max(1, static_cast<int>(requiredBinsReal));
            bins = std::min(65536, requiredBins);
            if (requiredBinsReal >= 65536.0)
            {
                width = domainSpan / static_cast<double>(bins);
            }
        }
        else
        {
            // The declared or observed domain chosen above; integral codes
            // occupy [code, code + 1).
            const double domainSpan = histogramMaximum - histogramMinimum
                + (integerChannel ? 1.0 : 0.0);
            width = domainSpan / static_cast<double>(bins);
        }

        if (!std::isfinite(width) || width <= 0.0)
        {
            continue;
        }
        AnalysisSeries series;
        series.name = channel.name;
        series.color = channel.color;
        series.field = channel.field;
        series.x.resize(bins);
        series.y.fill(0.0, bins);
        series.binEdges.resize(bins + 1);
        series.binCounts.fill(0U, bins);
        series.hasExactBins = true;
        series.hasIntegralSourceValues = integerChannel;
        series.hasDiscreteUnitBins = discreteBins;
        series.hasObservedDomain = observedDomain;

        for (int bin = 0; bin <= bins; ++bin)
        {
            series.binEdges[bin] = histogramMinimum + static_cast<double>(bin) * width;
            if (bin < bins)
            {
                series.x[bin] = series.binEdges[bin] + width * 0.5;
            }
        }

        visitAnalysisSamples(request.region, source.width(), source.height(),
                             [&source,
                              &channel,
                              &accumulator,
                              &series,
                              histogramMinimum,
                              width,
                              bins,
                              statisticsPrecomputed](const QPoint& point, const int, const int)
        {
            const double value = source.valueAt(point.x(), point.y(), channel);
            if (!statisticsPrecomputed)
            {
                // Counts the observation; only a finite value is reduced.
                accumulator.add(value);
            }
            if (!std::isfinite(value))
            {
                return;
            }

            // Clamp in floating point: converting an out-of-range quotient to
            // int is undefined behavior.
            const double normalized = std::clamp(
                (value - histogramMinimum) / width,
                0.0,
                static_cast<double>(bins - 1));
            ++series.binCounts[static_cast<int>(normalized)];
        });

        for (int bin = 0; bin < bins; ++bin)
        {
            series.y[bin] = static_cast<double>(series.binCounts[bin]);
        }

        if (accumulator.count <= 0)
        {
            // Report an all-invalid ROI instead of dropping the channel.
            if (accumulator.total > 0U)
            {
                data.statistics.push_back(accumulator.toStatistics(series.name, series.field));
            }
            continue;
        }

        if (!series.x.isEmpty())
        {
            if (!data.hasXRange)
            {
                data.minX = series.binEdges.front();
                data.maxX = series.binEdges.back();
                data.hasXRange = true;
            }
            else
            {
                data.minX = std::min(data.minX, series.binEdges.front());
                data.maxX = std::max(data.maxX, series.binEdges.back());
            }
        }

        data.statistics.push_back(accumulator.toStatistics(series.name, series.field));
        data.series.push_back(series);
    }

    return data;
}

[[nodiscard]] AnalysisData buildHistogram(const RangeFrame& frame,
                                          const RangeFrameChannel channel,
                                          const AnalysisRequest& request,
                                          const GraphicsLengthUnit outputUnit)
{
    AnalysisData data;
    data.mode = request.mode;
    data.title = QStringLiteral("Histogram");
    const MeasurementFieldDescriptor sourceField = rangeFieldDescriptor(frame, channel, outputUnit);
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

    StatisticsAccumulator accumulator;
    visitAnalysisSamples(request.region, frame.width, frame.height,
                         [&frame, channel, outputUnit, &accumulator](
                             const QPoint& point, const int, const int)
    {
        const auto value = rangeChannelValueAt(frame,
                                               channel,
                                               point.x(),
                                               point.y(),
                                               outputUnit);
        accumulator.add(value);
    });

    if (accumulator.count <= 0)
    {
        if (accumulator.total > 0U)
        {
            data.statistics.push_back(accumulator.toStatistics(
                QString::fromStdString(sourceField.displayName), sourceField));
        }
        return data;
    }

    const bool customWidth = request.histogramBinMode == HistogramBinMode::Width
        && std::isfinite(request.histogramBinWidth)
        && request.histogramBinWidth > 0.0;
    double width = request.histogramBinWidth;
    if (customWidth && request.histogramBinUnit.has_value()
        && *request.histogramBinUnit != outputUnit)
    {
        width = convertGraphicsLength(width, *request.histogramBinUnit, outputUnit);
    }

    double minimum = accumulator.minimum;
    double maximum = accumulator.maximum;
    int bins = std::clamp(request.bins, 2, 65536);
    double span = maximum - minimum;
    if (customWidth && std::isfinite(width) && width > 0.0)
    {
        minimum = std::floor(minimum / width) * width;
        const double distance = std::max(0.0, maximum - minimum);
        const double requiredBinsReal = std::ceil(distance / width);
        const int requiredBins = requiredBinsReal >= 65536.0
            ? 65536
            : std::max(1, static_cast<int>(requiredBinsReal));
        bins = requiredBins;
        maximum = minimum + static_cast<double>(bins) * width;
        if (maximum < accumulator.maximum)
        {
            if (bins < 65536)
            {
                maximum += width;
                ++bins;
            }
            else
            {
                maximum = std::nextafter(accumulator.maximum,
                                         std::numeric_limits<double>::infinity());
            }
        }
        span = maximum - minimum;
        if (requiredBinsReal >= 65536.0 && bins > 0)
        {
            // If the safe bin-count ceiling was reached, expose the actual
            // width used by the edges rather than silently claiming the
            // requested resolution.
            width = span / static_cast<double>(bins);
        }
    }
    else if (!std::isfinite(span) || span <= 0.0 || qFuzzyCompare(minimum, maximum))
    {
        if (!centeredConstantWindow(minimum, minimum, maximum))
        {
            return data;
        }
        span = maximum - minimum;
        width = span / static_cast<double>(bins);
    }
    else
    {
        width = span / static_cast<double>(bins);
    }

    AnalysisSeries series;
    series.name = QString::fromStdString(sourceField.displayName);
    series.color = QColor(40, 40, 40);
    series.field = sourceField;
    series.x.resize(bins);
    series.y.fill(0.0, bins);
    series.binEdges.resize(bins + 1);
    series.binCounts.fill(0U, bins);
    series.hasExactBins = true;
    // Range fields have no declared domain; their bins span observed values.
    series.hasObservedDomain = true;

    if (!std::isfinite(width) || width <= 0.0)
    {
        return data;
    }
    for (int bin = 0; bin <= bins; ++bin)
    {
        series.binEdges[bin] = minimum + static_cast<double>(bin) * width;
        if (bin < bins)
        {
            series.x[bin] = series.binEdges[bin] + width * 0.5;
        }
    }

    visitAnalysisSamples(request.region, frame.width, frame.height,
                         [&frame, channel, outputUnit, &series, minimum, width, bins](
                             const QPoint& point, const int, const int)
    {
        const auto value = rangeChannelValueAt(frame,
                                               channel,
                                               point.x(),
                                               point.y(),
                                               outputUnit);
        if (!value.has_value())
        {
            return;
        }

        const double normalized = (*value - minimum) / width;
        if (!std::isfinite(normalized))
        {
            return;
        }
        int bin = static_cast<int>(std::clamp(normalized,
                                               0.0,
                                               static_cast<double>(bins - 1)));
        ++series.binCounts[bin];
    });

    for (int bin = 0; bin < bins; ++bin)
    {
        series.y[bin] = static_cast<double>(series.binCounts[bin]);
    }

    data.minX = series.binEdges.front();
    data.maxX = series.binEdges.back();
    data.hasXRange = true;
    data.statistics.push_back(accumulator.toStatistics(series.name, series.field));
    data.series.push_back(series);
    return data;
}

[[nodiscard]] AnalysisData buildProjectionProfile(const ImageAnalysisSource& source,
                                                  const AnalysisRequest& request)
{
    AnalysisData data;
    data.mode = request.mode;
    data.title = QStringLiteral("Projection");
    data.region = request.region;

    if (!source.isValid())
    {
        return data;
    }

    const QVector<RectanglePixelSample> samples = rectangleSamples(
        request.region, source.width(), source.height());
    if (samples.isEmpty())
    {
        return data;
    }

    const double rectangleWidth = rectangleWidthForSource(request.region, source.width());
    const double rectangleHeight = rectangleHeightForSource(request.region, source.height());
    const int columnCount = std::max(1, static_cast<int>(std::ceil(rectangleWidth)));
    const int rowCount = std::max(1, static_cast<int>(std::ceil(rectangleHeight)));

    const QVector<SampleChannel>& channels = source.channels;
    data.hasExactSourceSampleCounts = true;
    data.sourceSampleTotal = static_cast<std::uint64_t>(samples.size())
        * static_cast<std::uint64_t>(channels.size());
    data.xField = imageRoiAxisField(true);
    data.projectionYField = imageRoiAxisField(false);
    data.xLabel = QString::fromStdString(data.xField.displayName);
    const MeasurementFieldDescriptor sourceField = imageAggregateField(source);
    data.yField = meanField(sourceField);
    data.yLabel = QString::fromStdString(data.yField.displayName);
    for (const SampleChannel& channel : channels)
    {
        QVector<double> xSums(columnCount, 0.0);
        QVector<double> ySums(rowCount, 0.0);
        QVector<int> xCounts(columnCount, 0);
        QVector<int> yCounts(rowCount, 0);
        QVector<int> xTotals(columnCount, 0);
        QVector<int> yTotals(rowCount, 0);
        for (const RectanglePixelSample& sample : samples)
        {
            ++xTotals[sample.column];
            ++yTotals[sample.row];
            const double value = source.valueAt(sample.point.x(), sample.point.y(), channel);
            if (!std::isfinite(value))
            {
                continue;
            }
            ++data.sourceSampleValid;
            xSums[sample.column] += value;
            ySums[sample.row] += value;
            ++xCounts[sample.column];
            ++yCounts[sample.row];
        }

        AnalysisSeries xSeries;
        xSeries.name = QStringLiteral("%1 X").arg(channel.name);
        xSeries.color = channel.color;
        xSeries.role = AnalysisSeriesRole::ProjectionX;
        xSeries.field = channel.field;
        xSeries.x.reserve(columnCount);
        xSeries.y.reserve(columnCount);
        xSeries.sampleCounts.reserve(columnCount);
        xSeries.totalSampleCounts.reserve(columnCount);
        for (int column = 0; column < columnCount; ++column)
        {
            xSeries.x.push_back(static_cast<double>(column) + 0.5);
            xSeries.y.push_back(xCounts[column] > 0
                                    ? xSums[column] / static_cast<double>(xCounts[column])
                                    : std::numeric_limits<double>::quiet_NaN());
            xSeries.sampleCounts.push_back(static_cast<std::uint64_t>(xCounts[column]));
            xSeries.totalSampleCounts.push_back(static_cast<std::uint64_t>(xTotals[column]));
        }

        AnalysisSeries ySeries;
        ySeries.name = QStringLiteral("%1 Y").arg(channel.name);
        ySeries.color = channel.color.lighter(135);
        ySeries.role = AnalysisSeriesRole::ProjectionY;
        ySeries.field = channel.field;
        ySeries.x.reserve(rowCount);
        ySeries.y.reserve(rowCount);
        ySeries.sampleCounts.reserve(rowCount);
        ySeries.totalSampleCounts.reserve(rowCount);
        for (int row = 0; row < rowCount; ++row)
        {
            ySeries.x.push_back(static_cast<double>(row) + 0.5);
            ySeries.y.push_back(yCounts[row] > 0
                                    ? ySums[row] / static_cast<double>(yCounts[row])
                                    : std::numeric_limits<double>::quiet_NaN());
            ySeries.sampleCounts.push_back(static_cast<std::uint64_t>(yCounts[row]));
            ySeries.totalSampleCounts.push_back(static_cast<std::uint64_t>(yTotals[row]));
        }

        appendStatistics(data, xSeries);
        appendStatistics(data, ySeries);
        data.series.push_back(xSeries);
        data.series.push_back(ySeries);
    }

    return data;
}

[[nodiscard]] AnalysisData buildProjectionProfile(const RangeFrame& frame,
                                                  const RangeFrameChannel channel,
                                                  const AnalysisRequest& request,
                                                  const GraphicsLengthUnit outputUnit)
{
    AnalysisData data;
    data.mode = request.mode;
    data.title = QStringLiteral("Projection");
    const MeasurementFieldDescriptor sourceField = rangeFieldDescriptor(frame, channel, outputUnit);
    data.yField = meanField(sourceField);
    data.yLabel = QString::fromStdString(data.yField.displayName);
    if (channel == RangeFrameChannel::Range)
    {
        data.yUnit = outputUnit;
        data.statisticsUnit = outputUnit;
    }
    data.region = request.region;

    const QVector<RectanglePixelSample> samples = rectangleSamples(
        request.region, frame.width, frame.height);
    if (samples.isEmpty())
    {
        return data;
    }

    const QPointF center = rectangleCenterForSource(request.region, frame.width, frame.height);
    const double rectangleWidth = rectangleWidthForSource(request.region, frame.width);
    const double rectangleHeight = rectangleHeightForSource(request.region, frame.height);
    const int columnCount = std::max(1, static_cast<int>(std::ceil(rectangleWidth)));
    const int rowCount = std::max(1, static_cast<int>(std::ceil(rectangleHeight)));
    QVector<double> xSums(columnCount, 0.0);
    QVector<double> ySums(rowCount, 0.0);
    QVector<int> xCounts(columnCount, 0);
    QVector<int> yCounts(rowCount, 0);
    QVector<int> xTotals(columnCount, 0);
    QVector<int> yTotals(rowCount, 0);
    QVector<double> xCoordinateSums(columnCount, 0.0);
    QVector<double> yCoordinateSums(rowCount, 0.0);
    QVector<int> xCoordinateCounts(columnCount, 0);
    QVector<int> yCoordinateCounts(rowCount, 0);
    data.hasExactSourceSampleCounts = true;
    data.sourceSampleTotal = static_cast<std::uint64_t>(samples.size());

    for (const RectanglePixelSample& sample : samples)
    {
        ++xTotals[sample.column];
        ++yTotals[sample.row];
        if (frame.hasPhysicalXY())
        {
            const std::optional<double> xCoordinate = rangeLocalAxisValue(
                frame, request.region, sample.point, true, outputUnit);
            const std::optional<double> yCoordinate = rangeLocalAxisValue(
                frame, request.region, sample.point, false, outputUnit);
            if (xCoordinate.has_value())
            {
                xCoordinateSums[sample.column] += *xCoordinate;
                ++xCoordinateCounts[sample.column];
            }
            if (yCoordinate.has_value())
            {
                yCoordinateSums[sample.row] += *yCoordinate;
                ++yCoordinateCounts[sample.row];
            }
        }

        const auto value = rangeChannelValueAt(frame,
                                               channel,
                                               sample.point.x(),
                                               sample.point.y(),
                                               outputUnit);
        if (!value.has_value())
        {
            continue;
        }
        ++data.sourceSampleValid;

        xSums[sample.column] += *value;
        ySums[sample.row] += *value;
        ++xCounts[sample.column];
        ++yCounts[sample.row];

    }

    bool usePhysicalAxes = frame.hasPhysicalXY();
    if (usePhysicalAxes)
    {
        for (int column = 0; column < columnCount; ++column)
        {
            if (xTotals[column] > 0 && xCoordinateCounts[column] != xTotals[column])
            {
                usePhysicalAxes = false;
                break;
            }
        }
        for (int row = 0; usePhysicalAxes && row < rowCount; ++row)
        {
            if (yTotals[row] > 0 && yCoordinateCounts[row] != yTotals[row])
            {
                usePhysicalAxes = false;
            }
        }
    }
    if (usePhysicalAxes)
    {
        const auto normalizePhysicalCoordinates = [](QVector<double>& coordinateSums,
                                                     const QVector<int>& coordinateCounts)
        {
            int firstIndex = -1;
            int secondIndex = -1;
            for (int index = 0; index < coordinateCounts.size(); ++index)
            {
                if (coordinateCounts[index] <= 0)
                {
                    continue;
                }
                if (firstIndex < 0)
                {
                    firstIndex = index;
                }
                else
                {
                    secondIndex = index;
                    break;
                }
            }

            if (firstIndex < 0)
            {
                return;
            }

            const double firstValue = coordinateSums[firstIndex]
                / static_cast<double>(coordinateCounts[firstIndex]);
            const double secondValue = secondIndex >= 0
                ? coordinateSums[secondIndex] / static_cast<double>(coordinateCounts[secondIndex])
                : firstValue;
            const double spacing = secondIndex >= 0
                ? std::abs(secondValue - firstValue) * 0.5
                : 0.0;
            for (int index = 0; index < coordinateCounts.size(); ++index)
            {
                if (coordinateCounts[index] <= 0)
                {
                    continue;
                }
                const double value = coordinateSums[index]
                    / static_cast<double>(coordinateCounts[index]);
                coordinateSums[index] = (value - firstValue + spacing)
                    * static_cast<double>(coordinateCounts[index]);
            }
        };

        data.xUnit = outputUnit;
        normalizePhysicalCoordinates(xCoordinateSums, xCoordinateCounts);
        normalizePhysicalCoordinates(yCoordinateSums, yCoordinateCounts);
    }
    data.xField = rangeRoiAxisField(true, usePhysicalAxes, outputUnit);
    data.projectionYField = rangeRoiAxisField(false, usePhysicalAxes, outputUnit);
    data.xLabel = QString::fromStdString(data.xField.displayName);

    AnalysisSeries xSeries;
    xSeries.name = QStringLiteral("%1 X").arg(QString::fromStdString(sourceField.displayName));
    xSeries.color = QColor(40, 40, 40);
    xSeries.role = AnalysisSeriesRole::ProjectionX;
    xSeries.field = sourceField;
    xSeries.x.reserve(columnCount);
    xSeries.y.reserve(columnCount);
    xSeries.sampleCounts.reserve(columnCount);
    xSeries.totalSampleCounts.reserve(columnCount);
    for (int column = 0; column < columnCount; ++column)
    {
        xSeries.x.push_back(usePhysicalAxes
                                ? (xCoordinateCounts[column] > 0
                                       ? xCoordinateSums[column]
                                           / static_cast<double>(xCoordinateCounts[column])
                                       : std::numeric_limits<double>::quiet_NaN())
                                : static_cast<double>(column) + 0.5);
        xSeries.y.push_back(xCounts[column] > 0
                                ? xSums[column] / static_cast<double>(xCounts[column])
                                : std::numeric_limits<double>::quiet_NaN());
        xSeries.sampleCounts.push_back(static_cast<std::uint64_t>(xCounts[column]));
        xSeries.totalSampleCounts.push_back(static_cast<std::uint64_t>(xTotals[column]));
    }

    AnalysisSeries ySeries;
    ySeries.name = QStringLiteral("%1 Y").arg(QString::fromStdString(sourceField.displayName));
    ySeries.color = QColor(95, 95, 95);
    ySeries.role = AnalysisSeriesRole::ProjectionY;
    ySeries.field = sourceField;
    ySeries.x.reserve(rowCount);
    ySeries.y.reserve(rowCount);
    ySeries.sampleCounts.reserve(rowCount);
    ySeries.totalSampleCounts.reserve(rowCount);
    for (int row = 0; row < rowCount; ++row)
    {
        ySeries.x.push_back(usePhysicalAxes
                                ? (yCoordinateCounts[row] > 0
                                       ? yCoordinateSums[row]
                                           / static_cast<double>(yCoordinateCounts[row])
                                       : std::numeric_limits<double>::quiet_NaN())
                                : static_cast<double>(row) + 0.5);
        ySeries.y.push_back(yCounts[row] > 0
                                ? ySums[row] / static_cast<double>(yCounts[row])
                                : std::numeric_limits<double>::quiet_NaN());
        ySeries.sampleCounts.push_back(static_cast<std::uint64_t>(yCounts[row]));
        ySeries.totalSampleCounts.push_back(static_cast<std::uint64_t>(yTotals[row]));
    }

    appendStatistics(data, xSeries);
    appendStatistics(data, ySeries);
    if (!xSeries.x.isEmpty())
    {
        data.series.push_back(xSeries);
    }
    if (!ySeries.x.isEmpty())
    {
        data.series.push_back(ySeries);
    }
    return data;
}

[[nodiscard]] AnalysisData buildMeasure(const ImageAnalysisSource& source,
                                        const AnalysisRequest& request)
{
    AnalysisData data;
    data.mode = request.mode;
    data.title = request.mode == AnalysisMode::Statistics
        ? QStringLiteral("Statistics")
        : QStringLiteral("Measure");
    data.region = request.region;

    const QVector<SampleChannel>& channels = source.channels;
    for (const SampleChannel& channel : channels)
    {
        const MeasurementFieldDescriptor field = channel.field;
        StatisticsAccumulator accumulator;
        visitAnalysisSamples(request.region, source.width(), source.height(),
                             [&source, &channel, &accumulator](const QPoint& point,
                                                              const int,
                                                              const int)
        {
            accumulator.add(source.valueAt(point.x(), point.y(), channel));
        });
        data.statistics.push_back(accumulator.toStatistics(channel.name, field));
    }

    return data;
}

[[nodiscard]] AnalysisData buildMeasure(const RangeFrame& frame,
                                         const RangeFrameChannel channel,
                                         const AnalysisRequest& request,
                                         const GraphicsLengthUnit outputUnit)
{
    AnalysisData data;
    data.mode = request.mode;
    data.title = request.mode == AnalysisMode::Statistics
        ? QStringLiteral("Statistics")
        : QStringLiteral("Measure");
    data.region = request.region;

    const MeasurementFieldDescriptor field = rangeFieldDescriptor(frame, channel, outputUnit);
    StatisticsAccumulator accumulator;
    visitAnalysisSamples(request.region, frame.width, frame.height,
                         [&frame, channel, outputUnit, &accumulator](const QPoint& point,
                                                                      const int,
                                                                      const int)
    {
        const auto value = rangeChannelValueAt(frame,
                                               channel,
                                               point.x(),
                                               point.y(),
                                               outputUnit);
        accumulator.add(value);
    });

    if (accumulator.total > 0U)
    {
        data.statistics.push_back(accumulator.toStatistics(
            QString::fromStdString(field.displayName), field));
        if (channel == RangeFrameChannel::Range)
        {
            data.statisticsUnit = outputUnit;
        }
    }
    return data;
}
}

QString AnalysisDataBuilder::unsupportedReason(const AnalysisRequest& request)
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

AnalysisData AnalysisDataBuilder::fromImage(const QImage& image, const AnalysisRequest& request)
{
    if (!unsupportedReason(request).isEmpty())
    {
        AnalysisData data;
        data.mode = request.mode;
        return data;
    }
    const ImageAnalysisSource source = makeImageAnalysisSource(image, request.colorView);
    if (!source.isValid())
    {
        AnalysisData data;
        data.mode = request.mode;
        return data;
    }

    switch (request.mode)
    {
    case AnalysisMode::LineProfile:
        return buildLineProfile(source, request);
    case AnalysisMode::Histogram:
        return buildHistogram(source, request);
    case AnalysisMode::ProjectionProfile:
        return buildProjectionProfile(source, request);
    case AnalysisMode::Statistics:
    case AnalysisMode::Measure:
        return buildMeasure(source, request);
    }

    AnalysisData data;
    data.mode = request.mode;
    return data;
}

AnalysisData AnalysisDataBuilder::fromGraphicsImage(
    const GraphicsImage& image,
    const AnalysisRequest& request)
{
    if (!unsupportedReason(request).isEmpty())
    {
        AnalysisData data;
        data.mode = request.mode;
        return data;
    }
    const ImageAnalysisSource source = makeImageAnalysisSource(image, request.colorView);
    if (!source.isValid())
    {
        AnalysisData data;
        data.mode = request.mode;
        return data;
    }

    switch (request.mode)
    {
    case AnalysisMode::LineProfile:
        return buildLineProfile(source, request);
    case AnalysisMode::Histogram:
        return buildHistogram(source, request);
    case AnalysisMode::ProjectionProfile:
        return buildProjectionProfile(source, request);
    case AnalysisMode::Statistics:
    case AnalysisMode::Measure:
        return buildMeasure(source, request);
    }

    AnalysisData data;
    data.mode = request.mode;
    return data;
}

AnalysisData AnalysisDataBuilder::fromRangeFrame(const RangeFrame& frame,
                                           const RangeFrameChannel channel,
                                           const AnalysisRequest& request,
                                           const GraphicsLengthDisplayUnit displayUnit)
{
    if (!unsupportedReason(request).isEmpty())
    {
        AnalysisData data;
        data.mode = request.mode;
        return data;
    }
    if (!frame.isValid())
    {
        AnalysisData data;
        data.mode = request.mode;
        return data;
    }

    const GraphicsLengthUnit outputUnit = resolveGraphicsLengthUnit(displayUnit, frame.lengthUnit);
    switch (request.mode)
    {
    case AnalysisMode::LineProfile:
        return buildLineProfile(frame, channel, request, outputUnit);
    case AnalysisMode::Histogram:
        return buildHistogram(frame, channel, request, outputUnit);
    case AnalysisMode::ProjectionProfile:
        return buildProjectionProfile(frame, channel, request, outputUnit);
    case AnalysisMode::Statistics:
    case AnalysisMode::Measure:
        return buildMeasure(frame, channel, request, outputUnit);
    }

    AnalysisData data;
    data.mode = request.mode;
    return data;
}
