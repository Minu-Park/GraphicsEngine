#include "data/GraphicsCpuBayer.h"

#include "data/detail/BayerRasterRows.h"
#include "engine/GraphicsFrameInternals.h"

#include <limits>
#include <new>
#include <utility>

namespace GraphicsCpu {
namespace
{
[[nodiscard]] bool fits(const int start, const int length, const int extent) noexcept
{
    return start >= 0 && length > 0 && length <= extent && start <= extent - length;
}
} // namespace

GraphicsResult<GraphicsImage> demosaicBayer(GraphicsFrameContext& context,
    const GraphicsImage& source, const BayerDecodeOptions options)
{
    const auto& format = graphicsImagePixelFormatInfo(source.pixelFormat);
    if (format.family != GraphicsImagePixelFamily::Bayer || !source.isValid() || !source.data()
        || (options.rgbMask & ~0x07U) != 0)
        return GraphicsFrameError::InvalidInput;

    using Alignment = GraphicsImageBitAlignment;
    if (source.bitAlignment != Alignment::Packed && source.bitAlignment != Alignment::LeastSignificant
        && source.bitAlignment != Alignment::MostSignificant)
        return GraphicsFrameError::InvalidInput;
    const int bits = format.componentBits;
    const bool wordAligned = graphics::detail::usesBayerWords(source, bits);

    const auto region = options.region.value_or(ImageRect{0, 0, source.width, source.height});
    if (!fits(region.x, region.width, source.width) || !fits(region.y, region.height, source.height))
        return GraphicsFrameError::InvalidInput;
    const bool natural = options.outputWidth == 0 && options.outputHeight == 0;
    const int width = natural ? region.width : options.outputWidth;
    const int height = natural ? region.height : options.outputHeight;
    if (width <= 0 || height <= 0) return GraphicsFrameError::InvalidInput;
    if (width > (std::numeric_limits<int>::max)() / 3)
        return GraphicsFrameError::Capacity;
    const int stride = width * 3;
    const auto rowBytes = static_cast<std::size_t>(stride);
    if (static_cast<std::size_t>(height) > (std::numeric_limits<std::size_t>::max)() / rowBytes)
        return GraphicsFrameError::Capacity;

    try
    {
        GraphicsFrameAssembler builder(context);
        auto reservation = builder.reserve<std::uint8_t>(rowBytes * static_cast<std::size_t>(height));
        if (!reservation) return reservation.error();
        auto output = std::move(reservation).value();
        if (bits == 8 && options.rgbMask == 0x07 && region.x == 0 && region.y == 0
            && region.width == source.width && region.height == source.height
            && width == source.width && height == source.height)
        {
            const graphics::detail::Bayer8Rows rows{source.data(), static_cast<std::size_t>(source.stride),
                source.width, source.height, graphics::detail::bayer8Cell(format.cfa)};
            for (int y = 0; y < height; ++y)
                graphics::detail::demosaicBayer8Row(rows, y, output.data() + static_cast<std::size_t>(y) * rowBytes);
        }
        else
        {
            const graphics::detail::BayerRasterRows rows(source, format.cfa, bits, wordAligned,
                {region.x, region.y, region.width, region.height, width, height, options.rgbMask});
            for (int y = 0; y < height; ++y)
                rows.write(y, output.data() + static_cast<std::size_t>(y) * rowBytes);
        }

        GraphicsImage image;
        image.pixels = builder.seal(std::move(output));
        image.width = width;
        image.height = height;
        image.stride = stride;
        image.pixelFormat = GraphicsImagePixelFormat::RGB24;
        image.bitsPerPixel = 24;
        image.frameSequence = source.frameSequence;
        builder.addImage("demosaiced", std::move(image));
        auto published = std::move(builder).publish();
        if (!published) return published.error();
        return published.value().images().front().payload;
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
}
} // namespace GraphicsCpu
