#ifdef NDEBUG
#undef NDEBUG
#endif

#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuBayer.h"
#include "data/GraphicsCpuProcessing.h"
#include "engine/GraphicsImageWriter.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <utility>

namespace
{
void assertUniformRgb(const GraphicsImage& image, int width, int height,
                      const std::array<std::uint8_t, 3>& expected)
{
    assert(image.isValid() && image.pixelFormat == GraphicsImagePixelFormat::RGB24);
    assert(image.width == width && image.height == height && image.stride == 3 * width);
    for (int y = 0; y < height; ++y) {
        const auto* const row = image.data() + y * image.stride;
        for (int x = 0; x < width; ++x)
            assert(std::equal(expected.begin(), expected.end(), row + 3 * x));
    }
}
} // namespace

void testDemosaicBayer()
{
    GraphicsEngine engine({1024});
    auto producer = engine.registerProducer({"bayer"}).value();
    auto& context = producer.context();
    using Format = GraphicsImagePixelFormat;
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
        GraphicsImageWriterSource spec;
        spec.data = bytes.data(); spec.size = bytes.size();
        spec.width = 5; spec.height = 3; spec.stride = 8; spec.pixelFormat = pattern.format;
        GraphicsFrameAssembler builder;
        const auto raw = writeGraphicsImage(builder, spec);
        const auto output = GraphicsCpu::demosaicBayer(context, raw);
        assert(output && output.value().data() != raw.data());
        assertUniformRgb(output.value(), 5, 3, color);
        assert(std::equal(bytes.begin(), bytes.end(), raw.data()));
    }

    GraphicsImage retained;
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
        GraphicsImageWriterSource spec;
        spec.data = bytes.data(); spec.size = bytes.size();
        spec.width = 5; spec.height = 3; spec.stride = 11; spec.pixelFormat = Format::BayerRG12;
        spec.bitAlignment = GraphicsImageBitAlignment::Packed;
        GraphicsFrameAssembler builder;
        const auto raw = writeGraphicsImage(builder, spec);
        assert(raw.isValid());
        sourceLife = raw.pixels.allocation()->life();
        GraphicsCpu::BayerDecodeOptions options;
        options.region = GraphicsCpu::ImageRect{1, 1, 3, 1};
        options.rgbMask = 0x05;
        auto result = GraphicsCpu::demosaicBayer(context, raw, options);
        assert(result && result.value().data() != raw.data());
        retained = std::move(result).value();
        assertUniformRgb(retained, 3, 1, {0x32, 0x00, 0xbb});

        // Some producers label short packed rows as word-aligned. When
        // valid packed bytes fit but full words do not, obey the same fallback
        // as the Viewer (stride 9 < width*2, but the active packed row is 8).
        const std::array<std::uint8_t, 27> shortRows{
            0x21, 0x63, 0x75, 0x21, 0x63, 0x75, 0x21, 0x03, 0xf1,
            0x56, 0xa7, 0xbb, 0x56, 0xa7, 0xbb, 0x56, 0x07, 0xf2,
            0x21, 0x63, 0x75, 0x21, 0x63, 0x75, 0x21, 0x03, 0xf3};
        auto shortSpec = spec;
        shortSpec.data = shortRows.data();
        shortSpec.size = shortRows.size();
        shortSpec.stride = 9;
        for (auto alignment : {GraphicsImageBitAlignment::LeastSignificant, GraphicsImageBitAlignment::MostSignificant}) {
            shortSpec.bitAlignment = alignment;
            const auto shortRaw = writeGraphicsImage(builder, shortSpec);
            const auto fallback = GraphicsCpu::demosaicBayer(context, shortRaw, options);
            assert(fallback);
            assertUniformRgb(fallback.value(), 3, 1, {0x32, 0x00, 0xbb});
            assert(std::equal(shortRows.begin(), shortRows.end(), shortRaw.data()));
        }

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
        auto badStride = raw;
        badStride.stride = 7;
        assert(GraphicsCpu::demosaicBayer(context, badStride).error() == GraphicsFrameError::InvalidInput);
        GraphicsEngine tight({8});
        auto owner = tight.registerProducer({"bayer-capacity"}).value();
        assert(GraphicsCpu::demosaicBayer(owner.context(), raw).error() == GraphicsFrameError::Capacity);
        assert(tight.stats().managedBytes == 0);
        assert(std::equal(bytes.begin(), bytes.end(), raw.data()));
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
