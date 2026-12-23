#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsCpuColorDecode.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

namespace {
using GraphicsCpu::ColorDecodeOptions;
using Format = GraphicsImagePixelFormat;
using Alignment = GraphicsImageBitAlignment;

GraphicsImage sourceImage(const std::vector<std::uint8_t>& bytes, int width, int height,
                          int stride, Format format, Alignment alignment = Alignment::Packed)
{
    GraphicsFrameAssembler builder;
    auto pixels = builder.adopt(std::vector<std::uint8_t>(bytes));
    assert(pixels);
    GraphicsImage image;
    image.pixels = std::move(pixels).value();
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.pixelFormat = format;
    image.bitAlignment = alignment;
    image.frameSequence = 374;
    builder.addImage("sensor", std::move(image));
    auto frame = std::move(builder).publish();
    assert(frame);
    return frame.value().images().front().payload;
}

void bicolorCases()
{
    constexpr std::array<std::array<unsigned, 4>, 3> sample{{
        {10, 21, 52, 83}, {91, 103, 112, 125}, {130, 146, 171, 194}}};
    constexpr Format formats[][3]{
        {Format::BiColorRGBG8, Format::BiColorRGBG10, Format::BiColorRGBG12},
        {Format::BiColorGRGB8, Format::BiColorGRGB10, Format::BiColorGRGB12},
        {Format::BiColorBGRG8, Format::BiColorBGRG10, Format::BiColorBGRG12},
        {Format::BiColorGBGR8, Format::BiColorGBGR10, Format::BiColorGBGR12},
    };
    // Fixed full-frame reference pixels, cropped at an odd X and resampled
    // 3x2 -> 2x3. Clamped corners include repeated samples and exterior halo.
    constexpr std::uint8_t expected[][18]{
        {31,21,101,52,72,112,31,21,101,52,72,112,90,103,101,111,112,112},
        {21,54,103,52,52,114,21,54,103,52,52,114,83,94,103,111,112,114},
        {101,21,31,112,72,52,101,21,31,112,72,52,101,103,90,112,112,111},
        {103,54,21,114,52,52,103,54,21,114,52,52,103,94,83,114,112,111},
    };
    auto context = GraphicsFrameContext::local();
    for (int phase = 0; phase < 4; ++phase)
    {
        for (int depth = 0; depth < 3; ++depth)
        {
            const int bits = 8 + 2 * depth;
            for (const auto alignment : {Alignment::Packed, Alignment::LeastSignificant, Alignment::MostSignificant})
            {
                for (bool useWords : {false, true})
                {
                    if (useWords && (depth == 0 || alignment == Alignment::Packed)) continue;
                    const int row = useWords ? 8 : bits / 2;
                    const int stride = useWords ? 10 : row + 1;
                    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(stride) * 3, 253);
                    for (int y = 0; y < 3; ++y)
                    {
                        auto* buffer = bytes.data() + y * stride;
                        std::fill_n(buffer, row, std::uint8_t{0});
                        for (int x = 0; x < 4; ++x)
                        {
                            const unsigned tail = static_cast<unsigned>(x + y) & ((1U << (bits - 8)) - 1U);
                            const unsigned raw = (sample[y][x] << (bits - 8)) | tail;
                            if (useWords)
                            {
                                const auto word = alignment == Alignment::MostSignificant
                                    ? (raw << (16 - bits)) | ((1U << (16 - bits)) - 1U)
                                    : raw | (0xFFFFU & ~((1U << bits) - 1U));
                                buffer[2 * x] = static_cast<std::uint8_t>(word);
                                buffer[2 * x + 1] = static_cast<std::uint8_t>(word >> 8);
                            }
                            else
                            {
                                for (int n = 0; n < bits; ++n)
                                {
                                    const int position = x * bits + n;
                                    buffer[position / 8] |= ((raw >> n) & 1U) << (position % 8);
                                }
                            }
                        }
                    }
                    // Packed stride is 6/7 for 10/12-bit, also exercising
                    // valid short packed fallback when a word mode is declared.
                    const auto source = sourceImage(bytes, 4, 3, stride, formats[phase][depth], alignment);
                    ColorDecodeOptions options;
                    options.region = GraphicsCpu::ImageRect{1, 0, 3, 2};
                    options.outputWidth = 2;
                    options.outputHeight = 3;
                    for (std::uint8_t mask : {std::uint8_t{7}, std::uint8_t{5}, std::uint8_t{0}})
                    {
                        options.rgbMask = mask;
                        const auto decoded = GraphicsCpu::decodeBiColor(context, source, options);
                        assert(decoded);
                        const auto& image = decoded.value();
                        assert(image.isValid() && image.width == 2 && image.height == 3 && image.stride == 6);
                        assert(image.pixelFormat == Format::RGB24 && image.bitsPerPixel == 24);
                        assert(image.frameSequence == 374 && image.pixels.allocation() != source.pixels.allocation());
                        for (unsigned i = 0; i < 18; ++i)
                            assert(image.data()[i] == ((mask & (1U << (i % 3))) ? expected[phase][i] : 0));
                    }
                    assert(std::equal(bytes.begin(), bytes.end(), source.data()));
                }
            }
        }
    }

    const auto tiny = sourceImage({197, 255}, 1, 1, 2, Format::BiColorRGBG8);
    const auto decoded = GraphicsCpu::decodeBiColor(context, tiny);
    assert(decoded && decoded.value().data()[0] == 197 && decoded.value().data()[1] == 197
        && decoded.value().data()[2] == 197);
}

void ycbcrCases()
{
    constexpr std::uint8_t yFirst[][11]{
        {16,128,235,128,10,240,220,16,255,255,255},
        {100,74,135,174,250,0,20,255,253,253,253},
    };
    constexpr std::array<std::uint8_t, 3> expected[][3]{
        {{235,235,235}, {0,52,209}, {63,255,255}},
        {{200,121,39}, {255,203,23}, {198,0,0}},
    };
    auto context = GraphicsFrameContext::local();
    for (bool cbFirst : {false, true})
    {
        std::vector<std::uint8_t> bytes;
        for (const auto& row : yFirst)
        {
            bytes.insert(bytes.end(), std::begin(row), std::end(row));
            if (cbFirst)
            {
                for (auto i = bytes.size() - 11; i < bytes.size() - 3; i += 2)
                    std::swap(bytes[i], bytes[i + 1]);
            }
        }
        const auto source = sourceImage(bytes, 4, 2, 11,
            cbFirst ? Format::YCbCr422_8_CbYCrY : Format::YCbCr422_8);
        ColorDecodeOptions options;
        options.region = GraphicsCpu::ImageRect{1, 0, 3, 2};
        options.outputWidth = 5;
        options.outputHeight = 3;
        for (std::uint8_t mask : {std::uint8_t{7}, std::uint8_t{2}, std::uint8_t{0}})
        {
            options.rgbMask = mask;
            const auto decoded = GraphicsCpu::decodeYcbcr422(context, source, options);
            assert(decoded);
            const auto& image = decoded.value();
            assert(image.isValid() && image.width == 5 && image.height == 3 && image.stride == 20);
            assert(image.frameSequence == 374 && image.pixelFormat == Format::RGBA32 && image.bitsPerPixel == 32);
            assert(image.pixels.allocation() != source.pixels.allocation());
            for (int y = 0; y < 3; ++y)
            {
                for (int x = 0; x < 5; ++x)
                {
                    const auto* pixel = image.data() + y * 20 + x * 4;
                    const auto& rgb = expected[y * 2 / 3][x * 3 / 5];
                    for (unsigned ch = 0; ch < 3; ++ch)
                        assert(pixel[ch] == ((mask & (1U << ch)) ? rgb[ch] : 0));
                    assert(pixel[3] == 255);
                }
            }
        }
        assert(std::equal(bytes.begin(), bytes.end(), source.data()));
        auto odd = source;
        odd.width = 3;
        assert(GraphicsCpu::decodeYcbcr422(context, odd).error() == GraphicsFrameError::InvalidInput);
        auto shortStride = source;
        shortStride.stride = 7;
        assert(GraphicsCpu::decodeYcbcr422(context, shortStride).error() == GraphicsFrameError::InvalidInput);
        options.region = GraphicsCpu::ImageRect{3, 0, 2, 2};
        assert(GraphicsCpu::decodeYcbcr422(context, source, options).error() == GraphicsFrameError::InvalidInput);
        options.region.reset();
        options.rgbMask = 8;
        assert(GraphicsCpu::decodeYcbcr422(context, source, options).error() == GraphicsFrameError::InvalidInput);
        options.rgbMask = 7;
        options.outputWidth = (std::numeric_limits<int>::max)();
        assert(GraphicsCpu::decodeYcbcr422(context, source, options).error() == GraphicsFrameError::Capacity);
        assert(GraphicsCpu::decodeBiColor(context, source).error() == GraphicsFrameError::InvalidInput);
    }
}
} // namespace

void testCpuColorDecode()
{
    bicolorCases();
    ycbcrCases();
}
