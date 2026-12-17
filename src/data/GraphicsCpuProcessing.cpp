#include "data/GraphicsCpuProcessing.h"
#include "data/detail/GraphicsAnalysisLuma.h"
#include "data/detail/GraphicsImageCodeReaders.h"
#include "data/detail/GraphicsNativeScalarSampling.h"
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

std::optional<double> sampleAnalysisPixel(
    const GraphicsImage& image, int x, int y, AnalysisPixelChannel channel) noexcept
{
    if (x < 0 || y < 0 || x >= image.width || y >= image.height || !image.isValid())
        return std::nullopt;
    using Alignment = GraphicsImageBitAlignment;
    if (image.bitAlignment != Alignment::Packed && image.bitAlignment != Alignment::LeastSignificant
        && image.bitAlignment != Alignment::MostSignificant)
        return std::nullopt;
    using Channel = AnalysisPixelChannel;
    using Family = GraphicsImagePixelFamily;
    const auto info = graphicsImagePixelFormatInfo(image.pixelFormat);
    if (graphicsImageHasWideScalar(image.pixelFormat))
        return channel == Channel::Raw ? std::optional<double>(graphicsImageScalarAt(image, x, y)) : std::nullopt;

    const auto* row = image.data() + static_cast<std::size_t>(y) * image.stride;
    const auto pixel = static_cast<std::size_t>(x);
    if (info.family == Family::YCbCr422) {
        const auto* pair = row + (pixel & ~std::size_t{1}) * 2;
        switch (channel) {
        case Channel::Luma: return pair[(pixel & 1U) * 2U + (info.cbFirst ? 1U : 0U)];
        case Channel::ChromaBlue: return pair[info.cbFirst ? 0 : 1];
        case Channel::ChromaRed: return pair[info.cbFirst ? 2 : 3];
        default: return std::nullopt;
        }
    }

    const bool raw = info.family == Family::Mono || info.family == Family::Binary
        || info.family == Family::Bayer || info.family == Family::BiColor;
    if ((!raw && info.family != Family::Rgb) || (raw != (channel == Channel::Raw)))
        return std::nullopt;
    const auto bits = info.componentBits;
    const auto components = info.componentCount;
    const auto words = detail::usesWordAlignedComponents(image, bits, components);
    const auto read = [&](std::size_t component) {
        return detail::readComponent(row, pixel * components + component, bits, image.bitAlignment, words);
    };
    switch (channel) {
    case Channel::Raw: return read(0);
    case Channel::Red: return read(info.bgr ? 2 : 0);
    case Channel::Green: return read(1);
    case Channel::Blue: return read(info.bgr ? 0 : 2);
    case Channel::Alpha: return info.alpha ? std::optional<double>(read(3)) : std::nullopt;
    case Channel::Luma: {
        const auto rgb = detail::readRgbCodes(row, pixel, bits, components, info.bgr, false, image.bitAlignment, words);
        return detail::bt601Luma(rgb.red, rgb.green, rgb.blue);
    }
    default: return std::nullopt;
    }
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
    detail::visitRectangleSamples(roi, image.width, image.height, [&](int x, int y, int, int) {
        accumulator.add(detail::nativeScalarValueAt(image, x, y));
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
