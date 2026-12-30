#include "GraphicsCpuRangeProfile.h"
#include "data/detail/GraphicsLineSampling.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

#include <cmath>
#include <vector>

namespace GraphicsCpu {
namespace {

struct PathSample { int x, y; };

/** Appends the length of the path up to each sample, or returns false if a coordinate is missing. */
[[nodiscard]] bool appendPhysicalDistance(const GraphicsRangeReader& range, const std::vector<PathSample>& path,
                                          const GraphicsLengthUnit unit, std::vector<double>& output)
{
    if (!range.hasPhysicalXY()) return false;
    const bool even = range.hasEvenXY();
    double distance = 0.0;
    GraphicsRangeXY previous;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const auto position = range.physicalXY(path[i].x, path[i].y, unit);
        if (!position) return false;
        if (i != 0) {
            const auto step = even
                ? range.stepXY(path[i].x - path[i - 1].x, path[i].y - path[i - 1].y, unit)
                : GraphicsRangeXY{position.x - previous.x, position.y - previous.y};
            distance += std::hypot(step.x, step.y);
        }
        output.push_back(distance);
        previous = position;
    }
    return true;
}

} // namespace

std::optional<RangeLineProfile> profileRangeLine(const GraphicsRangeReader& range, const RangeFrameChannel& channel,
                                               GraphicsLengthUnit outputUnit, PixelLine requested)
{
    if (!range) return std::nullopt;
    const auto path = detail::profileLine(requested, range.width(), range.height());
    RangeLineProfile result;
    result.line = path.reported;
    result.distance.reserve(path.sampled.count);
    result.values.reserve(path.sampled.count);

    std::vector<PathSample> samples;
    samples.reserve(path.sampled.count);
    detail::visitLine(path.sampled, [&](int, int x, int y) { samples.push_back({x, y}); });

    detail::StatisticsAccumulator stats;
    range.visit(channel, outputUnit, [&](const auto& values) {
        detail::StatisticsAccumulator local;
        for (const auto& sample : samples) {
            const double value = values(sample.x, sample.y);
            local.add(value);
            result.values.push_back(value);
        }
        stats = local;
    });

    if (appendPhysicalDistance(range, samples, outputUnit, result.distance)) {
        result.distanceUnit = outputUnit;
        const auto start = range.physicalXY(result.line.x1, result.line.y1, outputUnit);
        const auto end = range.physicalXY(result.line.x2, result.line.y2, outputUnit);
        if (start && end) result.endpoints = PhysicalLine{start.x, start.y, end.x, end.y};
    } else {
        // A path with a missing coordinate uses pixels everywhere. Never mix physical and pixel distances.
        result.distance.clear();
        detail::PixelPathDistance pixels;
        for (std::size_t i = 0; i < samples.size(); ++i)
            result.distance.push_back(pixels.append(static_cast<int>(i), samples[i].x, samples[i].y));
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
