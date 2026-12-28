#ifdef NDEBUG
#undef NDEBUG
#endif

#include "backend/GraphicsEngine.h"
#include "GraphicsStandardLowBitMonoSourceFixture.h"
#include "GraphicsStandardSignedMonoSourceFixture.h"
#include "data/GraphicsCpuUnpack.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace {
using Format = GraphicsImagePixelFormat;
using Packing = GraphicsImagePacking;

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
    {Format::Binary, 1}, {Format::Mono8, 8}, {Format::Mono10, 10},
    {Format::Mono12, 12}, {Format::Mono14, 14}, {Format::Mono16, 16},
    {Format::RGB24, 8, 3}, {Format::BGR24, 8, 3, true},
    {Format::RGBA32, 8, 4, false, true}, {Format::BGRA32, 8, 4, true, true},
    {Format::RGBX32, 8, 4},
    {Format::RGB48, 16, 3}, {Format::BGR48, 16, 3, true},
    {Format::RGBA64, 16, 4, false, true}, {Format::BGRA64, 16, 4, true, true},
    {Format::RGBX64, 16, 4},
    {Format::RGB10, 10, 3}, {Format::RGB12, 12, 3}, {Format::RGB14, 14, 3},
    {Format::BGR10, 10, 3, true}, {Format::BGR12, 12, 3, true}, {Format::BGR14, 14, 3, true},
    {Format::RGBA10, 10, 4, false, true}, {Format::RGBA12, 12, 4, false, true},
    {Format::RGBA14, 14, 4, false, true}, {Format::BGRA10, 10, 4, true, true},
    {Format::BGRA12, 12, 4, true, true}, {Format::BGRA14, 14, 4, true, true},
    {Format::RGBX10, 10, 4}, {Format::RGBX12, 12, 4}, {Format::RGBX14, 14, 4},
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

/** Stores two codes in three bytes: high byte, both low parts, high byte. */
void putPairedCode(std::uint8_t* row, int index, int bits, unsigned value)
{
    auto* pair = row + index / 2 * 3;
    const bool second = index % 2 != 0;
    const unsigned low = value & ((1U << (bits - 8)) - 1U);
    pair[second ? 2 : 0] = static_cast<std::uint8_t>(value >> (bits - 8));
    pair[1] |= static_cast<std::uint8_t>(second ? low << 4U : low);
}

GraphicsImage sourceImage(const Layout& format, Packing packing, int stride)
{
    GraphicsFrameAssembler builder;
    auto result = builder.reserve<std::uint8_t>(3 * stride);
    assert(result);
    auto bytes = std::move(result).value();
    const bool words = packing == Packing::LowBits || packing == Packing::HighBits;
    const int storageBits = words ? 16 : format.bits;
    const int active = packing == Packing::PackedPairs ? 8 : (5 * format.components * storageBits + 7) / 8;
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
                if (packing == Packing::PackedPairs)
                {
                    putPairedCode(row, x, format.bits, value);
                    continue;
                }
                if (words)
                {
                    if (packing == Packing::HighBits)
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
    image.packing = packing;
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
        for (const auto packing : {Packing::Packed, Packing::LowBits, Packing::HighBits, Packing::PackedPairs})
            for (const int padding : {0, 7})
            {
                const auto rowBytes = GraphicsImageValidation::minimumRowBytes(format.format, packing, 5);
                if (!GraphicsImageValidation::supportsPacking(format.format, packing))
                {
                    assert(rowBytes == 0U);
                    continue;
                }
                const auto input = sourceImage(format, packing, static_cast<int>(rowBytes) + padding);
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
    auto input = sourceImage(layouts[3], Packing::Packed, 8);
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
    // A row that is too short for its packing is refused, not read as another one.
    for (const auto packing : {Packing::LowBits, Packing::HighBits, static_cast<Packing>(99)})
    {
        bad.packing = packing;
        assert(GraphicsCpu::unpackImageCodes(context, bad).error() == GraphicsFrameError::InvalidInput);
    }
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


void testLowBitMonoSource()
{
    using namespace GraphicsStandardLowBitMonoSourceFixture;
    GraphicsEngine engine({4096});
    auto producer = engine.registerProducer({"low-bit mono fixture"}).value();
    auto& context = producer.context();
    for (const bool continuous : {false, true})
    for (const auto& spec : formats)
    {
        const auto raw = continuous ? continuousBytes(spec)
            : std::vector<std::uint8_t>(spec.bytes.begin(), spec.bytes.end());
        const auto original = sourceFrame(context, spec, continuous);
        assert(original && !original.value().hasImage());
        const auto& before = *original.value().firstSourceComponent();
        auto projected = GraphicsCpu::deriveLowBitMonoView(context, original.value(),
            "mono-source", "mono-view");
        assert(projected && !original.value().hasImage());
        assert(projected.value().images().size() == 1U);
        assert(projected.value().sourceComponents().size() == 1U);
        const auto& after = *projected.value().firstSourceComponent();
        const auto& output = *projected.value().firstImage();
        assert(after.payload.layout.format == before.payload.layout.format);
        assert(after.payload.layout.parts[0].source.partId == 3U);
        assert(after.payload.partBytes[0].data() == before.payload.partBytes[0].data());
        assert(after.payload.layout.parts[0].raster->boundary == (continuous
            ? GraphicsSampleRowBoundary::ImageContinuous : GraphicsSampleRowBoundary::LinePadded));
        assert(after.payload.partBytes[0].size() == raw.size());
        assert(std::equal(raw.begin(), raw.end(), after.payload.partBytes[0].begin()));
        assert(output.descriptor.groupId == before.descriptor.groupId);
        assert(output.descriptor.capture.attributes.size() == before.descriptor.capture.attributes.size());
        assert(output.descriptor.sampleAliases.empty() && output.descriptor.derivedFromSources.size() == 1U);
        assert(output.descriptor.derivedFromSources.front().sourceComponentId == before.descriptor.id);
        assert(!output.descriptor.derivedFromSources.front().partIndex);
        assert(projected.value().metadata().frameIndex == original.value().metadata().frameIndex);
        const auto& image = output.payload;
        assert(image.isValid() && image.pixelFormat == GraphicsImagePixelFormat::Mono16);
        assert(image.width == width && image.height == height && image.stride == width * 2);
        assert(image.packing == Packing::Packed && image.declaredMonoSourceBits == spec.bits);
        assert(image.pixels.allocation() != after.payload.partBytes[0].allocation());
        assert(image.pixels.size() == width * height * 2U);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value = spec.samples[y * width + x];
                assert(image.data()[y * image.stride + 2 * x] == value);
                assert(image.data()[y * image.stride + 2 * x + 1] == 0U);
                assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == value);
            }
        std::size_t spans = 0U, bytes = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; bytes += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(projected.value(), count);
        assert(spans == 2U && bytes == raw.size() + width * height * 2U);
    }
}


void testSignedMonoSource()
{
    using namespace GraphicsStandardSignedMonoSourceFixture;
    GraphicsEngine engine({4096});
    auto producer = engine.registerProducer({"signed mono fixture"}).value();
    auto& context = producer.context();
    const auto original = sourceFrame(context);
    assert(original && !original.value().hasImage());
    const auto& before = *original.value().firstSourceComponent();
    assert(!graphicsSourceCanAliasImage(before.payload.layout, 0U, bytes.size()));
    auto projected = GraphicsCpu::deriveSignedMonoView(context, original.value(), "signed-source", "signed-view");
    assert(projected && !original.value().hasImage());
    assert(projected.value().sourceComponents().size() == 1U);
    assert(projected.value().images().size() == 1U);
    const auto& after = *projected.value().firstSourceComponent();
    const auto& output = *projected.value().firstImage();
    assert(after.payload.layout.format == before.payload.layout.format);
    assert(after.payload.partBytes[0].data() == before.payload.partBytes[0].data());
    assert(after.payload.partBytes[0].size() == bytes.size());
    assert(std::equal(bytes.begin(), bytes.end(), after.payload.partBytes[0].begin()));
    assert(output.descriptor.groupId == before.descriptor.groupId);
    assert(output.descriptor.capture.attributes.size() == before.descriptor.capture.attributes.size());
    assert(output.descriptor.sampleAliases.empty() && output.descriptor.derivedFromSources.size() == 1U);
    assert(output.descriptor.derivedFromSources.front().sourceComponentId == before.descriptor.id);
    assert(!output.descriptor.derivedFromSources.front().partIndex);
    assert(projected.value().metadata().frameIndex == original.value().metadata().frameIndex);
    const auto& image = output.payload;
    assert(image.isValid() && image.pixelFormat == GraphicsImagePixelFormat::Mono32Signed);
    assert(image.width == width && image.height == height && image.stride == width * 4);
    assert(image.declaredMonoSourceBits == 8U);
    assert(image.pixels.allocation() != after.payload.partBytes[0].allocation());
    assert(image.pixels.size() == width * height * 4U);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            std::int32_t stored;
            std::memcpy(&stored, image.data() + y * image.stride + 4 * x, sizeof(stored));
            assert(stored == samples[y * width + x]);
            assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == stored);
        }
    const auto measured = GraphicsCpu::measureRectangle(image, {});
    assert(measured && measured.value().count == width * height);
    assert(measured.value().minimum == -128.0 && measured.value().maximum == 127.0);
    std::size_t spans = 0U, readable = 0U;
    auto count = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
    };
    graphics_frame_detail::forEachSpan(projected.value(), count);
    assert(spans == 2U && readable == bytes.size() + width * height * 4U);
}
