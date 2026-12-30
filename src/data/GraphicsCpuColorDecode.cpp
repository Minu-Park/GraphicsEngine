#include "data/GraphicsCpuColorDecode.h"

#include "data/detail/ColorDecodeRows.h"
#include "data/detail/GraphicsImageOutput.h"

namespace GraphicsCpu {
namespace {
using graphics::detail::ColorRaster;

[[nodiscard]] std::optional<ColorRaster> describe(
    const GraphicsImageReader& source, const ColorDecodeOptions& options) noexcept
{
    if (!source.isValid() || (options.rgbMask & ~0x07U)) return std::nullopt;
    const auto rect = options.region.value_or(ImageRect{0, 0, source.width, source.height});
    if (rect.x < 0 || rect.y < 0 || rect.width <= 0 || rect.height <= 0
        || rect.width > source.width || rect.height > source.height
        || rect.x > source.width - rect.width || rect.y > source.height - rect.height)
        return std::nullopt;
    const bool natural = options.outputWidth == 0 && options.outputHeight == 0;
    const int width = natural ? rect.width : options.outputWidth;
    const int height = natural ? rect.height : options.outputHeight;
    if (width <= 0 || height <= 0) return std::nullopt;
    return ColorRaster{rect.x, rect.y, rect.width, rect.height, width, height, options.rgbMask};
}

template <class Rows>
GraphicsResult<GraphicsImageHandle> render(GraphicsFrameContext& context, const ColorRaster& raster,
    const GraphicsPixelFormat format, const Rows& rows)
{
    return detail::writeImage(context, "decoded", raster.outputWidth, raster.outputHeight, format, 0U,
        [&](std::uint8_t* const first, const std::size_t stride) {
        for (int y = 0; y < raster.outputHeight; ++y) rows.write(y, first + static_cast<std::size_t>(y) * stride);
    });
}
} // namespace

GraphicsResult<GraphicsImageHandle> decodeBiColor(GraphicsFrameContext& context,
    const GraphicsImageReader& source, ColorDecodeOptions options)
{
    const auto& format = source.info;
    if (format.family != GraphicsImagePixelFamily::BiColor)
        return GraphicsFrameError::InvalidInput;
    const auto raster = describe(source, options);
    if (!raster) return GraphicsFrameError::InvalidInput;
    return render(context, *raster, GraphicsPixelFormat::RGB8,
        graphics::detail::BiColorRows(source, format.cfa, format.componentBits, *raster));
}

GraphicsResult<GraphicsImageHandle> decodeYcbcr422(GraphicsFrameContext& context,
    const GraphicsImageReader& source, ColorDecodeOptions options)
{
    const auto& format = source.info;
    if (format.family != GraphicsImagePixelFamily::YCbCr422)
        return GraphicsFrameError::InvalidInput;
    const auto raster = describe(source, options);
    if (!raster) return GraphicsFrameError::InvalidInput;
    return render(context, *raster, GraphicsPixelFormat::RGBa8,
        graphics::detail::Ycbcr422Rows(source.data(), static_cast<std::size_t>(source.stride),
            source.info.cbFirst, *raster));
}
} // namespace GraphicsCpu
