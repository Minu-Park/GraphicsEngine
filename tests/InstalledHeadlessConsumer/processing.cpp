#ifdef NDEBUG
#undef NDEBUG
#endif

#include <data/GraphicsCpuBayer.h>
#include <data/GraphicsCpuUnpack.h>
#include <data/GraphicsCpuHistogram.h>
#include <data/GraphicsCpuImageProfile.h>
#include <data/GraphicsCpuProcessing.h>
#include <data/GraphicsCpuProjection.h>
#include <data/GraphicsCpuRangeProfile.h>
#ifdef WITH_MANAGED_ENGINE
#include <backend/GraphicsEngine.h>
#include <data/GraphicsRenderSource.h>
#endif
#include <engine/GraphicsImageWriter.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>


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

void installedUnpackPreservesRgbOrderAndAlpha(GraphicsFrameContext& context)
{
    // Stored BGRA12 has an MSB word per component and padding on the odd row.
    constexpr std::array<std::uint16_t, 12> bgra{
        21, 43, 65, 87, 0xfed, 0x123, 0x234, 0x7ab, 0xdac, 0x24e, 0x81f, 0x101};
    std::array<std::uint8_t, 26> bytes{};
    bytes.fill(0xe1);
    for (std::size_t i = 0; i < bgra.size(); ++i)
    {
        const auto word = static_cast<std::uint16_t>((bgra[i] << 4U) | 0x0fU);
        bytes[2 * i] = static_cast<std::uint8_t>(word);
        bytes[2 * i + 1] = static_cast<std::uint8_t>(word >> 8U);
    }
    GraphicsImageWriterSource spec;
    spec.data = bytes.data(); spec.size = bytes.size();
    spec.width = 3; spec.height = 1; spec.stride = 26;
    spec.pixelFormat = GraphicsImagePixelFormat::BGRA12Packed;
    spec.bitAlignment = GraphicsImageBitAlignment::MostSignificant;
    spec.frameSequence = 23;
    GraphicsFrameBuilder builder;
    const auto raw = writeGraphicsImage(builder, spec);
    const auto output = GraphicsCpu::unpackImageCodes(context, raw, {GraphicsCpu::ImageRect{1, 0, 2, 1}, 3, 1});
    constexpr std::array<std::uint8_t, 24> expected{
        0x34, 0x02, 0x23, 0x01, 0xed, 0x0f, 0xab, 0x07,
        0x34, 0x02, 0x23, 0x01, 0xed, 0x0f, 0xab, 0x07,
        0x1f, 0x08, 0x4e, 0x02, 0xac, 0x0d, 0x01, 0x01};
    assert(output && output.value().pixelFormat == GraphicsImagePixelFormat::RGBA64
           && output.value().frameSequence == 23 && output.value().stride == 24
           && output.value().data() != raw.data() && output.value().pixels.size() == expected.size());
    assert(std::equal(expected.begin(), expected.end(), output.value().data()));
    assert(std::equal(bytes.begin(), bytes.end(), raw.data()));
}

void installedUnpackKeepsRgb24InItsSourceCodeRange(GraphicsFrameContext& context)
{
    // White and a nonuniform RGB24 pixel are codes, not full-range RGB48 colors.
    constexpr std::array<std::uint8_t, 6> rgb{255, 255, 255, 128, 1, 240};
    GraphicsImageWriterSource spec;
    spec.data = rgb.data();
    spec.size = rgb.size();
    spec.width = 2;
    spec.height = 1;
    spec.stride = 6;
    spec.pixelFormat = GraphicsImagePixelFormat::RGB24;
    GraphicsFrameBuilder builder;
    const auto source = writeGraphicsImage(builder, spec);
    const auto result = GraphicsCpu::unpackImageCodes(context, source);
    constexpr std::array<std::uint8_t, 12> expected{
        255, 0, 255, 0, 255, 0, 128, 0, 1, 0, 240, 0};
    assert(result && result.value().pixelFormat == GraphicsImagePixelFormat::RGB48
           && result.value().width == 2 && result.value().height == 1
           && result.value().pixels.size() == expected.size());
    assert(std::equal(expected.begin(), expected.end(), result.value().data()));
}

void installedBayerProducesOwnedRgb(GraphicsFrameContext& context)
{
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
        GraphicsFrameBuilder builder;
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
        GraphicsFrameBuilder builder;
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
#ifdef WITH_MANAGED_ENGINE
        GraphicsEngine tight({8});
        auto owner = tight.registerProducer({"bayer-capacity"}).value();
        assert(GraphicsCpu::demosaicBayer(owner.context(), raw).error() == GraphicsFrameError::Capacity);
        assert(tight.stats().managedBytes == 0);
#endif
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
}

int main()
{
    const std::uint8_t source[]{3, 9, 253, 3, 9, 253};
    GraphicsImageWriterSource spec;
    spec.data = source;
    spec.size = sizeof(source);
    spec.width = 2;
    spec.height = 2;
    spec.stride = 3;
    spec.pixelFormat = GraphicsImagePixelFormat::Mono8;
#ifdef WITH_MANAGED_ENGINE
    constexpr std::size_t budget = 1024;
    GraphicsEngine engine({budget});
    auto author = engine.registerProducer({"native-author"}).value();
    auto& context = author.context();
#else
    auto& context = GraphicsFrameContext::local();
#endif
    installedBayerProducesOwnedRgb(context);
    installedUnpackPreservesRgbOrderAndAlpha(context);
    installedUnpackKeepsRgb24InItsSourceCodeRange(context);
    GraphicsFrameBuilder builder(context);
    auto input = writeGraphicsImage(builder, spec);
    assert(input.isValid() && input.stride == 3 && input.data()[2] == 253);
    builder.addImage("native-mono", input);
    auto frame = std::move(builder).publish();
    assert(frame);
#ifdef WITH_MANAGED_ENGINE
    assert(!GraphicsRenderSource::make("imaging", {0, 7}, frame.value()));
    auto packet = GraphicsRenderSource::make("imaging", {11, 7}, std::move(frame).value());
    assert(packet && packet->sourceId() == "imaging" && packet->revision().generation == 11
           && packet->revision().sequence == 7);
    const auto view = packet->images();
#else
    const auto view = frame.value().images();
#endif
    const auto& a = view.front().payload;
    assert(GraphicsCpu::demosaicBayer(context, a).error() == GraphicsFrameError::InvalidInput);
    assert(view.front().descriptor.id == "native-mono" && a.data() == input.data());
    input = {};

    auto result = GraphicsCpu::analyze(a);
    assert(result && result.value().total == 4 && result.value().count == 4 && result.value().mean == 6
           && result.value().stddev == 3);
    const auto& bins = result.value().binCounts;
    assert(bins.size() == 256 && bins[3] == 2 && bins[9] == 2 && bins[253] == 0);
    // This rectangle includes only the left column. The right column and
    // the inter-row padding must not contribute to the installed ROI API.
    const GraphicsCpu::RectangleRoi leftColumn{0, 0.5, 1, 2, 0};
    const auto measured = GraphicsCpu::measureRectangle(a, leftColumn);
    assert(measured && measured.value().total == 2 && measured.value().count == 2
           && measured.value().minimum == 3 && measured.value().maximum == 3
           && measured.value().mean == 3 && measured.value().stddev == 0);

    const auto imageLine = GraphicsCpu::profileImageLine(a, {7, 1, -7, 1});
    assert(imageLine && imageLine->line.x1 == 1 && imageLine->line.x2 == 0
           && imageLine->line.y1 == 1 && imageLine->line.y2 == 1);
    assert(imageLine->distance == std::vector<double>({0, 1})
           && imageLine->values == std::vector<double>({9, 3})
           && imageLine->statistics.count == 2 && imageLine->statistics.mean == 6);

    HistogramBinPlanInput mono8;
    mono8.declaredMaximum = 255;
    mono8.integralCodes = true;
    mono8.denseExactBinCount = 256;
    const auto rectangleHistogram = GraphicsCpu::histogramRectangle(a, leftColumn, mono8);
    assert(rectangleHistogram);
    const auto& histogram = rectangleHistogram.value();
    assert(histogram.plan.valid && histogram.plan.discreteUnitBins
           && histogram.statistics.total == 2 && histogram.statistics.count == 2);
    std::vector<std::uint64_t> expectedBins(256);
    expectedBins[3] = 2;
    assert(histogram.binCounts == expectedBins);

    GraphicsFrameBuilder rangeBuilder(context);
    RangeFrame range;
    range.width = 3;
    range.height = 1;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.xScale = 250;
    range.xOffset = 1000;
    range.yOffset = 2000;
    range.zScale = 2;
    range.zOffset = -50;
    range.zValues = rangeBuilder.adopt(std::vector<float>{150, 950, 400}).value();
    range.validMask = rangeBuilder.adopt(std::vector<std::uint8_t>{1, 0, 1}).value();
    range.confidence = rangeBuilder.adopt(std::vector<float>{10, 20, 30}).value();
    range.confidenceValidMask = rangeBuilder.adopt(std::vector<std::uint8_t>{0, 1, 0}).value();
    rangeBuilder.addRange("calibrated-range", range);
    const auto rangeFrame = std::move(rangeBuilder).publish();
    assert(rangeFrame && rangeFrame.value().ranges().size() == 1);
    const auto& payload = rangeFrame.value().ranges().front().payload;
    const auto* const originalDepth = payload.zValues.data();
    constexpr auto outputUnit = GraphicsLengthUnit::Millimeter;
    const GraphicsCpu::PixelLine requested{-10, 0, 10, 0};
    const auto profile = GraphicsCpu::profileRangeLine(payload, RangeFrameChannel::Range, outputUnit, requested);
    assert(profile && profile->distanceUnit == outputUnit && profile->endpoints);
    assert(profile->line.x1 == 0 && profile->line.x2 == 2 && profile->line.y1 == 0 && profile->line.y2 == 0);
    assert(profile->endpoints->x1 == 1 && profile->endpoints->x2 == 1.5
           && profile->endpoints->y1 == 2 && profile->endpoints->y2 == 2);
    assert(profile->distance == std::vector<double>({0, 0.25, 0.5}));
    assert(profile->values.size() == 3 && profile->values[0] == 0.25
           && std::isnan(profile->values[1]) && profile->values[2] == 0.75);
    assert(profile->statistics.total == 3 && profile->statistics.count == 2
           && profile->statistics.mean == 0.5 && profile->statistics.stddev == 0.25);

    // An auxiliary field uses its own mask and unscaled values, even where
    // depth is masked. A read does not change the frame or earlier result.
    const auto confidence = GraphicsCpu::profileRangeLine(
        payload, RangeFrameChannel::Confidence, outputUnit, requested);
    assert(confidence && confidence->distance == profile->distance && confidence->values.size() == 3
           && std::isnan(confidence->values[0]) && confidence->values[1] == 20 && std::isnan(confidence->values[2]));
    assert(confidence->statistics.total == 3 && confidence->statistics.count == 1
           && confidence->statistics.mean == 20);
    const auto absent = GraphicsCpu::profileRangeLine(payload, RangeFrameChannel::Intensity, outputUnit, requested);
    assert(absent && absent->distance == profile->distance && absent->values.size() == 3
           && std::isnan(absent->values[0]) && std::isnan(absent->values[1]) && std::isnan(absent->values[2])
           && absent->statistics.total == 3 && absent->statistics.count == 0);
    // Masked depth keeps geometric axis support, but is not a valid mean.
    const auto projection = GraphicsCpu::projectRectangle(
        payload, RangeFrameChannel::Range, outputUnit, {1, 0, 3, 1, 0});
    assert(projection && projection->coordinateUnit == outputUnit
           && projection->total == 3 && projection->count == 2);
    const auto& horizontal = projection->horizontal.bins;
    const auto& vertical = projection->vertical.bins;
    assert(horizontal.size() == 3 && vertical.size() == 1);
    assert(horizontal[0].position == 0.125 && horizontal[0].mean == 0.25);
    assert(horizontal[1].position == 0.375 && horizontal[1].total == 1
           && horizontal[1].count == 0 && std::isnan(horizontal[1].mean));
    assert(horizontal[2].position == 0.625 && horizontal[2].mean == 0.75);
    assert(vertical[0].total == 3 && vertical[0].count == 2 && vertical[0].mean == 0.5);
    assert(payload.zValues.data() == originalDepth && payload.zValues[1] == 950
           && profile->values[0] == 0.25 && std::isnan(profile->values[1]));

    const GraphicsCpu::ImagePlacement first{{0, 0, 2, 2}, 0, 0};
    const GraphicsCpu::ImagePlacement second{{0, 0, 2, 2}, 1, 0};
    assert(GraphicsCpu::compose(context, 2, 2, a, first, a, second).error()
           == GraphicsFrameError::InvalidInput);
#ifdef WITH_MANAGED_ENGINE
    // Valid placement, but even before accounting for the input, the output
    // exceeds the producer's entire Engine budget.
    assert(GraphicsCpu::compose(context, 128, 16, a, first, a, second).error()
           == GraphicsFrameError::Capacity);
#endif
    auto b = GraphicsCpu::compose(context, 3, 2, a, first, a, second);
    assert(b && b.value().stride == 3 && b.value().data() != a.data());
#ifdef WITH_MANAGED_ENGINE
    author = GraphicsProducer{};
#endif
    for (int y = 0; y < 2; ++y) {
        const auto* row = b.value().data() + y * b.value().stride;
        assert(row[0] == 3 && row[1] == 3 && row[2] == 9);
        assert(a.data()[y * a.stride] == 3 && a.data()[y * a.stride + 1] == 9);
    }
}
