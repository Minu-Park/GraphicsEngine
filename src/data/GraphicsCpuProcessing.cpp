#include "data/GraphicsCpuProcessing.h"
#include "data/detail/GraphicsAnalysisPixelReader.h"

#include "data/detail/GraphicsRectangleSampling.h"

#include "data/detail/GraphicsImageOutput.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace GraphicsCpu {

std::optional<double> sampleAnalysisPixel(
    const GraphicsImageReader& image, int x, int y, AnalysisPixelChannel channel) noexcept
{
    if (x < 0 || y < 0 || x >= image.width || y >= image.height)
        return std::nullopt;
    const detail::AnalysisPixelReader reader(image, channel);
    return reader ? std::optional<double>(reader.sampleInBounds(x, y)) : std::nullopt;
}

namespace {

[[nodiscard]] SampleStatistics finiteStatistics(const detail::StatisticsAccumulator& accumulator) noexcept
{
    SampleStatistics stats;
    stats.total = accumulator.total;
    stats.count = accumulator.count;
    if (stats.count) {
        stats.minimum = accumulator.minimum;
        stats.maximum = accumulator.maximum;
        stats.mean = static_cast<double>(accumulator.mean);
        stats.stddev = accumulator.standardDeviation();
    }
    return stats;
}

[[nodiscard]] bool fits(int offset, int size, int limit) noexcept
{
    return offset >= 0 && size > 0 && size <= limit && offset <= limit - size;
}

[[nodiscard]] bool fits(const GraphicsImageReader& image, ImagePlacement p, int width, int height) noexcept
{
    return fits(p.source.x, p.source.width, image.width)
        && fits(p.source.y, p.source.height, image.height)
        && fits(p.x, p.source.width, width) && fits(p.y, p.source.height, height);
}

void paste(std::uint8_t* destination, std::size_t stride, int bytes,
           const GraphicsImageReader& image, ImagePlacement p) noexcept
{
    const auto rowBytes = static_cast<std::size_t>(p.source.width) * bytes;
    for (int y = 0; y < p.source.height; ++y) {
        const auto* in = image.data() + static_cast<std::size_t>(p.source.y + y) * image.stride
            + static_cast<std::size_t>(p.source.x) * bytes;
        auto* out = destination + static_cast<std::size_t>(p.y + y) * stride
            + static_cast<std::size_t>(p.x) * bytes;
        std::memcpy(out, in, rowBytes);
    }
}

} // namespace

GraphicsResult<SampleStatistics> measureRectangle(const GraphicsImageReader& image, const RectangleRoi& roi) noexcept
{
    if (!graphicsImageHasScalar(image.info) || !image.isValid())
        return GraphicsFrameError::InvalidInput;
    detail::StatisticsAccumulator accumulator;
    image.visitScalar([&](const auto& values) {
        detail::StatisticsAccumulator local;
        detail::visitRectangleSamples(roi, image.width, image.height,
            [&](int x, int y, int, int) { local.add(values(x, y)); });
        accumulator = local;
    });
    return finiteStatistics(accumulator);
}

GraphicsResult<SampleStatistics> measureRectangle(const GraphicsRangeReader& range, RangeFrameChannel field,
    GraphicsLengthUnit outputUnit, const RectangleRoi& roi) noexcept
{
    if (!range || (field != RangeFrameChannel::Range && field != RangeFrameChannel::Intensity
        && field != RangeFrameChannel::Confidence))
        return GraphicsFrameError::InvalidInput;
    detail::StatisticsAccumulator accumulator;
    range.visit(field, outputUnit, [&](const auto& values) {
        detail::StatisticsAccumulator local;
        detail::visitRectangleSamples(roi, range.width(), range.height(),
                                      [&](int x, int y, int, int) { local.add(values(x, y)); });
        accumulator = local;
    });
    return finiteStatistics(accumulator);
}

GraphicsResult<GraphicsImageHandle> compose(GraphicsFrameContext& context, int width, int height,
                                            const GraphicsImageReader& first, ImagePlacement firstPlacement,
                                            const GraphicsImageReader& second, ImagePlacement secondPlacement)
{
    using Format = GraphicsPixelFormat;
    const auto& info = first.info;
    const auto format = info.mono(8) ? Format::Mono8 : info.mono(16) ? Format::Mono16
        : info.mono(64) ? Format::Data64f : !info.mono(32) ? Format::Unknown : info.type == GraphicsSampleType::Signed ? Format::Data32s
        : info.type == GraphicsSampleType::Float ? Format::Mono32f : Format::Mono32;
    if (format == Format::Unknown || width <= 0 || height <= 0 || !info.sameFormat(second.info)
        || first.significantBits != second.significantBits || !first.isValid() || !second.isValid()
        || !fits(first, firstPlacement, width, height) || !fits(second, secondPlacement, width, height))
        return GraphicsFrameError::InvalidInput;

    return detail::writeImage(context, "composed", width, height, format, first.significantBits,
        [&](std::uint8_t* const samples, const std::size_t stride) {
        const int bytes = info.componentBits / 8;
        std::memset(samples, 0, stride * static_cast<std::size_t>(height));
        paste(samples, stride, bytes, first, firstPlacement);
        paste(samples, stride, bytes, second, secondPlacement);
    });
}

} // namespace GraphicsCpu
