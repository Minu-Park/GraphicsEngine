#include "data/GraphicsCpuUnpack.h"

#include "data/detail/GraphicsImageCodeReaders.h"
#include "data/detail/GraphicsImageOutput.h"

namespace GraphicsCpu {
namespace {

[[nodiscard]] bool fits(int start, int extent, int size) noexcept
{
    return start >= 0 && extent > 0 && extent <= size && start <= size - extent;
}

void writeCode(std::uint8_t* target, std::uint16_t code) noexcept
{
    target[0] = static_cast<std::uint8_t>(code & 0xffU);
    target[1] = static_cast<std::uint8_t>(code >> 8U);
}

} // namespace

GraphicsResult<GraphicsImageHandle> unpackImageCodes(
    GraphicsFrameContext& context, const GraphicsImageReader& source, const UnpackImageOptions options)
{
    using Family = GraphicsImagePixelFamily;
    using Format = GraphicsPixelFormat;
    const auto& info = source.info;
    const bool color = info.family == Family::Rgb;
    const bool monochrome = info.family == Family::Binary
        || (info.family == Family::Mono && info.componentBits <= 16U);
    if ((!color && !monochrome) || !source.isValid())
        return GraphicsFrameError::InvalidInput;

    const auto area = options.region.value_or(ImageRect{0, 0, source.width, source.height});
    if (!fits(area.x, area.width, source.width) || !fits(area.y, area.height, source.height))
        return GraphicsFrameError::InvalidInput;
    const bool natural = options.outputWidth == 0 && options.outputHeight == 0;
    const int width = natural ? area.width : options.outputWidth;
    const int height = natural ? area.height : options.outputHeight;
    if (width <= 0 || height <= 0)
        return GraphicsFrameError::InvalidInput;

    const int components = color ? (info.alpha ? 4 : 3) : 1;
    const int bytesPerPixel = components * 2;
    std::uint8_t significantBits = 0;
    if (monochrome)
    {
        const auto reported = source.significantBits;
        significantBits = info.componentBits > 8 && reported > 0U && reported <= 16U
            ? reported : static_cast<std::uint8_t>(info.componentBits);
    }

    return detail::writeImage(context, "unpacked", width, height,
        color ? (info.alpha ? Format::RGBa16 : Format::RGB16) : Format::Mono16, significantBits,
        [&](std::uint8_t* const first, const std::size_t stride) {
        for (int y = 0; y < height; ++y)
        {
            const int sourceY = area.y + detail::nearestSourceCoordinate(y, height, area.height);
            const auto* input = source.data() + static_cast<std::size_t>(sourceY) * source.stride;
            auto* row = first + static_cast<std::size_t>(y) * stride;
            for (int x = 0; x < width; ++x)
            {
                const int sourceX = area.x + detail::nearestSourceCoordinate(x, width, area.width);
                auto* pixel = row + static_cast<std::size_t>(x) * bytesPerPixel;
                if (color)
                {
                    const auto codes = detail::readRgbCodes(input, static_cast<std::size_t>(sourceX),
                        info.componentBits, info.componentCount, info.bgr, info.alpha, source.packing);
                    writeCode(pixel, codes.red);
                    writeCode(pixel + 2, codes.green);
                    writeCode(pixel + 4, codes.blue);
                    if (info.alpha)
                        writeCode(pixel + 6, codes.alpha);
                }
                else
                    writeCode(pixel, detail::readMonoCode(input, sourceX, info.componentBits, source.packing));
            }
        }
    });
}
} // namespace GraphicsCpu
