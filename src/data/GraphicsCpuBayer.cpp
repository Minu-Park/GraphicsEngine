#include "data/GraphicsCpuBayer.h"

#include "data/detail/BayerRasterRows.h"
#include "data/detail/GraphicsImageOutput.h"

namespace GraphicsCpu {
namespace
{
[[nodiscard]] bool fits(const int start, const int length, const int extent) noexcept
{
    return start >= 0 && length > 0 && length <= extent && start <= extent - length;
}
} // namespace

GraphicsResult<GraphicsImageHandle> demosaicBayer(GraphicsFrameContext& context,
    const GraphicsImageReader& source, const BayerDecodeOptions options)
{
    const auto& format = source.info;
    if (format.family != GraphicsImagePixelFamily::Bayer || !source.isValid() || !source.data()
        || (options.rgbMask & ~0x07U) != 0)
        return GraphicsFrameError::InvalidInput;

    const int bits = format.componentBits;

    const auto region = options.region.value_or(ImageRect{0, 0, source.width, source.height});
    if (!fits(region.x, region.width, source.width) || !fits(region.y, region.height, source.height))
        return GraphicsFrameError::InvalidInput;
    const bool natural = options.outputWidth == 0 && options.outputHeight == 0;
    const int width = natural ? region.width : options.outputWidth;
    const int height = natural ? region.height : options.outputHeight;
    if (width <= 0 || height <= 0) return GraphicsFrameError::InvalidInput;

    return detail::writeImage(context, "demosaiced", width, height, GraphicsPixelFormat::RGB8, 0U,
        [&](std::uint8_t* const first, const std::size_t stride) {
        if (bits == 8 && options.rgbMask == 0x07 && region.x == 0 && region.y == 0
            && region.width == source.width && region.height == source.height
            && width == source.width && height == source.height)
        {
            const graphics::detail::Bayer8Rows rows{source.data(), static_cast<std::size_t>(source.stride),
                source.width, source.height, graphics::detail::bayer8Cell(format.cfa)};
            for (int y = 0; y < height; ++y)
                graphics::detail::demosaicBayer8Row(rows, y, first + static_cast<std::size_t>(y) * stride);
        }
        else
        {
            const graphics::detail::BayerRasterRows rows(source, format.cfa, bits,
                {region.x, region.y, region.width, region.height, width, height, options.rgbMask});
            for (int y = 0; y < height; ++y)
                rows.write(y, first + static_cast<std::size_t>(y) * stride);
        }
    });
}
} // namespace GraphicsCpu
