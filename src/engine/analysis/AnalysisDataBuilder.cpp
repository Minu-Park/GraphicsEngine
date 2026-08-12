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

[[nodiscard]] QRect imageRect(const QImage& image)
{
    return QRect(0, 0, image.width(), image.height());
}

[[nodiscard]] QRect rangeFrameRect(const RangeFrame& frame)
{
    return QRect(0, 0, frame.width, frame.height);
}

[[nodiscard]] QRect normalizedRoi(const QImage& image, const QRect& roi)
{
    const QRect bounds = imageRect(image);
    if (roi.isNull() || roi.isEmpty())
    {
        return bounds;
    }

    return roi.normalized().intersected(bounds);
}

[[nodiscard]] QRect normalizedRoi(const RangeFrame& frame, const QRect& roi)
{
    const QRect bounds = rangeFrameRect(frame);
    if (roi.isNull() || roi.isEmpty())
    {
        return bounds;
    }

    return roi.normalized().intersected(bounds);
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

[[nodiscard]] std::optional<double> rangeProjectionAxisValue(
    const RangeFrame& frame,
    const QRect& roi,
    const int coordinate,
    const bool useXCoordinate,
    const GraphicsLengthUnit outputUnit) noexcept
{
    const int orthogonalStart = useXCoordinate ? roi.top() : roi.left();
    const int orthogonalEnd = useXCoordinate ? roi.bottom() : roi.right();
    double sum = 0.0;
    int count = 0;
    for (int orthogonal = orthogonalStart; orthogonal <= orthogonalEnd; ++orthogonal)
    {
        const int x = useXCoordinate ? coordinate : orthogonal;
        const int y = useXCoordinate ? orthogonal : coordinate;
        const std::size_t index = static_cast<std::size_t>(y)
            * static_cast<std::size_t>(frame.width)
            + static_cast<std::size_t>(x);
        if (!frame.validMask.empty() && frame.validMask[index] == 0U)
        {
            continue;
        }
        const float value = useXCoordinate
            ? frame.worldXAt(index, x, outputUnit)
            : frame.worldYAt(index, y, outputUnit);
        if (std::isfinite(value))
        {
            sum += static_cast<double>(value);
            ++count;
        }
    }

    if (count <= 0 || !std::isfinite(sum))
    {
        return std::nullopt;
    }

    // A projection may combine rows/columns whose calibrated coordinate is
    // not identical (for example, perspective geometry). Represent that
    // aggregate with the mean physical coordinate rather than silently using
    // a pixel index or an arbitrary first sample.
    return sum / static_cast<double>(count);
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

    const QRect roi = normalizedRoi(image, request.region.rectangle);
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

    const int steps = std::max(std::abs(line.dx()), std::abs(line.dy())) + 1;
    if (steps <= 0)
    {
        return data;
    }

    const QVector<SampleChannel> channels = channelsForImage(image, request.colorView);
    for (const SampleChannel& channel : channels)
    {
        AnalysisSeries series;
        series.name = channel.name;
        series.color = channel.color;
        series.x.reserve(steps);
        series.y.reserve(steps);

        for (int i = 0; i < steps; ++i)
        {
            const double t = steps == 1 ? 0.0 : static_cast<double>(i) / static_cast<double>(steps - 1);
            const int x = static_cast<int>(std::round(static_cast<double>(line.x1()) + static_cast<double>(line.dx()) * t));
            const int y = static_cast<int>(std::round(static_cast<double>(line.y1()) + static_cast<double>(line.dy()) * t));
            if (!imageRect(image).contains(x, y))
            {
                continue;
            }

            const double axisValue = useXCoordinate ? static_cast<double>(x) : static_cast<double>(y);
            series.x.push_back(axisValue);
            series.y.push_back(valueAt(image, x, y, channel));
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

    const QRect roi = normalizedRoi(frame, request.region.rectangle);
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

    const int steps = std::max(std::abs(line.dx()), std::abs(line.dy())) + 1;
    if (steps <= 0)
    {
        return data;
    }

    const bool useXCoordinate = std::abs(line.dx()) >= std::abs(line.dy());
    bool usePhysicalAxis = false;
    if (frame.xyCoordinateMode == RangeFrameXYCoordinateMode::Physical)
    {
        for (int i = 0; i < steps; ++i)
        {
            const double t = steps == 1 ? 0.0 : static_cast<double>(i) / static_cast<double>(steps - 1);
            const int x = static_cast<int>(std::round(static_cast<double>(line.x1()) + static_cast<double>(line.dx()) * t));
            const int y = static_cast<int>(std::round(static_cast<double>(line.y1()) + static_cast<double>(line.dy()) * t));
            if (std::isfinite(rangeLineAxisValue(frame, x, y, useXCoordinate, outputUnit)))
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
    series.x.reserve(steps);
    series.y.reserve(steps);

    for (int i = 0; i < steps; ++i)
    {
        const double t = steps == 1 ? 0.0 : static_cast<double>(i) / static_cast<double>(steps - 1);
        const int x = static_cast<int>(std::round(static_cast<double>(line.x1()) + static_cast<double>(line.dx()) * t));
        const int y = static_cast<int>(std::round(static_cast<double>(line.y1()) + static_cast<double>(line.dy()) * t));
        const auto value = rangeChannelValueAt(frame, channel, x, y, outputUnit);
        if (!value.has_value())
        {
            continue;
        }

        double axisValue = useXCoordinate ? static_cast<double>(x) : static_cast<double>(y);
        if (usePhysicalAxis)
        {
            axisValue = static_cast<double>(rangeLineAxisValue(
                frame,
                x,
                y,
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
    data.title = request.mode == AnalysisMode::RoiHistogram
        ? QStringLiteral("ROI Histogram")
        : QStringLiteral("Histogram");
    data.xLabel = QStringLiteral("Pixel Value");
    data.yLabel = QStringLiteral("Pixel Count");
    data.region = request.region;

    const QRect roi = normalizedRoi(image, request.region.rectangle);
    const int bins = std::clamp(request.bins, 2, 65536);
    if (roi.isEmpty())
    {
        return data;
    }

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
        for (int y = roi.top(); y <= roi.bottom(); ++y)
        {
            for (int x = roi.left(); x <= roi.right(); ++x)
            {
                const double value = valueAt(image, x, y, channel);
                accumulator.add(value);

                int bin = static_cast<int>((value - minimum) / width);
                bin = std::clamp(bin, 0, bins - 1);
                series.y[bin] += 1.0;
            }
        }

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
    data.title = request.mode == AnalysisMode::RoiHistogram
        ? QStringLiteral("ROI Histogram")
        : QStringLiteral("Histogram");
    data.xLabel = channel == RangeFrameChannel::Range ? QStringLiteral("Range") : rangeChannelName(channel);
    if (channel == RangeFrameChannel::Range)
    {
        data.xUnit = outputUnit;
        data.statisticsUnit = outputUnit;
    }
    data.yLabel = QStringLiteral("Sample Count");
    data.region = request.region;

    const QRect roi = normalizedRoi(frame, request.region.rectangle);
    const int bins = std::clamp(request.bins, 2, 65536);
    if (roi.isEmpty())
    {
        return data;
    }

    StatisticsAccumulator accumulator;
    for (int y = roi.top(); y <= roi.bottom(); ++y)
    {
        for (int x = roi.left(); x <= roi.right(); ++x)
        {
            const auto value = rangeChannelValueAt(frame, channel, x, y, outputUnit);
            if (value.has_value())
            {
                accumulator.add(*value);
            }
        }
    }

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

    for (int y = roi.top(); y <= roi.bottom(); ++y)
    {
        for (int x = roi.left(); x <= roi.right(); ++x)
        {
            const auto value = rangeChannelValueAt(frame, channel, x, y, outputUnit);
            if (!value.has_value())
            {
                continue;
            }

            const double normalized = (*value - minimum) / width;
            if (!std::isfinite(normalized))
            {
                continue;
            }
            int bin = static_cast<int>(std::clamp(normalized,
                                                   0.0,
                                                   static_cast<double>(bins - 1)));
            series.y[bin] += 1.0;
        }
    }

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
    const bool summed = request.mode == AnalysisMode::RoiProjection;
    data.title = summed ? QStringLiteral("ROI Projection")
                        : QStringLiteral("Projection Profile");
    data.yLabel = summed ? QStringLiteral("Pixel Sum")
                         : (image.isGrayscale() ? QStringLiteral("Mean Gray Value")
                                                : QStringLiteral("Mean Pixel Value"));
    data.region = request.region;

    const QRect roi = normalizedRoi(image, request.region.rectangle);
    if (roi.isEmpty())
    {
        return data;
    }

    const QVector<SampleChannel> channels = channelsForImage(image, request.colorView);
    for (const SampleChannel& channel : channels)
    {
        QVector<double> xSums(roi.width(), 0.0);
        QVector<double> ySums(roi.height(), 0.0);
        for (int y = roi.top(); y <= roi.bottom(); ++y)
        {
            double rowSum = 0.0;
            for (int x = roi.left(); x <= roi.right(); ++x)
            {
                const double value = valueAt(image, x, y, channel);
                xSums[x - roi.left()] += value;
                rowSum += value;
            }
            ySums[y - roi.top()] = rowSum;
        }

        AnalysisSeries xSeries;
        xSeries.name = QStringLiteral("%1 X").arg(channel.name);
        xSeries.color = channel.color;
        xSeries.role = AnalysisSeriesRole::ProjectionX;
        xSeries.x.reserve(roi.width());
        xSeries.y.reserve(roi.width());
        for (int x = roi.left(); x <= roi.right(); ++x)
        {
            xSeries.x.push_back(static_cast<double>(x));
            const double value = xSums[x - roi.left()];
            xSeries.y.push_back(summed ? value : value / static_cast<double>(roi.height()));
        }

        AnalysisSeries ySeries;
        ySeries.name = QStringLiteral("%1 Y").arg(channel.name);
        ySeries.color = channel.color.lighter(135);
        ySeries.role = AnalysisSeriesRole::ProjectionY;
        ySeries.x.reserve(roi.height());
        ySeries.y.reserve(roi.height());
        for (int y = roi.top(); y <= roi.bottom(); ++y)
        {
            ySeries.x.push_back(static_cast<double>(y));
            const double value = ySums[y - roi.top()];
            ySeries.y.push_back(summed ? value : value / static_cast<double>(roi.width()));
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
    const bool summed = request.mode == AnalysisMode::RoiProjection;
    data.title = summed ? QStringLiteral("ROI Projection")
                        : QStringLiteral("Projection Profile");
    data.yLabel = summed ? QStringLiteral("Sum %1").arg(rangeChannelName(channel))
                         : QStringLiteral("Mean %1").arg(rangeChannelName(channel));
    if (channel == RangeFrameChannel::Range)
    {
        data.yUnit = outputUnit;
        data.statisticsUnit = outputUnit;
    }
    data.region = request.region;

    const QRect roi = normalizedRoi(frame, request.region.rectangle);
    if (roi.isEmpty())
    {
        return data;
    }

    QVector<std::optional<double>> xCoordinates;
    QVector<std::optional<double>> yCoordinates;
    bool usePhysicalAxes = frame.xyCoordinateMode == RangeFrameXYCoordinateMode::Physical;
    if (usePhysicalAxes)
    {
        xCoordinates.reserve(roi.width());
        yCoordinates.reserve(roi.height());
        for (int x = roi.left(); x <= roi.right(); ++x)
        {
            xCoordinates.push_back(rangeProjectionAxisValue(frame, roi, x, true, outputUnit));
        }
        for (int y = roi.top(); y <= roi.bottom(); ++y)
        {
            yCoordinates.push_back(rangeProjectionAxisValue(frame, roi, y, false, outputUnit));
        }
        usePhysicalAxes = std::all_of(xCoordinates.cbegin(), xCoordinates.cend(),
                                      [](const std::optional<double>& value) { return value.has_value(); })
            && std::all_of(yCoordinates.cbegin(), yCoordinates.cend(),
                           [](const std::optional<double>& value) { return value.has_value(); });
    }
    if (usePhysicalAxes)
    {
        data.xUnit = outputUnit;
    }

    QVector<double> xSums(roi.width(), 0.0);
    QVector<double> ySums(roi.height(), 0.0);
    QVector<int> xCounts(roi.width(), 0);
    QVector<int> yCounts(roi.height(), 0);

    for (int y = roi.top(); y <= roi.bottom(); ++y)
    {
        for (int x = roi.left(); x <= roi.right(); ++x)
        {
            const auto value = rangeChannelValueAt(frame, channel, x, y, outputUnit);
            if (!value.has_value())
            {
                continue;
            }

            const int xOffset = x - roi.left();
            const int yOffset = y - roi.top();
            xSums[xOffset] += *value;
            ySums[yOffset] += *value;
            ++xCounts[xOffset];
            ++yCounts[yOffset];
        }
    }

    AnalysisSeries xSeries;
    xSeries.name = QStringLiteral("%1 X").arg(rangeChannelName(channel));
    xSeries.color = QColor(40, 40, 40);
    xSeries.role = AnalysisSeriesRole::ProjectionX;
    xSeries.x.reserve(roi.width());
    xSeries.y.reserve(roi.width());
    for (int x = roi.left(); x <= roi.right(); ++x)
    {
        const int offset = x - roi.left();
        if (xCounts[offset] <= 0)
        {
            continue;
        }

        xSeries.x.push_back(usePhysicalAxes
                                ? *xCoordinates[offset]
                                : static_cast<double>(x));
        xSeries.y.push_back(summed ? xSums[offset] : xSums[offset] / static_cast<double>(xCounts[offset]));
    }

    AnalysisSeries ySeries;
    ySeries.name = QStringLiteral("%1 Y").arg(rangeChannelName(channel));
    ySeries.color = QColor(95, 95, 95);
    ySeries.role = AnalysisSeriesRole::ProjectionY;
    ySeries.x.reserve(roi.height());
    ySeries.y.reserve(roi.height());
    for (int y = roi.top(); y <= roi.bottom(); ++y)
    {
        const int offset = y - roi.top();
        if (yCounts[offset] <= 0)
        {
            continue;
        }

        ySeries.x.push_back(usePhysicalAxes
                                ? *yCoordinates[offset]
                                : static_cast<double>(y));
        ySeries.y.push_back(summed ? ySums[offset] : ySums[offset] / static_cast<double>(yCounts[offset]));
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

    const QRect roi = normalizedRoi(image, request.region.rectangle);
    if (roi.isEmpty())
    {
        return data;
    }

    const QVector<SampleChannel> channels = channelsForImage(image, request.colorView);
    for (const SampleChannel& channel : channels)
    {
        StatisticsAccumulator accumulator;
        for (int y = roi.top(); y <= roi.bottom(); ++y)
        {
            for (int x = roi.left(); x <= roi.right(); ++x)
            {
                accumulator.add(valueAt(image, x, y, channel));
            }
        }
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

    const QRect roi = normalizedRoi(frame, request.region.rectangle);
    if (roi.isEmpty())
    {
        return data;
    }

    StatisticsAccumulator accumulator;
    for (int y = roi.top(); y <= roi.bottom(); ++y)
    {
        for (int x = roi.left(); x <= roi.right(); ++x)
        {
            const auto value = rangeChannelValueAt(frame, channel, x, y, outputUnit);
            if (value.has_value())
            {
                accumulator.add(*value);
            }
        }
    }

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
    case AnalysisMode::RoiHistogram:
        return buildHistogram(image, request);
    case AnalysisMode::ProjectionProfile:
        return buildProjectionProfile(image, request);
    case AnalysisMode::RoiProjection:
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
    case AnalysisMode::RoiHistogram:
        return buildHistogram(frame, channel, request, outputUnit);
    case AnalysisMode::ProjectionProfile:
        return buildProjectionProfile(frame, channel, request, outputUnit);
    case AnalysisMode::RoiProjection:
        return buildProjectionProfile(frame, channel, request, outputUnit);
    case AnalysisMode::Statistics:
        return buildStatistics(frame, channel, request, outputUnit);
    }

    AnalysisData data;
    data.mode = request.mode;
    return data;
}
