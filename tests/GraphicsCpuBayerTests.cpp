#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsImageFixture.h"
#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuBayer.h"
#include "data/GraphicsCpuProcessing.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace
{
void assertUniformRgb(const GraphicsImageHandle& handle, int width, int height,
                      const std::array<std::uint8_t, 3>& expected)
{
    const GraphicsImageReader image(handle);
    assert(image.isValid() && imageFormat(handle) == GraphicsPixelFormat::RGB8);
    assert(image.width == width && image.height == height && image.stride == 3 * width);
    for (int y = 0; y < height; ++y) {
        const auto* const row = image.data() + y * image.stride;
        for (int x = 0; x < width; ++x)
            assert(std::equal(expected.begin(), expected.end(), row + 3 * x));
    }
}
} // namespace

/** The same samples give the same colors, however they lie in memory. */
void testDemosaicBayerPackings()
{
    using Format = GraphicsPixelFormat;
    enum Packing { LowBits, HighBits, Packed, PackedPairs };
    struct Case { unsigned bits; Format lowBits, packed, pairs; GraphicsMosaicPattern pattern; };
    using Role = GraphicsChannelRole;
    const Case cases[]{
        {10U, Format::BayerRG10, Format::BayerRG10p, Format::BayerRG10Packed, {2U, 2U, {Role::Red, Role::Green, Role::Green, Role::Blue}}},
        {12U, Format::BayerGB12, Format::BayerGB12p, Format::BayerGB12Packed, {2U, 2U, {Role::Green, Role::Blue, Role::Red, Role::Green}}},
        {14U, Format::BayerBG14, Format::BayerBG14p, Format::Unknown, {2U, 2U, {Role::Blue, Role::Green, Role::Green, Role::Red}}}};
    GraphicsEngine engine({1U << 20U});
    auto producer = engine.registerProducer({"bayer-packings"}).value();
    constexpr int width = 22, height = 7;
    for (const auto& item : cases) {
        const unsigned bits = item.bits;
        std::vector<GraphicsImageHandle> images;
        for (const auto packing : {LowBits, HighBits, Packed, PackedPairs}) {
            if (packing == PackedPairs && item.pairs == Format::Unknown) continue;
            const std::size_t rowBytes = packing == PackedPairs ? width / 2U * 3U
                : packing == Packed ? (width * bits + 7U) / 8U : width * 2U;
            const auto stride = rowBytes + 3U;
            std::vector<std::uint8_t> bytes(stride * height);
            const auto set = [&](const std::size_t row, const std::size_t bit, const unsigned value) {
                bytes[row * stride + bit / 8U] |= static_cast<std::uint8_t>(value << (bit % 8U));
            };
            for (std::size_t y = 0; y < height; ++y)
                for (std::size_t x = 0; x < width; ++x) {
                    const auto code = static_cast<unsigned>((y * 7919U + x * 2741U + 13U) % (1U << bits));
                    for (unsigned bit = 0; bit < bits; ++bit) {
                        std::size_t position = x * bits + bit;
                        if (packing == LowBits) position = x * 16U + bit;
                        if (packing == HighBits) position = x * 16U + 16U - bits + bit;
                        if (packing == PackedPairs)
                            position = x / 2U * 24U + (bit + 8U < bits ? 8U + x % 2U * 4U + bit
                                                                       : x % 2U * 16U + bit + 8U - bits);
                        set(y, position, (code >> bit) & 1U);
                    }
                }
            ImageSamples image{width, height, packing == LowBits ? item.lowBits : packing == Packed ? item.packed
                : packing == PackedPairs ? item.pairs : Format::Unknown, bytes, static_cast<int>(stride)};
            if (packing == HighBits)
                image.arrangement = SampleArrangement{{Role::Mosaic}, bits, 16U, true, GraphicsSampleType::Unsigned, item.pattern};
            images.push_back(publishedImage(image));
            assert(images.back());
        }
        for (const int scale : {1, 3}) { // Interpolated, and one color cell for each pixel.
            GraphicsCpu::BayerDecodeOptions options;
            options.outputWidth = width / scale;
            options.outputHeight = height / scale;
            const auto words = GraphicsCpu::demosaicBayer(producer.context(), images.front(), options);
            assert(words);
            for (const auto& image : images) {
                const auto colors = GraphicsCpu::demosaicBayer(producer.context(), image, options);
                assert(colors && imageCodes(colors.value()) == imageCodes(words.value()));
            }
        }
    }
}

void testDemosaicBayer()
{
    GraphicsEngine engine({1024});
    auto producer = engine.registerProducer({"bayer"}).value();
    auto& context = producer.context();
    using Format = GraphicsPixelFormat;
    struct Pattern { Format format; std::array<unsigned, 4> order; };
    constexpr Pattern patterns[]{
        {Format::BayerRG8, {0, 1, 1, 2}}, {Format::BayerGR8, {1, 0, 2, 1}},
        {Format::BayerGB8, {1, 2, 0, 1}}, {Format::BayerBG8, {2, 1, 1, 0}},
    };
    constexpr std::array<std::uint8_t, 3> color{29, 103, 177};
    for (const auto& pattern : patterns) {
        std::array<std::uint8_t, 24> bytes{};
        bytes.fill(249);
        for (unsigned y = 0; y != 3; ++y)
            for (unsigned x = 0; x != 5; ++x)
                bytes[y * 8 + x] = color[pattern.order[(y % 2) * 2 + x % 2]];
        const auto raw = publishedImage({5, 3, pattern.format, {bytes.begin(), bytes.end()}, 8});
        const auto output = GraphicsCpu::demosaicBayer(context, raw);
        assert(output && imageBytes(output.value()).data() != imageBytes(raw).data());
        assertUniformRgb(output.value(), 5, 3, color);
        assert(std::equal(bytes.begin(), bytes.end(), imageBytes(raw).data()));
    }

    GraphicsImageHandle retained;
    GraphicsAllocationLifeRef sourceLife;
    {
        // Explicit RG 12-bit little-endian packed rows. The high eight bits
        // are 0x32/0x75/0xbb; padding is outside the active samples.
        constexpr std::array<std::uint8_t, 11> rg{
            0x21, 0x63, 0x75, 0x21, 0x63, 0x75, 0x21, 0x03, 0xfa, 0xfb, 0xfc};
        constexpr std::array<std::uint8_t, 11> gb{
            0x56, 0xa7, 0xbb, 0x56, 0xa7, 0xbb, 0x56, 0x07, 0xfd, 0xfe, 0xff};
        std::array<std::uint8_t, 33> bytes{};
        std::copy(rg.begin(), rg.end(), bytes.begin());
        std::copy(gb.begin(), gb.end(), bytes.begin() + 11);
        std::copy(rg.begin(), rg.end(), bytes.begin() + 22);
        ImageSamples samples{5, 3, Format::BayerRG12p, {bytes.begin(), bytes.end()}, 11};
        const auto raw = publishedImage(samples);
        assert(raw);
        sourceLife = imageBytes(raw).allocation()->life();
        GraphicsCpu::BayerDecodeOptions options;
        options.region = GraphicsCpu::ImageRect{1, 1, 3, 1};
        options.rgbMask = 0x05;
        auto result = GraphicsCpu::demosaicBayer(context, raw, options);
        assert(result && imageBytes(result.value()).data() != imageBytes(raw).data());
        retained = std::move(result).value();
        assertUniformRgb(retained, 3, 1, {0x32, 0x00, 0xbb});

        // Rows that are too short for 16-bit words are refused, not read as packed ones.
        auto shortRows = samples;
        shortRows.stride = 9;
        assert(publishedImage(shortRows));
        shortRows.format = Format::BayerRG12;
        assert(!publishedImage(shortRows));

        options.outputWidth = 2;
        options.outputHeight = 2;
        options.rgbMask = 0x07;
        const auto scaled = GraphicsCpu::demosaicBayer(context, raw, options);
        assert(scaled);
        assertUniformRgb(scaled.value(), 2, 2, {0x32, 0x75, 0xbb});

        options.region = GraphicsCpu::ImageRect{4, 1, 2, 1};
        assert(GraphicsCpu::demosaicBayer(context, raw, options).error() == GraphicsFrameError::InvalidInput);
        options = {};
        options.outputWidth = 2; // Partial dimensions are not implicit resampling.
        assert(GraphicsCpu::demosaicBayer(context, raw, options).error() == GraphicsFrameError::InvalidInput);
        options = {};
        options.rgbMask = 0x80;
        assert(GraphicsCpu::demosaicBayer(context, raw, options).error() == GraphicsFrameError::InvalidInput);
        samples.stride = 7;
        assert(!publishedImage(samples));
        assert(GraphicsCpu::demosaicBayer(context, GraphicsImageHandle()).error() == GraphicsFrameError::InvalidInput);
        GraphicsEngine tight({8});
        auto owner = tight.registerProducer({"bayer-capacity"}).value();
        assert(GraphicsCpu::demosaicBayer(owner.context(), raw).error() == GraphicsFrameError::Capacity);
        assert(tight.stats().managedBytes == 0);
        assert(std::equal(bytes.begin(), bytes.end(), imageBytes(raw).data()));
    }
    assert(!sourceLife.alive());
    assertUniformRgb(retained, 3, 1, {0x32, 0x00, 0xbb});
    using Channel = GraphicsCpu::AnalysisPixelChannel;
    assert(GraphicsCpu::sampleAnalysisPixel(retained, 2, 0, Channel::Red) == 50);
    assert(GraphicsCpu::sampleAnalysisPixel(retained, 2, 0, Channel::Blue) == 187);
    const auto luma = GraphicsCpu::sampleAnalysisPixel(retained, 2, 0, Channel::Luma);
    assert(luma && std::abs(*luma - 36.268) < 1e-9);
    assert(!GraphicsCpu::sampleAnalysisPixel(retained, 3, 0, Channel::Luma));
    assert(!GraphicsCpu::sampleAnalysisPixel(retained, 2, 0, Channel::Alpha));
}
