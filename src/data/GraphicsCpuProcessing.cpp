#include "data/GraphicsCpuProcessing.h"
#include "data/detail/GraphicsRangeSampling.h"
#include "data/detail/GraphicsRectangleSampling.h"

#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace GraphicsCpu {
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

[[nodiscard]] int pixelBytes(GraphicsImagePixelFormat format) noexcept
{
    switch (format) {
    case GraphicsImagePixelFormat::Mono8: return 1;
    case GraphicsImagePixelFormat::Mono16: return 2;
    case GraphicsImagePixelFormat::Mono32:
    case GraphicsImagePixelFormat::Mono32Signed:
    case GraphicsImagePixelFormat::Mono32Float: return 4;
    default: return 0;
    }
}

[[nodiscard]] bool fits(int offset, int size, int limit) noexcept
{
    return offset >= 0 && size > 0 && size <= limit && offset <= limit - size;
}

[[nodiscard]] bool fits(const GraphicsImage& image, ImagePlacement p, int width, int height) noexcept
{
    return fits(p.source.x, p.source.width, image.width)
        && fits(p.source.y, p.source.height, image.height)
        && fits(p.x, p.source.width, width) && fits(p.y, p.source.height, height);
}

void paste(std::uint8_t* destination, std::size_t stride, int bytes,
           const GraphicsImage& image, ImagePlacement p) noexcept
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

GraphicsResult<SampleStatistics> measureRectangle(const GraphicsImage& image, const RectangleRoi& roi) noexcept
{
    if (!graphicsImageHasScalar(image.pixelFormat) || !image.isValid())
        return GraphicsFrameError::InvalidInput;
    detail::StatisticsAccumulator accumulator;
    const bool wide = graphicsImageHasWideScalar(image.pixelFormat);
    const bool mono8 = image.pixelFormat == GraphicsImagePixelFormat::Mono8;
    detail::visitRectangleSamples(roi, image.width, image.height, [&](int x, int y, int, int) {
        if (wide) {
            accumulator.add(graphicsImageScalarAt(image, x, y));
        } else {
            const auto* row = image.data() + static_cast<std::size_t>(y) * image.stride;
            if (mono8) {
                accumulator.add(static_cast<double>(row[x]));
            } else {
                // The original native Mono16 Measure reads little-endian bytes,
                // regardless of host alignment or the declared sensor code depth.
                const auto* pixel = row + static_cast<std::size_t>(x) * 2U;
                accumulator.add(static_cast<double>(pixel[0] | (static_cast<unsigned>(pixel[1]) << 8U)));
            }
        }
    });
    return finiteStatistics(accumulator);
}

GraphicsResult<SampleStatistics> measureRectangle(const RangeFrame& frame, RangeFrameChannel field,
    GraphicsLengthUnit outputUnit, const RectangleRoi& roi) noexcept
{
    if (!frame.isValid() || (field != RangeFrameChannel::Range && field != RangeFrameChannel::Intensity
        && field != RangeFrameChannel::Confidence))
        return GraphicsFrameError::InvalidInput;
    detail::StatisticsAccumulator accumulator;
    detail::visitRectangleSamples(roi, frame.width, frame.height, [&](int x, int y, int, int) {
        accumulator.add(detail::rangeValueAt(frame, field, x, y, outputUnit));
    });
    return finiteStatistics(accumulator);
}

GraphicsResult<ImageAnalysis> analyze(const GraphicsImage& image, HistogramBinMode mode,
                                      int bins, double binWidth)
{
    const int bytes = pixelBytes(image.pixelFormat);
    if (!bytes || !image.isValid()) return GraphicsFrameError::InvalidInput;

    const bool dense = bytes < 4;
    const bool floating = image.pixelFormat == GraphicsImagePixelFormat::Mono32Float;
    HistogramBinPlanInput request;
    request.mode = mode;
    request.requestedBins = bins;
    request.requestedWidth = binWidth;
    request.integralCodes = !floating;
    request.domain = dense ? HistogramDomainRule::Declared
        : floating ? HistogramDomainRule::DeclaredUnlessObservedOutside : HistogramDomainRule::ObservedCodes;
    request.denseExactBinCount = dense ? 1 << (8 * bytes) : 0;
    request.declaredMaximum = dense ? request.denseExactBinCount - 1.0 : 1.0;

    detail::StatisticsAccumulator accumulator;
    const auto visit = [&image](auto&& visitValue) {
        for (int y = 0; y < image.height; ++y) {
            for (int x = 0; x < image.width; ++x)
                visitValue(graphicsImageScalarAt(image, x, y));
        }
    };
    if (!dense) {
        visit([&](double value) { accumulator.add(value); });
        request.observedMinimum = accumulator.minimum;
        request.observedMaximum = accumulator.maximum;
    }

    ImageAnalysis result;
    if (!dense && accumulator.count == 0) {
        result.total = accumulator.total;
        return result;
    }
    result.histogram = planHistogramBins(request);
    if (!result.histogram.valid) return GraphicsFrameError::InvalidInput;
    try {
        result.binCounts.resize(static_cast<std::size_t>(result.histogram.bins));
    } catch (const std::bad_alloc&) {
        return GraphicsFrameError::Allocation;
    }
    visit([&](double value) {
        if (dense) accumulator.add(value);
        const int bin = result.histogram.binIndex(value);
        if (bin >= 0) ++result.binCounts[static_cast<std::size_t>(bin)];
    });
    result.total = accumulator.total;
    result.count = accumulator.count;
    result.minimum = accumulator.minimum;
    result.maximum = accumulator.maximum;
    result.mean = static_cast<double>(accumulator.mean);
    result.stddev = accumulator.standardDeviation();
    return result;
}

GraphicsResult<GraphicsImage> compose(GraphicsFrameContext& context, int width, int height,
                                      const GraphicsImage& first, ImagePlacement firstPlacement,
                                      const GraphicsImage& second, ImagePlacement secondPlacement)
{
    const int bytes = pixelBytes(first.pixelFormat);
    if (!bytes || width <= 0 || height <= 0 || first.pixelFormat != second.pixelFormat
        || first.bitAlignment != second.bitAlignment
        || first.declaredMonoSourceBits != second.declaredMonoSourceBits
        || !first.isValid() || !second.isValid()
        || !fits(first, firstPlacement, width, height)
        || !fits(second, secondPlacement, width, height))
        return GraphicsFrameError::InvalidInput;

    if (width > (std::numeric_limits<int>::max)() / bytes)
        return GraphicsFrameError::Capacity;
    const auto stride = static_cast<std::size_t>(width) * bytes;
    if (static_cast<std::size_t>(height) > (std::numeric_limits<std::size_t>::max)() / stride)
        return GraphicsFrameError::Capacity;
    const auto size = stride * static_cast<std::size_t>(height);

    try {
        GraphicsFrameBuilder builder(context);
        auto reservation = builder.reserve<std::uint8_t>(size, static_cast<std::size_t>(bytes));
        if (!reservation) return reservation.error();
        auto output = std::move(reservation).value();
        std::memset(output.data(), 0, size);
        paste(output.data(), stride, bytes, first, firstPlacement);
        paste(output.data(), stride, bytes, second, secondPlacement);
        GraphicsImage image;
        image.pixels = builder.seal(std::move(output));
        image.width = width;
        image.height = height;
        image.stride = static_cast<int>(stride);
        image.pixelFormat = first.pixelFormat;
        image.bitsPerPixel = bytes * 8;
        image.bitAlignment = first.bitAlignment;
        image.declaredMonoSourceBits = first.declaredMonoSourceBits;
        builder.addImage("composed", std::move(image));
        auto published = std::move(builder).publish();
        if (!published) return published.error();
        return published.value().images().front().payload;
    } catch (const std::bad_alloc&) {
        return GraphicsFrameError::Allocation;
    }
}

} // namespace GraphicsCpu
