#include "GraphicsCpuRangeProfile.h"
#include "data/detail/GraphicsRangeSampling.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace GraphicsCpu {
namespace {

struct Pixel { int x = 0, y = 0; };
struct PhysicalPoint { double x, y; };

bool coincident(const PixelLine& line) noexcept
{
    return line.x1 == line.x2 && line.y1 == line.y2;
}

std::optional<PhysicalPoint> physicalAt(const RangeFrame& frame, Pixel point,
                                       GraphicsLengthUnit unit) noexcept
{
    const auto index = static_cast<std::size_t>(point.y) * frame.width + point.x;
    const float x = frame.physicalXAt(index, point.x, unit);
    const float y = frame.physicalYAt(index, point.y, unit);
    if (!std::isfinite(x) || !std::isfinite(y)) return std::nullopt;
    return PhysicalPoint{x, y};
}

template<class Callback>
void visitLine(const PixelLine& line, int count, Callback&& callback)
{
    const int dx = line.x2 - line.x1, dy = line.y2 - line.y1;
    for (int i = 0; i < count; ++i) {
        const double t = count == 1 ? 0.0 : static_cast<double>(i) / (count - 1);
        callback(i, Pixel{static_cast<int>(std::round(line.x1 + dx * t)),
                          static_cast<int>(std::round(line.y1 + dy * t))});
    }
}

} // namespace

std::optional<RangeLineProfile> profileRangeLine(const RangeFrame& frame, RangeFrameChannel channel,
                                               GraphicsLengthUnit outputUnit, PixelLine requested)
{
    if (!frame.isValid()) return std::nullopt;
    const int center = (frame.height - 1) / 2;
    const PixelLine centerRow{0, center, frame.width - 1, center};
    RangeLineProfile result;
    result.line = coincident(requested) ? centerRow : PixelLine{
        std::clamp(requested.x1, 0, frame.width - 1), std::clamp(requested.y1, 0, frame.height - 1),
        std::clamp(requested.x2, 0, frame.width - 1), std::clamp(requested.y2, 0, frame.height - 1)};
    // The legacy sampler defaults a degenerate clamped line independently of
    // the display endpoints. Preserve both instead of reporting the fallback
    // sampling line as the user's selection.
    const auto line = coincident(result.line) ? centerRow : result.line;
    const int count = (std::max)(std::abs(line.x2 - line.x1), std::abs(line.y2 - line.y1)) + 1;
    result.distance.reserve(count);
    result.values.reserve(count);

    detail::StatisticsAccumulator stats;
    const bool calibrated = frame.hasPhysicalXY();
    bool physical = calibrated;
    std::optional<PhysicalPoint> previousPhysical;
    Pixel previousPixel;
    double distance = 0.0;
    const auto appendPixelDistance = [&previousPixel, &distance](int i, Pixel point) {
        if (i > 0) distance += std::hypot(static_cast<double>(point.x - previousPixel.x),
                                         static_cast<double>(point.y - previousPixel.y));
        previousPixel = point;
    };
    visitLine(line, count, [&](int i, Pixel point) {
        if (physical) {
            const auto xy = physicalAt(frame, point, outputUnit);
            if (xy && previousPhysical)
                distance += std::hypot(xy->x - previousPhysical->x, xy->y - previousPhysical->y);
            physical = xy.has_value();
            previousPhysical = xy;
        } else if (!calibrated) {
            appendPixelDistance(i, point);
        }
        result.distance.push_back(distance);
        const auto value = detail::rangeValueAt(frame, channel, point.x, point.y, outputUnit);
        stats.add(value);
        result.values.push_back(value.value_or(std::numeric_limits<double>::quiet_NaN()));
    });
    if (physical) {
        result.distanceUnit = outputUnit;
        const auto start = physicalAt(frame, {result.line.x1, result.line.y1}, outputUnit);
        const auto end = physicalAt(frame, {result.line.x2, result.line.y2}, outputUnit);
        if (start && end) result.endpoints = PhysicalLine{start->x, start->y, end->x, end->y};
    } else if (calibrated) {
        // Refill only the output axis after a broken calibrated path. Never
        // mix physical and pixel distances or revisit the scalar observations.
        distance = 0.0;
        visitLine(line, count, [&](int i, Pixel point) {
            appendPixelDistance(i, point);
            result.distance[static_cast<std::size_t>(i)] = distance;
        });
    }
    result.statistics.total = stats.total;
    result.statistics.count = stats.count;
    if (stats.count) {
        result.statistics.minimum = stats.minimum;
        result.statistics.maximum = stats.maximum;
        result.statistics.mean = static_cast<double>(stats.mean);
        result.statistics.stddev = stats.standardDeviation();
    }
    return result;
}

} // namespace GraphicsCpu
