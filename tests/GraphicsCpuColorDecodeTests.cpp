#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsCpuColorDecode.h"
#include "GraphicsStandardRgbPlanarSourceFixture.h"
#include "GraphicsStandardRgbAlignedSourceFixture.h"
#include "GraphicsStandardYcbcr420SourceFixture.h"
#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuProcessing.h"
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
using Alignment = GraphicsImagePacking;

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
    image.packing = alignment;
    image.frameSequence = 374;
    builder.addImage("sensor", std::move(image));
    auto frame = std::move(builder).publish();
    assert(frame);
    return frame.value().images().front().payload;
}

void bicolorCases()
{
    // Four pixels of two samples in each row.
    constexpr std::array<std::array<unsigned, 8>, 3> sample{{
        {10, 21, 52, 83, 31, 42, 63, 74},
        {91, 103, 112, 125, 130, 141, 152, 163},
        {170, 181, 192, 203, 214, 225, 236, 247}}};
    constexpr Format formats[][3]{
        {Format::BiColorRGBG8, Format::BiColorRGBG10, Format::BiColorRGBG12},
        {Format::BiColorGRGB8, Format::BiColorGRGB10, Format::BiColorGRGB12},
        {Format::BiColorBGRG8, Format::BiColorBGRG10, Format::BiColorBGRG12},
        {Format::BiColorGBGR8, Format::BiColorGBGR10, Format::BiColorGBGR12},
    };
    // Fixed full-frame reference pixels, cropped at an odd X and resampled
    // 3x2 -> 2x3. The left column takes a color from the pixel outside of the crop.
    constexpr std::uint8_t expected[][18]{
        {20,83,52,31,42,57,20,83,52,31,42,57,110,125,112,130,141,132},
        {31,52,83,42,31,78,31,52,83,42,31,78,122,112,125,141,130,144},
        {52,83,20,57,42,31,52,83,20,57,42,31,112,125,110,132,141,130},
        {83,52,31,78,31,42,83,52,31,78,31,42,125,112,122,144,130,141},
    };
    auto context = GraphicsFrameContext::local();
    for (int phase = 0; phase < 4; ++phase)
    {
        for (int depth = 0; depth < 3; ++depth)
        {
            const int bits = 8 + 2 * depth;
            for (const auto alignment : {Alignment::Packed, Alignment::LowBits, Alignment::HighBits})
            {
                {
                    const bool useWords = alignment != Alignment::Packed;
                    if (useWords && depth == 0) continue;
                    const int row = useWords ? 16 : bits;
                    const int stride = row + (useWords ? 2 : 1);
                    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(stride) * 3, 253);
                    for (int y = 0; y < 3; ++y)
                    {
                        auto* buffer = bytes.data() + y * stride;
                        std::fill_n(buffer, row, std::uint8_t{0});
                        for (int x = 0; x < 8; ++x)
                        {
                            const unsigned tail = static_cast<unsigned>(x + y) & ((1U << (bits - 8)) - 1U);
                            const unsigned raw = (sample[y][x] << (bits - 8)) | tail;
                            if (useWords)
                            {
                                const auto word = alignment == Alignment::HighBits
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

                    // Analysis reads both stored codes of a pixel, and no color that the pixel does not have.
                    using Channel = GraphicsCpu::AnalysisPixelChannel;
                    const auto code = [&](const int x) {
                        return static_cast<double>((sample[1][x] << (bits - 8)) | ((x + 1U) & ((1U << (bits - 8)) - 1U)));
                    };
                    const bool greenFirst = phase == 1 || phase == 3;
                    for (int x = 0; x < 4; ++x)
                    {
                        assert(GraphicsCpu::sampleAnalysisPixel(source, x, 1, Channel::Green) == code(2 * x + !greenFirst));
                        assert(GraphicsCpu::sampleAnalysisPixel(source, x, 1, Channel::RedOrBlue)
                               == code(2 * x + greenFirst));
                        assert(!GraphicsCpu::sampleAnalysisPixel(source, x, 1, Channel::Raw));
                        assert(!GraphicsCpu::sampleAnalysisPixel(source, x, 1, Channel::Red));
                    }
                }
            }
        }
    }

    const auto tiny = sourceImage({197, 90}, 1, 1, 2, Format::BiColorRGBG8);
    const auto decoded = GraphicsCpu::decodeBiColor(context, tiny);
    assert(decoded && decoded.value().data()[0] == 197 && decoded.value().data()[1] == 90
        && decoded.value().data()[2] == 90);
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

void testCpuRgbPlanarSource()
{
    using namespace GraphicsStandardRgbPlanarSourceFixture;
    using Channel = GraphicsCpu::AnalysisPixelChannel;
    GraphicsEngine engine({4096});
    auto producer = engine.registerProducer({"RGB planar fixture"}).value();

    // Full original planes from a benign normal acquisition, with distinct
    // row padding. The projection never changes or claims an alias of them.
    for (bool next : {false, true})
    {
        const auto raw = bytes(next);
        const auto original = sourceFrame(producer.context(), raw, next);
        assert(original && !original.value().hasImage());
        const auto& before = *original.value().firstSourceComponent();

        const auto projected = GraphicsCpu::deriveRgbPlanarView(
            producer.context(), original.value(), "rgb-source", "rgb-view");
        assert(projected && !original.value().hasImage());
        const auto& after = *projected.value().firstSourceComponent();
        const auto& output = *projected.value().firstImage();

        assert(projected.value().sourceComponents().size() == 1U);
        assert(projected.value().images().size() == 1U);
        assert(output.descriptor.id == "rgb-view" && output.descriptor.sampleAliases.empty());
        assert(output.descriptor.derivedFromSources.size() == 1U);
        const auto& reference = output.descriptor.derivedFromSources.front();
        assert(reference.sourceComponentId == "rgb-source" && !reference.partIndex);
        assert(after.descriptor.id == before.descriptor.id);
        assert(projected.value().metadata().frameIndex == original.value().metadata().frameIndex);
        assert(output.descriptor.groupId == before.descriptor.groupId);
        assert(output.descriptor.capture.attributes.size() == before.descriptor.capture.attributes.size());
        assert(after.payload.layout.format == before.payload.layout.format);
        for (std::size_t part = 0U; part < raw.size(); ++part)
        {
            assert(after.payload.layout.parts[part].format == before.payload.layout.parts[part].format);
            const auto& originalSpan = before.payload.partBytes[part];
            const auto& retainedSpan = after.payload.partBytes[part];
            assert(retainedSpan.data() == originalSpan.data());
            assert(retainedSpan.size() == raw[part].size());
            assert(std::equal(raw[part].begin(), raw[part].end(), retainedSpan.begin()));
            assert(output.payload.pixels.allocation() != retainedSpan.allocation());
        }
        const auto& image = output.payload;
        const auto expected = interleavedCodes(raw);
        assert(image.isValid() && image.pixelFormat == GraphicsImagePixelFormat::RGB24);
        assert(image.width == width && image.height == height && image.stride == width * 3);
        assert(image.pixels.size() == 18U);
        assert(std::equal(expected.begin(), expected.end(), image.pixels.begin()));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, Channel::Red)
                       == raw[0][std::size_t(y * strides[0] + x)]);
                assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, Channel::Green)
                       == raw[1][std::size_t(y * strides[1] + x)]);
                assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, Channel::Blue)
                       == raw[2][std::size_t(y * strides[2] + x)]);
                assert(!GraphicsCpu::sampleAnalysisPixel(image, x, y, Channel::Alpha));
            }
        std::size_t spans = 0U, bytes = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; bytes += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(projected.value(), count);
        assert(spans == 4U && bytes == 48U);
    }
    // Valid planar source with no separately reported/documented plane
    // identities remains intact but is outside this narrow interpretation.
    const auto unknown = sourceFrame(producer.context(), bytes(), false, false);
    assert(unknown && !unknown.value().hasImage());
    assert(!GraphicsCpu::deriveRgbPlanarView(producer.context(), unknown.value(), "rgb-source", "rgb-view"));
    assert(!unknown.value().hasImage() && unknown.value().firstSourceComponent()->payload.isValid());
}

void testCpuRgbWordPlanarSource()
{
    using namespace GraphicsStandardRgbPlanarSourceFixture;
    using Channel = GraphicsCpu::AnalysisPixelChannel;
    constexpr Channel channels[]{Channel::Red, Channel::Green, Channel::Blue};
    GraphicsEngine engine({4096});
    auto producer = engine.registerProducer({"RGB word planar fixture"}).value();

    for (const auto& spec : wordCases)
    {
        for (bool next : {false, true})
        {
            const auto raw = wordBytes(spec, next);
            const auto source = sourceFrame(producer.context(), raw, wordLayout(spec), next);
            assert(source && !source.value().hasImage());
            const auto projected = GraphicsCpu::deriveRgbPlanarView(producer.context(), source.value(),
                "rgb-source", "rgb-view");
            assert(projected && !source.value().hasImage());
            const auto& before = *source.value().firstSourceComponent();
            const auto& retained = *projected.value().firstSourceComponent();
            const auto& result = *projected.value().firstImage();
            assert(result.descriptor.sampleAliases.empty() && result.descriptor.derivedFromSources.size() == 1U);
            assert(result.descriptor.derivedFromSources[0].sourceComponentId == before.descriptor.id
                   && !result.descriptor.derivedFromSources[0].partIndex);
            assert(retained.payload.layout.format == before.payload.layout.format);
            assert(projected.value().metadata().frameIndex == source.value().metadata().frameIndex);
            for (std::size_t p = 0; p < raw.size(); ++p)
            {
                const auto& a = before.payload.partBytes[p];
                const auto& b = retained.payload.partBytes[p];
                assert(a.data() == b.data() && b.size() == raw[p].size());
                assert(std::equal(raw[p].begin(), raw[p].end(), b.begin()));
                assert(retained.payload.layout.parts[p].format == before.payload.layout.parts[p].format);
                assert(retained.payload.layout.parts[p].byteOrder == GraphicsSampleByteOrder::LittleEndian);
                assert(b.allocation() != result.payload.pixels.allocation());
            }
            const auto& image = result.payload;
            assert(image.isValid() && image.pixelFormat == spec.output && image.packing == spec.packing);
            assert(image.width == width && image.height == height && image.stride == width * 6);
            const auto expected = interleavedCodes(raw, wordStrides, 2);
            assert(image.pixels.size() == expected.size() && image.pixels.size() == 36U);
            assert(std::equal(expected.begin(), expected.end(), image.pixels.begin()));
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    for (std::size_t p = 0; p < 3U; ++p)
                        assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, channels[p]) == wordCode(spec, x, y, p, next));
                    assert(!GraphicsCpu::sampleAnalysisPixel(image, x, y, Channel::Alpha));
                }
            std::size_t spans = 0U, readable = 0U;
            auto count = [&](const auto& span, std::size_t, std::size_t) {
                if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
            };
            graphics_frame_detail::forEachSpan(projected.value(), count);
            assert(spans == 4U && readable == 86U); // 50 original + 36 newly derived bytes
        }
        // Both are legitimate source records. The standard ID alone does
        // not establish transport byte order for a multi-byte word.
        for (const auto order : {GraphicsSampleByteOrder::BigEndian, GraphicsSampleByteOrder::Unspecified})
        {
            const auto raw = wordBytes(spec, false, order);
            const auto source = sourceFrame(producer.context(), raw, wordLayout(spec, order));
            assert(source && !GraphicsCpu::deriveRgbPlanarView(producer.context(), source.value(),
                "rgb-source", "rgb-view"));
            assert(!source.value().hasImage());
            for (std::size_t p = 0; p < raw.size(); ++p)
                assert(std::equal(raw[p].begin(), raw[p].end(),
                    source.value().firstSourceComponent()->payload.partBytes[p].begin()));
        }
    }
}

void testCpuBgrAlignedSource()
{
    using namespace GraphicsStandardRgbAlignedSourceFixture;
    using C = GraphicsCpu::AnalysisPixelChannel;
    GraphicsEngine engine({4096});
    auto producer = engine.registerProducer({"BGR aligned fixture"}).value();
    auto& context = producer.context();
    const auto raw = bytes(true);
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 41U;
    auto original = builder.addSourceComponent("aligned-bgr", layout(bgrCode),
        {{raw.data(), raw.size()}}, "BGR aligned", "capture");
    original.capture().attributes.setReal("ExposureTime", 32.5, "us");
    const auto source = builder.publish();
    assert(source && !source.value().hasImage());
    const auto& before = *source.value().firstSourceComponent();
    assert(graphicsSourceCanAliasImage(before.payload.layout, 0U, raw.size()));

    // The exact BGR8a32 layout now supports a native, opaque BGRX view.
    // Explicitly requesting BGR24 below must still produce a separate raster.
    GraphicsFrameBuilder direct(context);
    direct.addSourceComponent("aligned-bgr", layout(bgrCode), {{raw.data(), raw.size()}});
    direct.addSourceImageView("bgr-view", "aligned-bgr", 0U);
    const auto aliased = direct.publish();
    assert(aliased && aliased.value().sourceComponents().size() == 1U && aliased.value().images().size() == 1U);
    const auto& aliasSource = *aliased.value().firstSourceComponent();
    const auto& aliasOutput = *aliased.value().firstImage();
    const auto& native = aliasOutput.payload;
    assert(native.pixelFormat == GraphicsImagePixelFormat::BGRX32 && native.stride == stride);
    assert(native.data() == aliasSource.payload.partBytes[0].data() && native.pixels.size() == raw.size());
    assert(std::equal(raw.begin(), raw.end(), native.pixels.begin()));
    assert(aliasOutput.descriptor.sampleAliases.size() == 1U && aliasOutput.descriptor.derivedFromSources.empty());
    assert(aliasOutput.descriptor.sampleAliases.front().sourceComponentId == aliasSource.descriptor.id);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            assert(GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Red) == colors[y][x][0]);
            assert(GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Green) == colors[y][x][1]);
            assert(GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Blue) == colors[y][x][2]);
            assert(!GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Alpha));
        }

    const auto derived = GraphicsCpu::deriveBgrAlignedView(context, source.value(), "aligned-bgr", "bgr-view");
    assert(derived && !source.value().hasImage());
    assert(derived.value().sourceComponents().size() == 1U && derived.value().images().size() == 1U);
    const auto& after = *derived.value().firstSourceComponent();
    const auto& output = *derived.value().firstImage();
    assert(after.payload.layout.format == before.payload.layout.format);
    assert(after.payload.partBytes[0].data() == before.payload.partBytes[0].data());
    assert(std::equal(raw.begin(), raw.end(), after.payload.partBytes[0].begin()));
    assert(output.descriptor.sampleAliases.empty() && output.descriptor.derivedFromSources.size() == 1U);
    assert(output.descriptor.derivedFromSources.front().sourceComponentId == before.descriptor.id);
    assert(!output.descriptor.derivedFromSources.front().partIndex);
    assert(output.descriptor.groupId == before.descriptor.groupId);
    assert(output.descriptor.capture.attributes.size() == before.descriptor.capture.attributes.size());
    assert(derived.value().metadata().frameIndex == source.value().metadata().frameIndex);
    const auto& image = output.payload;
    assert(image.isValid() && image.pixelFormat == GraphicsImagePixelFormat::BGR24);
    assert(image.width == width && image.height == height && image.stride == width * 3);
    assert(image.pixels.size() == std::size_t(width * height * 3));
    assert(image.data() != after.payload.partBytes[0].data());
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const auto* stored = image.data() + y * image.stride + x * 3;
            const auto* originalPixel = raw.data() + y * stride + x * 4;
            assert(std::equal(stored, stored + 3, originalPixel));
            assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Red) == colors[y][x][0]);
            assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Green) == colors[y][x][1]);
            assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Blue) == colors[y][x][2]);
            assert(!GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Alpha));
        }
    std::size_t spans = 0U, readable = 0U;
    auto count = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
    };
    graphics_frame_detail::forEachSpan(derived.value(), count);
    assert(spans == 2U && readable == 48U);
}

void testCpuYcbcr420Source()
{
    using namespace GraphicsStandardYcbcr420SourceFixture;
    GraphicsEngine engine({4096});
    auto producer = engine.registerProducer({"Dart E semiplanar fixture"}).value();
    auto& context = producer.context();
    for (const auto& strides : {std::array<int,2>{4,4}, std::array<int,2>{6,8}})
        for (const bool completeReport : {false, true})
        {
            const auto originalBytes = bytes(strides);
            const auto declared = layout(strides);
            const auto source = sourceFrame(context, originalBytes, declared, completeReport);
            assert(source && !source.value().hasImage());
            const auto& before = *source.value().firstSourceComponent();
            assert(GraphicsCpu::canDeriveYcbcr420View(before.payload));
            const auto derived = GraphicsCpu::deriveYcbcr420View(context, source.value(), before.descriptor.id, "view");
            assert(derived && !source.value().hasImage());
            assert(derived.value().sourceComponents().size() == 1U && derived.value().images().size() == 1U);
            const auto& after = *derived.value().firstSourceComponent();
            const auto& output = *derived.value().firstImage();
            assert(after.payload.layout.format == declared.format && after.payload.partBytes.size() == 2U);
            for (std::size_t p = 0; p < originalBytes.size(); ++p)
            {
                assert(after.payload.layout.parts[p].extent->width == declared.parts[p].extent->width);
                assert(after.payload.layout.parts[p].extent->height == declared.parts[p].extent->height);
                assert(after.payload.layout.parts[p].raster->rowStrideBits == declared.parts[p].raster->rowStrideBits);
                assert(after.payload.partBytes[p].allocation() == before.payload.partBytes[p].allocation());
                assert(after.payload.partBytes[p].data() == before.payload.partBytes[p].data());
                assert(after.payload.partBytes[p].size() == originalBytes[p].size());
                assert(std::equal(originalBytes[p].begin(), originalBytes[p].end(), after.payload.partBytes[p].begin()));
                assert(output.payload.data() != after.payload.partBytes[p].data());
            }
            assert(output.descriptor.sampleAliases.empty() && output.descriptor.derivedFromSources.size() == 1U);
            assert(output.descriptor.derivedFromSources.front().sourceComponentId == before.descriptor.id);
            assert(!output.descriptor.derivedFromSources.front().partIndex);
            assert(output.descriptor.groupId == before.descriptor.groupId);
            assert(output.descriptor.capture.attributes.size() == before.descriptor.capture.attributes.size());
            assert(derived.value().metadata().frameIndex == source.value().metadata().frameIndex);
            assert(output.descriptor.rasterCoverage.has_value() == completeReport);
            if (completeReport)
                assert(std::holds_alternative<GraphicsCompleteRasterCoverage>(output.descriptor.rasterCoverage->coverage));
            const auto& image = output.payload;
            assert(image.isValid() && image.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8);
            assert(image.width == width && image.height == height && image.stride == width * 2);
            assert(image.pixels.size() == derivedCodes.size());
            assert(std::equal(derivedCodes.begin(), derivedCodes.end(), image.pixels.begin()));
            // The existing full-range typed presenter converts the derived
            // exact code pairs, including distinct chroma groups in the grid.
            const auto color = GraphicsCpu::decodeYcbcr422(context, image);
            assert(color && color.value().pixelFormat == GraphicsImagePixelFormat::RGBA32);
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const auto i = std::size_t(y * color.value().stride + x * 4);
                    for (std::size_t c = 0; c < 3; ++c)
                        assert(color.value().pixels.at(i + c) == rgb[y][x][c]);
                    assert(color.value().pixels.at(i + 3) == 255U);
                }
        }
}

void testCpuColorDecode()
{
    bicolorCases();
    ycbcrCases();
    testCpuRgbPlanarSource();
    testCpuRgbWordPlanarSource();
    testCpuBgrAlignedSource();
    testCpuYcbcr420Source();
}
