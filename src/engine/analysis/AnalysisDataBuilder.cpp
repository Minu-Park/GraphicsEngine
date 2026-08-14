#include "AnalysisDataBuilder.h"

#include <QColor>
#include <QPoint>
#include <QRect>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace
{
struct SampleChannel
{
    QString name;
    QColor color;
    int index = 0;
};

struct StatisticsAccumulator
{
    int count = 0;
    double minimum = std::numeric_limits<double>::max();
    double maximum = std::numeric_limits<double>::lowest();
    double sum = 0.0;
    double sumSquares = 0.0;

    void add(const double value)
    {
        ++count;
        minimum = std::min(minimum, value);
        maximum = std::max(maximum, value);
        sum += value;
        sumSquares += value * value;
    }

    [[nodiscard]] AnalysisStatistics toStatistics(const QString& name) const
    {
        AnalysisStatistics stats;
        stats.name = name;
        stats.count = count;
        if (count <= 0)
        {
            return stats;
        }

        stats.minimum = minimum;
        stats.maximum = maximum;
        stats.mean = sum / static_cast<double>(count);
        const double variance = std::max(0.0, (sumSquares / static_cast<double>(count)) - (stats.mean * stats.mean));
        stats.stddev = std::sqrt(variance);
        return stats;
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
    if (!frame.validMask.empty() && frame.validMask[index] == 0U)
    {
        return std::nullopt;
    }

    if (channel == RangeFrameChannel::Range)
    {
        const float value = frame.worldZAt(index, outputUnit);
        return std::isfinite(value) ? std::optional<double>(static_cast<double>(value))
                                    : std::nullopt;
    }

    const std::vector<float>* values = nullptr;
    switch (channel)
    {
    case RangeFrameChannel::Range:
        return std::nullopt;
    case RangeFrameChannel::Intensity:
        values = &frame.intensity;
        break;
    case RangeFrameChannel::Confidence:
        values = &frame.confidence;
        break;
    }

    if (values == nullptr || values->empty() || index >= values->size() || !std::isfinite((*values)[index]))
    {
        return std::nullopt;
    }

    return static_cast<double>((*values)[index]);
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
        ? frame.worldXAt(index, x, outputUnit)
        : frame.worldYAt(index, y, outputUnit);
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
    const float x = frame.worldXAt(index, clamped.x(), outputUnit);
    const float y = frame.worldYAt(index, clamped.y(), outputUnit);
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

[[nodiscard]] bool isMonoImage(const QImage& image)
{
    return image.isGrayscale()
        || image.format() == QImage::Format_Grayscale16
        || image.format() == QImage::Format_Indexed8;
}

[[nodiscard]] QVector<SampleChannel> channelsForImage(const QImage& image, const ImageColorView& view)
{
    if (isMonoImage(image) || view.model == ColorLayerModel::Mono || view.model == ColorLayerModel::Grayscale)
    {
        return {{QStringLiteral("Gray"), QColor(40, 40, 40), 0}};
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

[[nodiscard]] double monoValueAt(const QImage& image, const int x, const int y)
{
    if (image.format() == QImage::Format_Grayscale16)
    {
        const auto* line = reinterpret_cast<const quint16*>(image.constScanLine(y));
        return static_cast<double>(line[x]);
    }

    return static_cast<double>(qGray(image.pixel(x, y)));
}

[[nodiscard]] double valueAt(const QImage& image,
                             const int x,
                             const int y,
                             const SampleChannel& channel)
{
    if (isMonoImage(image) || channel.name == QStringLiteral("Gray"))
    {
        return monoValueAt(image, x, y);
    }

    const QColor color = image.pixelColor(x, y);
    switch (channel.index)
    {
    case 0:
        return color.red();
    case 1:
        return color.green();
    case 2:
        return color.blue();
    case 3:
        return color.alpha();
    default:
        return qGray(color.rgb());
    }
}

[[nodiscard]] std::pair<double, double> fixedHistogramRange(const QImage& image, const SampleChannel& channel)
{
    if (isMonoImage(image) || channel.name == QStringLiteral("Gray"))
    {
        if (image.format() == QImage::Format_Grayscale16)
        {
            return std::pair<double, double>(0.0, 65535.0);
        }

        return std::pair<double, double>(0.0, 255.0);
    }

    return std::pair<double, double>(0.0, 255.0);
}

void appendStatisticsFromValues(AnalysisData& data, const QString& name, const QVector<double>& values)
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

    data.statistics.push_back(accumulator.toStatistics(name));
}

void appendStatistics(AnalysisData& data, const AnalysisSeries& series)
{
    appendStatisticsFromValues(data, series.name, series.y);
}

[[nodiscard]] AnalysisData buildLineProfile(const QImage& image, const AnalysisRequest& request)
{
    AnalysisData data;
    data.mode = AnalysisMode::LineProfile;
    data.title = QStringLiteral("Line Profile");
    data.yLabel = QStringLiteral("Value");
    data.region = request.region;

    const QRect roi = imageRect(image);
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
        line = QLine(clampImagePoint(image, line.p1()), clampImagePoint(image, line.p2()));
    }
    const bool useXCoordinate = std::abs(line.dx()) >= std::abs(line.dy());
    data.xLabel = useXCoordinate ? QStringLiteral("X") : QStringLiteral("Y");
    data.region.line = line;

    const QVector<QPoint> samples = lineSamples(line, image.width(), image.height());
    if (samples.isEmpty())
    {
        return data;
    }

    const QVector<SampleChannel> channels = channelsForImage(image, request.colorView);
    for (const SampleChannel& channel : channels)
    {
        AnalysisSeries series;
        series.name = channel.name;
        series.color = channel.color;
        series.x.reserve(samples.size());
        series.y.reserve(samples.size());

        for (const QPoint& point : samples)
        {
            const double axisValue = useXCoordinate
                ? static_cast<double>(point.x())
                : static_cast<double>(point.y());
            series.x.push_back(axisValue);
            series.y.push_back(valueAt(image, point.x(), point.y(), channel));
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
    data.yLabel = channel == RangeFrameChannel::Range
        ? QStringLiteral("Range")
        : rangeChannelName(channel);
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

    const bool useXCoordinate = std::abs(line.dx()) >= std::abs(line.dy());
    bool usePhysicalAxis = false;
    if (frame.xyCoordinateMode == RangeFrameXYCoordinateMode::Physical)
    {
        for (const QPoint& point : samples)
        {
            if (std::isfinite(rangeLineAxisValue(frame,
                                                 point.x(),
                                                 point.y(),
                                                 useXCoordinate,
                                                 outputUnit)))
            {
                usePhysicalAxis = true;
                break;
            }
        }
    }

    data.xLabel = usePhysicalAxis
        ? (useXCoordinate ? QStringLiteral("X") : QStringLiteral("Y"))
        : (useXCoordinate ? QStringLiteral("Pixel X") : QStringLiteral("Pixel Y"));
    if (usePhysicalAxis)
    {
        data.xUnit = outputUnit;

        const auto physicalPointAt = [&frame, &line, outputUnit](const QPoint& point)
            -> std::optional<QPointF>
        {
            const std::size_t index = static_cast<std::size_t>(point.y())
                * static_cast<std::size_t>(frame.width)
                + static_cast<std::size_t>(point.x());
            const float x = frame.worldXAt(index, point.x(), outputUnit);
            const float y = frame.worldYAt(index, point.y(), outputUnit);
            if (!std::isfinite(x) || !std::isfinite(y))
            {
                return std::nullopt;
            }
            return QPointF(static_cast<double>(x), static_cast<double>(y));
        };
        const std::optional<QPointF> start = physicalPointAt(line.p1());
        const std::optional<QPointF> end = physicalPointAt(line.p2());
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
    series.x.reserve(samples.size());
    series.y.reserve(samples.size());

    for (const QPoint& point : samples)
    {
        const auto value = rangeChannelValueAt(frame, channel, point.x(), point.y(), outputUnit);
        if (!value.has_value())
        {
            continue;
        }

        double axisValue = useXCoordinate
            ? static_cast<double>(point.x())
            : static_cast<double>(point.y());
        if (usePhysicalAxis)
        {
            axisValue = static_cast<double>(rangeLineAxisValue(
                frame,
                point.x(),
                point.y(),
                useXCoordinate,
                outputUnit));
            if (!std::isfinite(axisValue))
            {
                continue;
            }
        }
        series.x.push_back(axisValue);
        series.y.push_back(*value);
    }

    appendStatistics(data, series);
    data.series.push_back(series);
    return data;
}

[[nodiscard]] AnalysisData buildHistogram(const QImage& image, const AnalysisRequest& request)
{
    AnalysisData data;
    data.mode = request.mode;
    data.title = QStringLiteral("Histogram");
    data.xLabel = QStringLiteral("Value");
    data.yLabel = QStringLiteral("Count");
    data.region = request.region;

    const int bins = std::clamp(request.bins, 2, 65536);

    const QVector<SampleChannel> channels = channelsForImage(image, request.colorView);
    for (const SampleChannel& channel : channels)
    {
        const std::pair<double, double> fixedRange = fixedHistogramRange(image, channel);
        const double minimum = fixedRange.first;
        double maximum = fixedRange.second;
        if (qFuzzyCompare(minimum, maximum))
        {
            maximum = minimum + 1.0;
        }

        AnalysisSeries series;
        series.name = channel.name;
        series.color = channel.color;
        series.x.resize(bins);
        series.y.fill(0.0, bins);

        const double width = (maximum - minimum + 1.0) / static_cast<double>(bins);
        for (int bin = 0; bin < bins; ++bin)
        {
            series.x[bin] = std::floor(minimum + static_cast<double>(bin) * width);
        }

        StatisticsAccumulator accumulator;
        visitAnalysisSamples(request.region, image.width(), image.height(),
                             [&image, &channel, &accumulator, &series, minimum, width, bins](
                                 const QPoint& point, const int, const int)
        {
            const double value = valueAt(image, point.x(), point.y(), channel);
            accumulator.add(value);

            int bin = static_cast<int>((value - minimum) / width);
            bin = std::clamp(bin, 0, bins - 1);
            series.y[bin] += 1.0;
        });

        if (accumulator.count <= 0)
        {
            continue;
        }

        int firstNonEmpty = 0;
        int lastNonEmpty = bins - 1;
        while (firstNonEmpty < bins && qFuzzyIsNull(series.y[firstNonEmpty]))
        {
            ++firstNonEmpty;
        }
        while (lastNonEmpty >= firstNonEmpty && qFuzzyIsNull(series.y[lastNonEmpty]))
        {
            --lastNonEmpty;
        }

        if (firstNonEmpty > 0 || lastNonEmpty < bins - 1)
        {
            if (firstNonEmpty <= lastNonEmpty)
            {
                series.x = series.x.sliced(firstNonEmpty, lastNonEmpty - firstNonEmpty + 1);
                series.y = series.y.sliced(firstNonEmpty, lastNonEmpty - firstNonEmpty + 1);
            }
        }

        if (!series.x.isEmpty())
        {
            const double visibleMin = series.x.front();
            const double visibleMax = std::floor(minimum + static_cast<double>(lastNonEmpty + 1) * width - 1.0);
            if (!data.hasXRange)
            {
                data.minX = visibleMin;
                data.maxX = visibleMax;
                data.hasXRange = true;
            }
            else
            {
                data.minX = std::min(data.minX, visibleMin);
                data.maxX = std::max(data.maxX, visibleMax);
            }
        }

        data.statistics.push_back(accumulator.toStatistics(series.name));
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
    data.xLabel = QStringLiteral("Value");
    if (channel == RangeFrameChannel::Range)
    {
        data.xUnit = outputUnit;
        data.statisticsUnit = outputUnit;
    }
    data.yLabel = QStringLiteral("Count");
    data.region = request.region;

    const int bins = std::clamp(request.bins, 2, 65536);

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
        if (value.has_value())
        {
            accumulator.add(*value);
        }
    });

    if (accumulator.count <= 0)
    {
        return data;
    }

    const double minimum = accumulator.minimum;
    double maximum = accumulator.maximum;
    double span = maximum - minimum;
    if (!std::isfinite(span) || span <= 0.0 || qFuzzyCompare(minimum, maximum))
    {
        // Never feed an infinite/zero bin width to the cast below.  This can
        // happen when a valid float RangeFrame contains values near opposite
        // float extremes; the plot can still represent the samples safely.
        maximum = std::nextafter(minimum, std::numeric_limits<double>::infinity());
        span = maximum - minimum;
        if (!std::isfinite(span) || span <= 0.0)
        {
            return data;
        }
    }

    AnalysisSeries series;
    series.name = rangeChannelName(channel);
    series.color = QColor(40, 40, 40);
    series.x.resize(bins);
    series.y.fill(0.0, bins);

    const double width = span / static_cast<double>(bins);
    if (!std::isfinite(width) || width <= 0.0)
    {
        return data;
    }
    for (int bin = 0; bin < bins; ++bin)
    {
        series.x[bin] = minimum + static_cast<double>(bin) * width;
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
        series.y[bin] += 1.0;
    });

    data.minX = minimum;
    data.maxX = maximum;
    data.hasXRange = true;
    data.statistics.push_back(accumulator.toStatistics(series.name));
    data.series.push_back(series);
    return data;
}

[[nodiscard]] AnalysisData buildProjectionProfile(const QImage& image, const AnalysisRequest& request)
{
    AnalysisData data;
    data.mode = request.mode;
    data.title = QStringLiteral("Projection");
    data.yLabel = image.isGrayscale() ? QStringLiteral("Mean Gray Value")
                                      : QStringLiteral("Mean Pixel Value");
    data.region = request.region;

    if (image.isNull())
    {
        return data;
    }

    const QVector<RectanglePixelSample> samples = rectangleSamples(
        request.region, image.width(), image.height());
    if (samples.isEmpty())
    {
        return data;
    }

    const QPointF center = rectangleCenterForSource(request.region, image.width(), image.height());
    const double rectangleWidth = rectangleWidthForSource(request.region, image.width());
    const double rectangleHeight = rectangleHeightForSource(request.region, image.height());
    const int columnCount = std::max(1, static_cast<int>(std::ceil(rectangleWidth)));
    const int rowCount = std::max(1, static_cast<int>(std::ceil(rectangleHeight)));

    const QVector<SampleChannel> channels = channelsForImage(image, request.colorView);
    for (const SampleChannel& channel : channels)
    {
        QVector<double> xSums(columnCount, 0.0);
        QVector<double> ySums(rowCount, 0.0);
        QVector<int> xCounts(columnCount, 0);
        QVector<int> yCounts(rowCount, 0);
        for (const RectanglePixelSample& sample : samples)
        {
            const double value = valueAt(image, sample.point.x(), sample.point.y(), channel);
            xSums[sample.column] += value;
            ySums[sample.row] += value;
            ++xCounts[sample.column];
            ++yCounts[sample.row];
        }

        AnalysisSeries xSeries;
        xSeries.name = QStringLiteral("%1 X").arg(channel.name);
        xSeries.color = channel.color;
        xSeries.role = AnalysisSeriesRole::ProjectionX;
        xSeries.x.reserve(columnCount);
        xSeries.y.reserve(columnCount);
        for (int column = 0; column < columnCount; ++column)
        {
            if (xCounts[column] <= 0)
            {
                continue;
            }
            // The axis is the local rectangle axis expressed in global pixel
            // coordinates. At angle zero this is the ordinary image X axis.
            xSeries.x.push_back(center.x() - rectangleWidth / 2.0
                                + static_cast<double>(column) + 0.5);
            xSeries.y.push_back(xSums[column] / static_cast<double>(xCounts[column]));
        }

        AnalysisSeries ySeries;
        ySeries.name = QStringLiteral("%1 Y").arg(channel.name);
        ySeries.color = channel.color.lighter(135);
        ySeries.role = AnalysisSeriesRole::ProjectionY;
        ySeries.x.reserve(rowCount);
        ySeries.y.reserve(rowCount);
        for (int row = 0; row < rowCount; ++row)
        {
            if (yCounts[row] <= 0)
            {
                continue;
            }
            ySeries.x.push_back(center.y() - rectangleHeight / 2.0
                                + static_cast<double>(row) + 0.5);
            ySeries.y.push_back(ySums[row] / static_cast<double>(yCounts[row]));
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
    data.yLabel = QStringLiteral("Mean %1").arg(rangeChannelName(channel));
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
    QVector<double> xCoordinateSums(columnCount, 0.0);
    QVector<double> yCoordinateSums(rowCount, 0.0);
    QVector<int> xCoordinateCounts(columnCount, 0);
    QVector<int> yCoordinateCounts(rowCount, 0);

    for (const RectanglePixelSample& sample : samples)
    {
        const auto value = rangeChannelValueAt(frame,
                                               channel,
                                               sample.point.x(),
                                               sample.point.y(),
                                               outputUnit);
        if (!value.has_value())
        {
            continue;
        }

        xSums[sample.column] += *value;
        ySums[sample.row] += *value;
        ++xCounts[sample.column];
        ++yCounts[sample.row];

        if (frame.xyCoordinateMode == RangeFrameXYCoordinateMode::Physical)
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
    }

    bool usePhysicalAxes = frame.xyCoordinateMode == RangeFrameXYCoordinateMode::Physical;
    if (usePhysicalAxes)
    {
        for (int column = 0; column < columnCount; ++column)
        {
            if (xCounts[column] > 0 && xCoordinateCounts[column] != xCounts[column])
            {
                usePhysicalAxes = false;
                break;
            }
        }
        for (int row = 0; usePhysicalAxes && row < rowCount; ++row)
        {
            if (yCounts[row] > 0 && yCoordinateCounts[row] != yCounts[row])
            {
                usePhysicalAxes = false;
            }
        }
    }
    if (usePhysicalAxes)
    {
        data.xUnit = outputUnit;
    }

    AnalysisSeries xSeries;
    xSeries.name = QStringLiteral("%1 X").arg(rangeChannelName(channel));
    xSeries.color = QColor(40, 40, 40);
    xSeries.role = AnalysisSeriesRole::ProjectionX;
    xSeries.x.reserve(columnCount);
    xSeries.y.reserve(columnCount);
    for (int column = 0; column < columnCount; ++column)
    {
        if (xCounts[column] <= 0)
        {
            continue;
        }

        xSeries.x.push_back(usePhysicalAxes
                                ? xCoordinateSums[column]
                                    / static_cast<double>(xCoordinateCounts[column])
                                : center.x() - rectangleWidth / 2.0
                                    + static_cast<double>(column) + 0.5);
        xSeries.y.push_back(xSums[column] / static_cast<double>(xCounts[column]));
    }

    AnalysisSeries ySeries;
    ySeries.name = QStringLiteral("%1 Y").arg(rangeChannelName(channel));
    ySeries.color = QColor(95, 95, 95);
    ySeries.role = AnalysisSeriesRole::ProjectionY;
    ySeries.x.reserve(rowCount);
    ySeries.y.reserve(rowCount);
    for (int row = 0; row < rowCount; ++row)
    {
        if (yCounts[row] <= 0)
        {
            continue;
        }

        ySeries.x.push_back(usePhysicalAxes
                                ? yCoordinateSums[row]
                                    / static_cast<double>(yCoordinateCounts[row])
                                : center.y() - rectangleHeight / 2.0
                                    + static_cast<double>(row) + 0.5);
        ySeries.y.push_back(ySums[row] / static_cast<double>(yCounts[row]));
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

[[nodiscard]] AnalysisData buildStatistics(const QImage& image, const AnalysisRequest& request)
{
    AnalysisData data;
    data.mode = AnalysisMode::Statistics;
    data.title = QStringLiteral("Statistics");
    data.region = request.region;

    const QVector<SampleChannel> channels = channelsForImage(image, request.colorView);
    for (const SampleChannel& channel : channels)
    {
        StatisticsAccumulator accumulator;
        visitAnalysisSamples(request.region, image.width(), image.height(),
                             [&image, &channel, &accumulator](const QPoint& point,
                                                              const int,
                                                              const int)
        {
            accumulator.add(valueAt(image, point.x(), point.y(), channel));
        });
        data.statistics.push_back(accumulator.toStatistics(channel.name));
    }

    return data;
}

[[nodiscard]] AnalysisData buildStatistics(const RangeFrame& frame,
                                           const RangeFrameChannel channel,
                                           const AnalysisRequest& request,
                                           const GraphicsLengthUnit outputUnit)
{
    AnalysisData data;
    data.mode = AnalysisMode::Statistics;
    data.title = QStringLiteral("Statistics");
    data.region = request.region;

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
        if (value.has_value())
        {
            accumulator.add(*value);
        }
    });

    if (accumulator.count > 0)
    {
        data.statistics.push_back(accumulator.toStatistics(rangeChannelName(channel)));
        if (channel == RangeFrameChannel::Range)
        {
            data.statisticsUnit = outputUnit;
        }
    }
    return data;
}
}

AnalysisData AnalysisDataBuilder::fromImage(const QImage& image, const AnalysisRequest& request)
{
    if (image.isNull())
    {
        AnalysisData data;
        data.mode = request.mode;
        return data;
    }

    switch (request.mode)
    {
    case AnalysisMode::LineProfile:
        return buildLineProfile(image, request);
    case AnalysisMode::Histogram:
        return buildHistogram(image, request);
    case AnalysisMode::ProjectionProfile:
        return buildProjectionProfile(image, request);
    case AnalysisMode::Statistics:
        return buildStatistics(image, request);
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
        return buildStatistics(frame, channel, request, outputUnit);
    }

    AnalysisData data;
    data.mode = request.mode;
    return data;
}
