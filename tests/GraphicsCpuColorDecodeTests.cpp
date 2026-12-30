#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsImageFixture.h"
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
using Format = GraphicsPixelFormat;
using Role = GraphicsChannelRole;
enum class Alignment { Packed, LowBits, HighBits };

void bicolorCases()
{
    // Four pixels of two samples in each row.
    constexpr std::array<std::array<unsigned, 8>, 3> sample{{
        {10, 21, 52, 83, 31, 42, 63, 74},
        {91, 103, 112, 125, 130, 141, 152, 163},
        {170, 181, 192, 203, 214, 225, 236, 247}}};
    // The samples of two pixels. Only the orders that begin with red or blue have standard names.
    const std::vector<Role> orders[]{
        {Role::Red, Role::Green, Role::Blue, Role::Green}, {Role::Green, Role::Red, Role::Green, Role::Blue},
        {Role::Blue, Role::Green, Role::Red, Role::Green}, {Role::Green, Role::Blue, Role::Green, Role::Red},
    };
    constexpr Format packed[][3]{
        {Format::BiColorRGBG8, Format::BiColorRGBG10p, Format::BiColorRGBG12p}, {},
        {Format::BiColorBGRG8, Format::BiColorBGRG10p, Format::BiColorBGRG12p}, {},
    };
    constexpr Format words[][3]{
        {Format::Unknown, Format::BiColorRGBG10, Format::BiColorRGBG12}, {},
        {Format::Unknown, Format::BiColorBGRG10, Format::BiColorBGRG12}, {},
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
                    ImageSamples samples{4, 3, alignment == Alignment::Packed ? packed[phase][depth]
                        : alignment == Alignment::LowBits ? words[phase][depth] : Format::Unknown, bytes, stride};
                    if (samples.format == Format::Unknown)
                    {
                        auto& rows = samples.arrangement.emplace();
                        rows.slotRoles = orders[phase];
                        rows.bits = static_cast<unsigned>(bits);
                        rows.slotBits = useWords ? 16U : 0U;
                        rows.highBits = alignment == Alignment::HighBits;
                        rows.columns = 2U;
                    }
                    const auto source = publishedImage(samples);
                    ColorDecodeOptions options;
                    options.region = GraphicsCpu::ImageRect{1, 0, 3, 2};
                    options.outputWidth = 2;
                    options.outputHeight = 3;
                    for (std::uint8_t mask : {std::uint8_t{7}, std::uint8_t{5}, std::uint8_t{0}})
                    {
                        options.rgbMask = mask;
                        const auto decoded = GraphicsCpu::decodeBiColor(context, source, options);
                        assert(decoded);
                        const GraphicsImageReader image(decoded.value());
                        assert(image.isValid() && image.width == 2 && image.height == 3 && image.stride == 6);
                        assert(imageFormat(decoded.value()) == Format::RGB8);
                        assert(imageBytes(decoded.value()).allocation() != imageBytes(source).allocation());
                        for (unsigned i = 0; i < 18; ++i)
                            assert(image.data()[i] == ((mask & (1U << (i % 3))) ? expected[phase][i] : 0));
                    }
                    assert(std::equal(bytes.begin(), bytes.end(), imageBytes(source).data()));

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

    ImageSamples tiny{1, 1, Format::Unknown, {197, 90}};
    tiny.arrangement = SampleArrangement{orders[0]};
    tiny.arrangement->columns = 2U;
    const auto decoded = GraphicsCpu::decodeBiColor(context, publishedImage(tiny));
    assert(decoded && imageCodes(decoded.value()) == (std::vector<double>{197, 90, 90}));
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
        const ImageSamples samples{4, 2, cbFirst ? Format::YCbCr422_8_CbYCrY : Format::YCbCr422_8, bytes, 11};
        const auto source = publishedImage(samples);
        ColorDecodeOptions options;
        options.region = GraphicsCpu::ImageRect{1, 0, 3, 2};
        options.outputWidth = 5;
        options.outputHeight = 3;
        for (std::uint8_t mask : {std::uint8_t{7}, std::uint8_t{2}, std::uint8_t{0}})
        {
            options.rgbMask = mask;
            const auto decoded = GraphicsCpu::decodeYcbcr422(context, source, options);
            assert(decoded);
            const GraphicsImageReader image(decoded.value());
            assert(image.isValid() && image.width == 5 && image.height == 3 && image.stride == 20);
            assert(imageFormat(decoded.value()) == Format::RGBa8);
            assert(imageBytes(decoded.value()).allocation() != imageBytes(source).allocation());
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
        assert(std::equal(bytes.begin(), bytes.end(), imageBytes(source).data()));
        auto odd = samples;
        odd.width = 3;
        assert(!publishedImage(odd));
        auto shortStride = samples;
        shortStride.stride = 7;
        assert(!publishedImage(shortStride));
        assert(GraphicsCpu::decodeYcbcr422(context, GraphicsImageHandle()).error() == GraphicsFrameError::InvalidInput);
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

/** Adds an image of all channels of a source component, and checks that it refers to the original samples. */
template <std::size_t Parts>
GraphicsFrame imageOfOriginal(GraphicsFrameContext& context, const GraphicsSampleComponentLayout& layout,
                              const std::array<std::vector<std::uint8_t>, Parts>& raw)
{
    std::array<GraphicsSamplePartSource, Parts> parts{};
    std::size_t rawBytes = 0U;
    for (std::size_t i = 0U; i < Parts; ++i)
    {
        parts[i] = {raw[i].data(), raw[i].size()};
        rawBytes += raw[i].size();
    }
    GraphicsFrameBuilder builder(context);
    builder.addImage("view", builder.addSourceComponent("original", layout, parts.data(), parts.size()));
    auto published = builder.publish();
    assert(published);
    GraphicsFrame frame = std::move(published).value();
    assert(frame.sourceComponents().size() == 1U && frame.images().size() == 1U);
    const auto& original = frame.firstSourceComponent()->payload;
    assert(original.layout.format == layout.format && original.partBytes.size() == Parts);
    for (std::size_t i = 0U; i < Parts; ++i)
        assert(std::equal(raw[i].begin(), raw[i].end(), original.partBytes[i].begin(), original.partBytes[i].end()));
    const auto& image = frame.images().front().payload;
    for (std::uint32_t i = 0U; i < 3U; ++i)
        assert(image.channels[i].componentId == "original" && image.channels[i].channel == i);
    assert(!image.channels[3]);
    // Nothing exists besides the original samples.
    std::size_t spans = 0U, readable = 0U;
    auto count = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
    };
    graphics_frame_detail::forEachSpan(frame, count);
    assert(spans == Parts && readable == rawBytes);
    return frame;
}

constexpr GraphicsCpu::AnalysisPixelChannel rgbChannels[]{GraphicsCpu::AnalysisPixelChannel::Red,
    GraphicsCpu::AnalysisPixelChannel::Green, GraphicsCpu::AnalysisPixelChannel::Blue};
} // namespace

void testCpuRgbPlanarSource()
{
    using namespace GraphicsStandardRgbPlanarSourceFixture;
    auto context = GraphicsFrameContext::local();
    // Full original planes with distinct row padding. The plane identities are optional: the format names the planes.
    for (const bool next : {false, true})
        for (const bool planeIdentities : {true, false})
        {
            const auto raw = bytes(next);
            auto declared = layout();
            if (!planeIdentities)
                for (auto& part : declared.parts) part.format.reset();
            const auto frame = imageOfOriginal(context, declared, raw);
            const auto image = imageHandle(frame);
            const auto codes = interleavedCodes(raw);
            assert(imageCodes(image) == std::vector<double>(codes.begin(), codes.end()));
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    for (std::size_t p = 0U; p < 3U; ++p)
                        assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, rgbChannels[p])
                               == raw[p][std::size_t(y * strides[p] + x)]);
                    assert(!GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Alpha));
                }
        }
}

void testCpuRgbWordPlanarSource()
{
    using namespace GraphicsStandardRgbPlanarSourceFixture;
    auto context = GraphicsFrameContext::local();
    for (const auto& spec : wordCases)
    {
        for (const auto order : {GraphicsSampleByteOrder::LittleEndian, GraphicsSampleByteOrder::BigEndian})
            for (const bool next : {false, true})
            {
                const auto frame = imageOfOriginal(context, wordLayout(spec, order), wordBytes(spec, next, order));
                const auto image = imageHandle(frame);
                assert(frame.firstSourceComponent()->payload.layout.parts[0].byteOrder == order);
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                    {
                        for (std::size_t p = 0U; p < 3U; ++p)
                            assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, rgbChannels[p]) == wordCode(spec, x, y, p, next));
                        assert(!GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Alpha));
                    }
            }
        // The standard ID alone does not tell the byte order of a word. The samples stay, but nothing can read them.
        const auto raw = wordBytes(spec);
        const auto unknown = sourceFrame(context, raw, wordLayout(spec, GraphicsSampleByteOrder::Unspecified));
        assert(unknown && !unknown.value().hasImage());
        assert(!unknown.value().read(GraphicsChannelRef{"rgb-source", 0U}));
        for (std::size_t p = 0U; p < raw.size(); ++p)
            assert(std::equal(raw[p].begin(), raw[p].end(),
                unknown.value().firstSourceComponent()->payload.partBytes[p].begin()));
    }
}

void testCpuBgrAlignedSource()
{
    using namespace GraphicsStandardRgbAlignedSourceFixture;
    auto context = GraphicsFrameContext::local();
    const auto raw = bytes(true);
    const auto frame = imageOfOriginal(context, layout(bgrCode), std::array{raw});
    const auto image = imageHandle(frame);
    // The display reads these rows directly.
    const GraphicsImageReader reader(image);
    assert(reader.data() == frame.firstSourceComponent()->payload.partBytes[0].data());
    assert(reader.stride == stride && reader.storedBits == 32 && reader.info.bgr && !reader.info.alpha);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            for (std::size_t c = 0U; c < 3U; ++c)
                assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, rgbChannels[c]) == colors[y][x][c]);
            assert(!GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Alpha));
        }
}

void testCpuYcbcr420Source()
{
    using namespace GraphicsStandardYcbcr420SourceFixture;
    using Channel = GraphicsCpu::AnalysisPixelChannel;
    auto context = GraphicsFrameContext::local();
    for (const auto& strides : {std::array<int,2>{4,4}, std::array<int,2>{6,8}})
    {
        const auto frame = imageOfOriginal(context, layout(strides), bytes(strides));
        const auto image = imageHandle(frame);
        // Every pixel has its own luma and the chroma that it shares.
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, Channel::Luma) == luma[y][x]);
                assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, Channel::ChromaBlue) == chroma[y / 2][x / 2 * 2]);
                assert(GraphicsCpu::sampleAnalysisPixel(image, x, y, Channel::ChromaRed) == chroma[y / 2][x / 2 * 2 + 1]);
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
