#include "data/GraphicsCpuUnpack.h"

#include "data/detail/GraphicsImageCodeReaders.h"
#include "engine/GraphicsFrameInternals.h"

#include <limits>
#include <new>
#include <utility>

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

GraphicsResult<GraphicsImage> unpackImageCodes(
    GraphicsFrameContext& context, const GraphicsImage& source, const UnpackImageOptions options)
{
    using Family = GraphicsImagePixelFamily;
    using Alignment = GraphicsImageBitAlignment;
    using Format = GraphicsImagePixelFormat;
    const auto& info = graphicsImagePixelFormatInfo(source.pixelFormat);
    const bool color = info.family == Family::Rgb;
    const bool monochrome = info.family == Family::Binary
        || (info.family == Family::Mono && info.componentBits <= 16U);
    if ((!color && !monochrome) || !source.isValid()
        || (source.bitAlignment != Alignment::Packed && source.bitAlignment != Alignment::LeastSignificant
            && source.bitAlignment != Alignment::MostSignificant))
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
    if (width > (std::numeric_limits<int>::max)() / bytesPerPixel)
        return GraphicsFrameError::Capacity;
    const int stride = width * bytesPerPixel;
    const auto rowBytes = static_cast<std::size_t>(stride);
    if (static_cast<std::size_t>(height) > (std::numeric_limits<std::size_t>::max)() / rowBytes)
        return GraphicsFrameError::Capacity;

    try
    {
        GraphicsFrameAssembler builder(context);
        auto reservation = builder.reserve<std::uint8_t>(rowBytes * static_cast<std::size_t>(height));
        if (!reservation)
            return reservation.error();
        auto output = std::move(reservation).value();
        const bool words = detail::usesWordAlignedComponents(source, info.componentBits, info.componentCount);
        for (int y = 0; y < height; ++y)
        {
            const int sourceY = area.y + detail::nearestSourceCoordinate(y, height, area.height);
            const auto* input = source.data() + static_cast<std::size_t>(sourceY) * source.stride;
            auto* row = output.data() + static_cast<std::size_t>(y) * rowBytes;
            for (int x = 0; x < width; ++x)
            {
                const int sourceX = area.x + detail::nearestSourceCoordinate(x, width, area.width);
                auto* pixel = row + static_cast<std::size_t>(x) * bytesPerPixel;
                if (color)
                {
                    const auto codes = detail::readRgbCodes(input, static_cast<std::size_t>(sourceX),
                        info.componentBits, info.componentCount, info.bgr, info.alpha, source.bitAlignment, words);
                    writeCode(pixel, codes.red);
                    writeCode(pixel + 2, codes.green);
                    writeCode(pixel + 4, codes.blue);
                    if (info.alpha)
                        writeCode(pixel + 6, codes.alpha);
                }
                else
                    writeCode(pixel, detail::readMonoCode(input, sourceX, info.componentBits, source.bitAlignment, words));
            }
        }

        GraphicsImage image;
        image.pixels = builder.seal(std::move(output));
        image.width = width;
        image.height = height;
        image.stride = stride;
        image.pixelFormat = color ? (info.alpha ? Format::RGBA64 : Format::RGB48) : Format::Mono16;
        image.bitsPerPixel = bytesPerPixel * 8;
        if (monochrome)
        {
            const auto declared = source.declaredMonoSourceBits;
            image.declaredMonoSourceBits = info.componentBits > 8U && declared > 0U && declared <= 16U
                ? declared : info.componentBits;
        }
        image.frameSequence = source.frameSequence;
        builder.addImage("unpacked", std::move(image));
        auto published = std::move(builder).publish();
        if (!published)
            return published.error();
        return published.value().images().front().payload;
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
}

} // namespace GraphicsCpu
