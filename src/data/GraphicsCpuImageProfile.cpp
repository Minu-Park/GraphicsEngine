#include "GraphicsCpuImageProfile.h"
#include "data/detail/GraphicsLineSampling.h"
#include "data/detail/GraphicsNativeScalarSampling.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

namespace GraphicsCpu {

std::optional<ImageLineProfile> profileImageLine(const GraphicsImage& image, PixelLine requested)
{
    if (!graphicsImageHasScalar(image.pixelFormat) || !image.isValid()) return std::nullopt;
    const auto path = detail::profileLine(requested, image.width, image.height);
    ImageLineProfile result;
    result.line = path.reported;
    result.distance.reserve(path.sampled.count);
    result.values.reserve(path.sampled.count);
    detail::PixelPathDistance distance;
    detail::StatisticsAccumulator stats;
    detail::visitLine(path.sampled, [&](int i, detail::PixelPoint point) {
        result.distance.push_back(distance.append(i, point));
        const double value = detail::nativeScalarValueAt(image, point.x, point.y);
        stats.add(value);
        result.values.push_back(value);
    });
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
