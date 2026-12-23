#ifdef NDEBUG
#undef NDEBUG
#endif

#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuUnpack.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <limits>
#include <utility>

namespace {
using Format = GraphicsImagePixelFormat;
using Alignment = GraphicsImageBitAlignment;

struct Layout
{
    Format format;
    int bits;
    int components = 1;
    bool bgr = false;
    bool alpha = false;
};

// Do not use production pixel format layout or reader code to encode fixtures.
constexpr Layout layouts[]{
    {Format::Binary, 1}, {Format::Mono8, 8}, {Format::Mono10Packed, 10},
    {Format::Mono12Packed, 12}, {Format::Mono14Packed, 14}, {Format::Mono16, 16},
    {Format::RGB24, 8, 3}, {Format::BGR24, 8, 3, true},
    {Format::RGBA32, 8, 4, false, true}, {Format::BGRA32, 8, 4, true, true},
    {Format::RGBX32, 8, 4}, {Format::RGB30, 10, 3},
    {Format::RGB48, 16, 3}, {Format::BGR48, 16, 3, true},
    {Format::RGBA64, 16, 4, false, true}, {Format::BGRA64, 16, 4, true, true},
    {Format::RGBX64, 16, 4},
    {Format::RGB10Packed, 10, 3}, {Format::RGB12Packed, 12, 3}, {Format::RGB14Packed, 14, 3},
    {Format::BGR10Packed, 10, 3, true}, {Format::BGR12Packed, 12, 3, true}, {Format::BGR14Packed, 14, 3, true},
    {Format::RGBA10Packed, 10, 4, false, true}, {Format::RGBA12Packed, 12, 4, false, true},
    {Format::RGBA14Packed, 14, 4, false, true}, {Format::BGRA10Packed, 10, 4, true, true},
    {Format::BGRA12Packed, 12, 4, true, true}, {Format::BGRA14Packed, 14, 4, true, true},
    {Format::RGBX10Packed, 10, 4}, {Format::RGBX12Packed, 12, 4}, {Format::RGBX14Packed, 14, 4},
};

constexpr unsigned code(int bits, int x, int y, int storageChannel)
{
    return (0xbe15U + 137U * y + 53U * x + 719U * storageChannel) & ((1U << bits) - 1U);
}

void putCode(std::uint8_t* row, int start, int bits, unsigned value)
{
    for (int i = 0; i < bits; ++i)
        if ((value & (1U << i)) != 0)
            row[(start + i) / 8] |= static_cast<std::uint8_t>(1U << ((start + i) % 8));
}

GraphicsImage sourceImage(const Layout& format, Alignment alignment, bool words, int stride)
{
    GraphicsFrameAssembler builder;
    auto result = builder.reserve<std::uint8_t>(3 * stride);
    assert(result);
    auto bytes = std::move(result).value();
    const int storageBits = words ? 16 : format.bits;
    const int active = (5 * format.components * storageBits + 7) / 8;
    const unsigned mask = (1U << format.bits) - 1U;
    for (int y = 0; y < 3; ++y)
    {
        auto* row = bytes.data() + y * stride;
        std::fill(row, row + active, std::uint8_t{0});
        std::fill(row + active, row + stride, std::uint8_t{0xed});
        for (int x = 0; x < 5; ++x)
            for (int c = 0; c < format.components; ++c)
            {
                unsigned value = code(format.bits, x, y, c);
                if (words)
                {
                    if (alignment == Alignment::MostSignificant)
                        value = (value << (16 - format.bits)) | ((1U << (16 - format.bits)) - 1U);
                    else
                        value |= 0xFFFFU ^ mask;
                }
                putCode(row, (x * format.components + c) * storageBits, storageBits, value);
            }
    }
    GraphicsImage image;
    image.pixels = builder.seal(std::move(bytes));
    image.width = 5;
    image.height = 3;
    image.stride = stride;
    image.pixelFormat = format.format;
    image.declaredMonoSourceBits = format.format == Format::Mono16 ? 12 : 0;
    image.bitAlignment = alignment;
    image.frameSequence = 0x10000009bULL;
    return image;
}

void expectImage(const GraphicsImage& image, const Layout& layout,
                 int width, int height, int ox, int oy, int iw, int ih)
{
    const int components = layout.components == 1 ? 1 : (layout.alpha ? 4 : 3);
    assert(image.isValid() && image.width == width && image.height == height);
    assert(image.stride == width * components * 2 && image.bitsPerPixel == components * 16);
    assert(image.frameSequence == 0x10000009bULL);
    assert(image.pixelFormat == (components == 1 ? Format::Mono16 : (layout.alpha ? Format::RGBA64 : Format::RGB48)));
    const int declared = layout.format == Format::Mono16 ? 12 : (components == 1 ? layout.bits : 0);
    assert(image.declaredMonoSourceBits == declared);
    assert(image.pixels.allocation()->state() == GraphicsAllocationState::Published);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const auto* pixel = image.data() + y * image.stride + x * components * 2;
            for (int c = 0; c < components; ++c)
            {
                const auto value = code(layout.bits, ox + x * iw / width, oy + y * ih / height,
                                        layout.bgr && c < 3 ? 2 - c : c);
                assert(pixel[c * 2] == (value & 0xffU));
                assert(pixel[c * 2 + 1] == (value >> 8U));
            }
        }
}

} // namespace

void testUnpackImageCodes()
{
    GraphicsEngine engine({32 * 1024});
    auto author = engine.registerProducer({"unpack codes"}).value();
    auto& context = author.context();
    for (const auto& format : layouts)
    {
        const auto packedMin = (5 * format.components * format.bits + 7) / 8;
        const bool highPacked = format.bits > 8 && format.bits < 16;
        for (const auto alignment : {Alignment::Packed, Alignment::LeastSignificant, Alignment::MostSignificant})
            for (const bool words : {false, true})
            {
                if (words && (!highPacked || alignment == Alignment::Packed))
                    continue;
                const int stride = words ? 5 * format.components * 2 + 3
                    : packedMin + (alignment == Alignment::Packed ? 7 : 0);
                const auto input = sourceImage(format, alignment, words, stride);
                const auto complete = GraphicsCpu::unpackImageCodes(context, input);
                assert(complete && complete.value().data() != input.data());
                expectImage(complete.value(), format, 5, 3, 0, 0, 5, 3);

                GraphicsCpu::UnpackImageOptions options{GraphicsCpu::ImageRect{1, 1, 4, 2}, 3, 4};
                const auto roi = GraphicsCpu::unpackImageCodes(context, input, options);
                assert(roi);
                expectImage(roi.value(), format, 3, 4, 1, 1, 4, 2);

                options = {GraphicsCpu::ImageRect{4, 2, 1, 1}, 0, 0};
                const auto last = GraphicsCpu::unpackImageCodes(context, input, options);
                assert(last);
                expectImage(last.value(), format, 1, 1, 4, 2, 1, 1);
            }
    }
    auto input = sourceImage(layouts[3], Alignment::Packed, false, 8);
    const auto* sourceBytes = input.data();
    assert(GraphicsCpu::unpackImageCodes(context, input, {{}, 2, 0}).error() == GraphicsFrameError::InvalidInput);
    assert(GraphicsCpu::unpackImageCodes(context, input, {GraphicsCpu::ImageRect{-1, 0, 4, 1}})
           .error() == GraphicsFrameError::InvalidInput);
    assert(GraphicsCpu::unpackImageCodes(context, input, {GraphicsCpu::ImageRect{4, 2, 2, 1}})
           .error() == GraphicsFrameError::InvalidInput);
    assert(GraphicsCpu::unpackImageCodes(context, input, {{}, (std::numeric_limits<int>::max)(), 2})
           .error() == GraphicsFrameError::Capacity);
    assert(GraphicsCpu::unpackImageCodes(context, input, {{}, 1024, 1024}).error() == GraphicsFrameError::Capacity);
    for (const auto unsupported : {Format::Mono32, Format::BayerRG8, Format::YCbCr422_8,
                                   Format::BiColorRGBG8, Format::Raw, Format::Jpeg})
    {
        auto bad = input;
        bad.pixelFormat = unsupported;
        assert(GraphicsCpu::unpackImageCodes(context, bad).error() == GraphicsFrameError::InvalidInput);
    }
    auto bad = input;
    bad.bitAlignment = static_cast<Alignment>(99);
    assert(GraphicsCpu::unpackImageCodes(context, bad).error() == GraphicsFrameError::InvalidInput);
    bad = input;
    ++bad.stride;
    assert(GraphicsCpu::unpackImageCodes(context, bad).error() == GraphicsFrameError::InvalidInput);
    bad = input;
    --bad.stride;
    assert(GraphicsCpu::unpackImageCodes(context, bad).error() == GraphicsFrameError::InvalidInput);
    assert(input.data() == sourceBytes);
    assert(engine.stats().publishedBytes == 0 && engine.stats().writableBytes == 0);

    auto retained = GraphicsCpu::unpackImageCodes(context, input);
    assert(retained && engine.stats().managedBytes > 0);
    input = {};
    author = GraphicsProducer{};
    expectImage(retained.value(), layouts[3], 5, 3, 0, 0, 5, 3);
    retained = GraphicsFrameError::InvalidInput;
    assert(engine.stats().managedBytes == 0);
}
