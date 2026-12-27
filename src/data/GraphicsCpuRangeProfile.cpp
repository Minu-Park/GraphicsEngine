#include "GraphicsCpuRangeProfile.h"
#include "data/detail/GraphicsLineSampling.h"
#include "data/detail/GraphicsRangeSampling.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

#include <cmath>
#include <limits>

namespace GraphicsCpu {

std::optional<RangeLineProfile> profileRangeLine(const RangeFrame& frame, RangeFrameChannel channel,
                                               GraphicsLengthUnit outputUnit, PixelLine requested)
{
    if (!frame.isValid()) return std::nullopt;
    const auto path = detail::profileLine(requested, frame.width, frame.height);
    RangeLineProfile result;
    result.line = path.reported;
    result.distance.reserve(path.sampled.count);
    result.values.reserve(path.sampled.count);

    detail::StatisticsAccumulator stats;
    const bool calibrated = frame.hasPhysicalXY();
    bool physical = calibrated;
    std::optional<detail::RangePhysicalPoint> previousPhysical;
    detail::PixelPoint previousPixel;
    const bool affine = frame.hasAffinePhysicalXY();
    detail::PixelPathDistance pixelDistance;
    double distance = 0.0;
    detail::visitLine(path.sampled, [&](int i, detail::PixelPoint point) {
        if (physical) {
            const auto xy = detail::rangePhysicalXYAt(frame, point.x, point.y, outputUnit);
            if (xy && previousPhysical) {
                if (affine) {
                    const auto delta = GraphicsRangeGeometry::detail::RangeCoordinateAccess::affineXYDelta(
                        frame, point.x - previousPixel.x, point.y - previousPixel.y, outputUnit);
                    distance += std::hypot(delta[0], delta[1]);
                } else {
                    distance += std::hypot(xy->x - previousPhysical->x, xy->y - previousPhysical->y);
                }
            }
            physical = xy.has_value();
            previousPhysical = xy;
            previousPixel = point;
        } else if (!calibrated) {
            distance = pixelDistance.append(i, point);
        }
        result.distance.push_back(distance);
        const auto value = detail::rangeValueAt(frame, channel, point.x, point.y, outputUnit);
        stats.add(value);
        result.values.push_back(value.value_or(std::numeric_limits<double>::quiet_NaN()));
    });
    if (physical) {
        result.distanceUnit = outputUnit;
        const auto start = detail::rangePhysicalXYAt(frame, result.line.x1, result.line.y1, outputUnit);
        const auto end = detail::rangePhysicalXYAt(frame, result.line.x2, result.line.y2, outputUnit);
        if (start && end) result.endpoints = PhysicalLine{start->x, start->y, end->x, end->y};
    } else if (calibrated) {
        // Refill only the output axis after a broken calibrated path. Never
        // mix physical and pixel distances or revisit the scalar observations.
        detail::visitLine(path.sampled, [&](int i, detail::PixelPoint point) {
            result.distance[static_cast<std::size_t>(i)] = pixelDistance.append(i, point);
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
