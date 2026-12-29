#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsImageFixture.h"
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
using Format = GraphicsPixelFormat;
using Role = GraphicsChannelRole;

enum class Packing { Packed, LowBits, HighBits, PackedPairs };

struct Layout
{
    int bits;
    int components = 1;
    bool bgr = false;
    bool alpha = false;
    /** The standard names of the packed samples, the samples in the low bits of words, and the pairs. */
    Format packed = Format::Unknown;
    Format lowBits = Format::Unknown;
    Format pairs = Format::Unknown;
};

// Do not use production pixel format layout or reader code to encode fixtures.
constexpr Layout layouts[]{
    {1, 1, false, false, Format::Mono1p}, {8, 1, false, false, Format::Mono8},
    {10, 1, false, false, Format::Mono10p, Format::Mono10, Format::Mono10Packed},
    {12, 1, false, false, Format::Mono12p, Format::Mono12, Format::Mono12Packed},
    {14, 1, false, false, Format::Mono14p, Format::Mono14}, {16, 1, false, false, Format::Mono16},
    {8, 3, false, false, Format::RGB8}, {8, 3, true, false, Format::BGR8},
    {8, 4, false, true, Format::RGBa8}, {8, 4, true, true, Format::BGRa8},
    {8, 4},
    {16, 3, false, false, Format::RGB16}, {16, 3, true, false, Format::BGR16},
    {16, 4, false, true, Format::RGBa16}, {16, 4, true, true, Format::BGRa16},
    {16, 4},
    {10, 3, false, false, Format::RGB10p, Format::RGB10}, {12, 3, false, false, Format::RGB12p, Format::RGB12},
    {14, 3, false, false, Format::Unknown, Format::RGB14},
    {10, 3, true, false, Format::BGR10p, Format::BGR10}, {12, 3, true, false, Format::BGR12p, Format::BGR12},
    {14, 3, true, false, Format::Unknown, Format::BGR14},
    {10, 4, false, true, Format::RGBa10p, Format::RGBa10}, {12, 4, false, true, Format::RGBa12p, Format::RGBa12},
    {14, 4, false, true, Format::Unknown, Format::RGBa14},
    {10, 4, true, true, Format::BGRa10p, Format::BGRa10}, {12, 4, true, true, Format::BGRa12p, Format::BGRa12},
    {14, 4, true, true, Format::Unknown, Format::BGRa14},
    {10, 4}, {12, 4}, {14, 4},
};

/** Bytes of a row of five pixels, or 0 if samples of this size have no such packing. */
int rowBytes(const Layout& layout, Packing packing)
{
    const bool deep = layout.bits == 10 || layout.bits == 12 || layout.bits == 14;
    const int samples = 5 * layout.components;
    if (packing == Packing::Packed) return (samples * layout.bits + 7) / 8;
    if (packing == Packing::PackedPairs) return layout.pairs != Format::Unknown ? 8 : 0;
    return deep ? samples * 2 : 0;
}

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

/** Under its standard name, or as declared channels if it has none. */
ImageSamples sourceImage(const Layout& format, Packing packing, int stride)
{
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(3 * stride));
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
    ImageSamples image{5, 3};
    image.bytes = std::move(bytes);
    image.stride = stride;
    image.significantBits = format.packed == Format::Mono16 ? 12 : 0;
    image.format = packing == Packing::Packed ? format.packed : packing == Packing::LowBits ? format.lowBits
        : packing == Packing::PackedPairs ? format.pairs : Format::Unknown;
    if (image.format == Format::Unknown)
    {
        auto& rows = image.arrangement.emplace();
        rows.bits = static_cast<unsigned>(format.bits);
        rows.slotBits = words ? 16U : 0U;
        rows.highBits = packing == Packing::HighBits;
        if (format.components == 1) rows.slotRoles = {Role::Luma};
        else rows.slotRoles = {format.bgr ? Role::Blue : Role::Red, Role::Green, format.bgr ? Role::Red : Role::Blue};
        if (format.components == 4) rows.slotRoles.push_back(format.alpha ? Role::Alpha : Role::Unknown);
    }
    return image;
}

void expectImage(const GraphicsImageHandle& handle, const Layout& layout,
                 int width, int height, int ox, int oy, int iw, int ih)
{
    const int components = layout.components == 1 ? 1 : (layout.alpha ? 4 : 3);
    const GraphicsImageReader image(handle);
    assert(image.isValid() && image.width == width && image.height == height);
    assert(image.stride == width * components * 2 && image.storedBits == components * 16);
    assert(imageFormat(handle) == (components == 1 ? Format::Mono16 : (layout.alpha ? Format::RGBa16 : Format::RGB16)));
    const int significant = layout.packed == Format::Mono16 ? 12 : (components == 1 ? layout.bits : 0);
    assert(handle->significantBits == significant);
    assert(imageBytes(handle).allocation()->state() == GraphicsAllocationState::Published);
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
                const int minimum = rowBytes(format, packing);
                if (minimum == 0) continue;
                const auto input = publishedImage(sourceImage(format, packing, minimum + padding));
                const auto complete = GraphicsCpu::unpackImageCodes(context, input);
                assert(complete && imageBytes(complete.value()).data() != imageBytes(input).data());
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
    auto input = publishedImage(sourceImage(layouts[3], Packing::Packed, 8));
    assert(GraphicsCpu::unpackImageCodes(context, input, {{}, 2, 0}).error() == GraphicsFrameError::InvalidInput);
    assert(GraphicsCpu::unpackImageCodes(context, input, {GraphicsCpu::ImageRect{-1, 0, 4, 1}})
           .error() == GraphicsFrameError::InvalidInput);
    assert(GraphicsCpu::unpackImageCodes(context, input, {GraphicsCpu::ImageRect{4, 2, 2, 1}})
           .error() == GraphicsFrameError::InvalidInput);
    assert(GraphicsCpu::unpackImageCodes(context, input, {{}, (std::numeric_limits<int>::max)(), 2})
           .error() == GraphicsFrameError::Capacity);
    assert(GraphicsCpu::unpackImageCodes(context, input, {{}, 1024, 1024}).error() == GraphicsFrameError::Capacity);
    for (const auto unsupported : {Format::Mono32, Format::BayerRG8, Format::YCbCr422_8, Format::BiColorRGBG8})
    {
        const auto image = publishedImage({4, 1, unsupported, std::vector<std::uint8_t>(16U)});
        assert(image && GraphicsCpu::unpackImageCodes(context, image).error() == GraphicsFrameError::InvalidInput);
    }
    assert(GraphicsCpu::unpackImageCodes(context, GraphicsImageHandle()).error() == GraphicsFrameError::InvalidInput);
    // Rows without all of their samples have no codes to unpack.
    auto shortened = sourceImage(layouts[3], Packing::Packed, 8);
    shortened.bytes.pop_back();
    assert(publishedImage(shortened));
    assert(GraphicsCpu::unpackImageCodes(context, publishedImage(shortened)).error() == GraphicsFrameError::InvalidInput);
    // Rows that are too short for their packing are refused, not read as another one.
    auto narrow = sourceImage(layouts[3], Packing::Packed, 8);
    narrow.format = Format::Mono12;
    assert(!publishedImage(narrow));
    narrow = sourceImage(layouts[3], Packing::Packed, 8);
    narrow.stride = 7;
    assert(!publishedImage(narrow));
    assert(engine.stats().publishedBytes == 0 && engine.stats().writableBytes == 0);

    auto retained = GraphicsCpu::unpackImageCodes(context, input);
    assert(retained && engine.stats().managedBytes > 0);
    input = {};
    author = GraphicsProducer{};
    expectImage(retained.value(), layouts[3], 5, 3, 0, 0, 5, 3);
    retained = GraphicsFrameError::InvalidInput;
    assert(engine.stats().managedBytes == 0);
}

/** An image of an original refers to its samples: nothing is copied, and every number is the stored one. */
template <typename Expected>
void expectReference(const GraphicsFrame& frame, const std::vector<std::uint8_t>& raw, const std::vector<Expected>& expected)
{
    assert(frame.sourceComponents().size() == 1U && frame.images().size() == 1U);
    const auto& original = *frame.firstSourceComponent();
    const auto image = imageHandle(frame);
    assert(image->channels[0].componentId == original.descriptor.id && image->channels[0].channel == 0U && !image->channels[1]);
    assert(imageBytes(image).data() == original.payload.partBytes[0].data());
    assert(std::equal(raw.begin(), raw.end(), imageBytes(image).begin(), imageBytes(image).end()));
    const auto codes = imageCodes(image);
    assert(codes.size() == expected.size());
    for (int y = 0; y < image->height; ++y)
        for (int x = 0; x < image->width; ++x)
        {
            const auto i = static_cast<std::size_t>(y * image->width + x);
            assert(codes[i] == static_cast<double>(expected[i]));
            assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == codes[i]);
        }
    std::size_t spans = 0U, bytes = 0U;
    auto count = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) { ++spans; bytes += span.sizeBytes(); }
    };
    graphics_frame_detail::forEachSpan(frame, count);
    assert(spans == 1U && bytes == raw.size());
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
        GraphicsFrameBuilder builder(context);
        builder.addImage("mono", builder.addSourceComponent("mono-source",
            sourceFrame(context, spec, continuous).value().firstSourceComponent()->payload.layout, {{raw.data(), raw.size()}}));
        const auto frame = builder.publish();
        assert(frame);
        expectReference(frame.value(), raw, std::vector<unsigned>(std::begin(spec.samples), std::end(spec.samples)));
    }
}

void testSignedMonoSource()
{
    using namespace GraphicsStandardSignedMonoSourceFixture;
    GraphicsEngine engine({4096});
    auto producer = engine.registerProducer({"signed mono fixture"}).value();
    auto& context = producer.context();
    const std::vector<std::uint8_t> raw(bytes.begin(), bytes.end());
    GraphicsFrameBuilder builder(context);
    builder.addImage("mono", builder.addSourceComponent("signed-source",
        sourceFrame(context).value().firstSourceComponent()->payload.layout, {{raw.data(), raw.size()}}));
    const auto frame = builder.publish();
    assert(frame);
    expectReference(frame.value(), raw, std::vector<int>(std::begin(samples), std::end(samples)));
    const auto measured = GraphicsCpu::measureRectangle(imageHandle(frame.value()), {});
    assert(measured && measured.value().count == width * height);
    assert(measured.value().minimum == -128.0 && measured.value().maximum == 127.0);
}
