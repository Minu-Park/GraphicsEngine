#include "GraphicsCpuImageProfile.h"
#include "data/detail/GraphicsLineSampling.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

namespace GraphicsCpu {

std::optional<ImageLineProfile> profileImageLine(const GraphicsImageReader& image, PixelLine requested)
{
    if (!graphicsImageHasScalar(image.info) || !image.isValid()) return std::nullopt;
    const auto path = detail::profileLine(requested, image.width, image.height);
    ImageLineProfile result;
    result.line = path.reported;
    const auto count = static_cast<std::size_t>(path.sampled.count);
    result.distance.resize(count);
    result.values.resize(count);
    detail::StatisticsAccumulator stats;
    image.visitScalar([&, distances = result.distance.data(), values = result.values.data()](const auto& read) {
        // Local, so that the loop can keep the running sums in registers.
        detail::PixelPathDistance distance;
        detail::StatisticsAccumulator sums;
        detail::visitLine(path.sampled, [&](int i, int x, int y) {
            const double value = read(x, y);
            distances[i] = distance.append(i, x, y);
            values[i] = value;
            sums.add(value);
        });
        stats = sums;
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
