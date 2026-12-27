#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstdint>
#include <vector>

// PFNC 2.5 §7.1
// describes RGB planar streams; here the source explicitly reports the
// R8/G8/B8 identity and physical geometry of each independent raster part.
namespace GraphicsStandardRgbPlanarSourceFixture
{
inline constexpr std::uint32_t rgbCode = 0x02180021U;
inline constexpr std::array<std::uint32_t, 3> planeCodes{
    0x010800C9U, 0x010800CDU, 0x010800D1U};
inline constexpr int width = 3, height = 2;
inline constexpr std::array<int, 3> strides{5, 4, 6};
inline constexpr std::uint8_t colors[height][width][3] = {
    {{19,71,203}, {0,255,17}, {234,43,99}},
    {{110,7,65}, {35,129,254}, {8,90,170}},
};
using PlaneBytes = std::array<std::vector<std::uint8_t>, 3>;

inline GraphicsSampleComponentLayout layout()
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, rgbCode, {}, {}};
    result.extent = GraphicsSampleExtent{width, height};
    result.parts.resize(3U);
    for (std::size_t i = 0; i < result.parts.size(); ++i)
    {
        auto& part = result.parts[i];
        part.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, planeCodes[i], {}, {}};
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = result.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,
            std::uint64_t(strides[i] * 8)};
        part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
        part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    }
    return result;
}

inline PlaneBytes bytes(bool nextFrame = false)
{
    // Ordinary row-padding bytes are different in each plane and row.
    // A displayed sample cannot be a padding byte or another channel.
    PlaneBytes result;
    for (std::size_t i = 0; i < result.size(); ++i)
    {
        result[i].resize(std::size_t(strides[i] * height));
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < strides[i]; ++x)
                result[i][std::size_t(y * strides[i] + x)] =
                    x < width ? colors[y][x][i] : std::uint8_t(180 + i * 20 + y * 6 + x);
        }
    }
    if (nextFrame)
    {
        // A and B differ at the same bottom-right source pixel only.
        result[0][std::size_t(strides[0] + 2)] = 230;
        result[1][std::size_t(strides[1] + 2)] = 11;
        result[2][std::size_t(strides[2] + 2)] = 14;
    }
    return result;
}

inline std::vector<std::uint8_t> interleavedCodes(const PlaneBytes& original,
    const std::array<int, 3>& rowStrides = strides, int componentBytes = 1)
{
    std::vector<std::uint8_t> codes;
    codes.reserve(std::size_t(width * height * 3 * componentBytes));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            for (std::size_t i = 0; i < original.size(); ++i)
                for (int byte = 0; byte < componentBytes; ++byte)
                    codes.push_back(original[i][std::size_t(y * rowStrides[i] + x * componentBytes + byte)]);
    return codes;
}

inline GraphicsResult<GraphicsFrame> sourceFrame(
    graphics_frame_detail::GraphicsFrameContext& context, const PlaneBytes& original,
    const GraphicsSampleComponentLayout& declared, bool nextFrame = false)
{
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = nextFrame ? 12U : 11U;
    std::array<GraphicsSamplePartSource, 3> parts{};
    for (std::size_t i = 0; i < parts.size(); ++i)
        parts[i] = {original[i].data(), original[i].size()};
    auto source = builder.addSourceComponent("rgb-source", declared, parts.data(), parts.size(), "RGB planes", "capture");
    source.capture().attributes.setReal("ExposureTime", 32.5, "us");
    return builder.publish();
}
inline GraphicsResult<GraphicsFrame> sourceFrame(
    graphics_frame_detail::GraphicsFrameContext& context, const PlaneBytes& original,
    bool nextFrame = false, bool declaredPlaneIdentities = true)
{
    auto declared = layout();
    if (!declaredPlaneIdentities)
        for (auto& part : declared.parts) part.format.reset();
    return sourceFrame(context, original, declared, nextFrame);
}

// Independent official PFNC value-list fixture for unpacked word planes.
struct WordCase
{
    std::uint32_t code;
    std::array<std::uint32_t, 3> roles;
    int bits;
    GraphicsImagePixelFormat output;
    GraphicsImagePacking packing;
};
inline constexpr WordCase wordCases[]{
    {0x02300022U, {0x01100120U, 0x01100122U, 0x01100124U}, 10,
        GraphicsImagePixelFormat::RGB10, GraphicsImagePacking::LowBits},
    {0x02300023U, {0x01100121U, 0x01100123U, 0x01100125U}, 12,
        GraphicsImagePixelFormat::RGB12, GraphicsImagePacking::LowBits},
    {0x02300024U, {0x011000CCU, 0x011000D0U, 0x011000D4U}, 16,
        GraphicsImagePixelFormat::RGB48, GraphicsImagePacking::Packed},
};
inline constexpr std::array<int, 3> wordStrides{7, 8, 10};
inline GraphicsSampleComponentLayout wordLayout(const WordCase& spec,
    GraphicsSampleByteOrder order = GraphicsSampleByteOrder::LittleEndian)
{
    auto result = layout();
    result.format->code = spec.code;
    for (std::size_t i = 0; i < result.parts.size(); ++i)
    {
        auto& part = result.parts[i];
        part.format->code = spec.roles[i];
        part.raster->rowStrideBits = std::uint64_t(wordStrides[i] * 8);
        part.byteOrder = order;
    }
    return result;
}
inline std::uint16_t wordCode(const WordCase& spec, int x, int y, std::size_t channel,
    bool nextFrame = false)
{
    // Same displayed code at the last pixel, but distinct original word values.
    const unsigned upper = unsigned(colors[y][x][channel]) << (spec.bits - 8);
    const unsigned low = nextFrame && x == 2 && y == 1 ? 1U : 0U;
    return std::uint16_t(upper + low);
}
inline PlaneBytes wordBytes(const WordCase& spec, bool nextFrame = false,
    GraphicsSampleByteOrder order = GraphicsSampleByteOrder::LittleEndian)
{
    PlaneBytes result;
    for (std::size_t p = 0; p < result.size(); ++p)
    {
        result[p].resize(std::size_t(wordStrides[p] * height));
        for (int y = 0; y < height; ++y)
        {
            auto* row = result[p].data() + y * wordStrides[p];
            for (int x = 0; x < width; ++x)
            {
                const auto code = wordCode(spec, x, y, p, nextFrame);
                const bool big = order == GraphicsSampleByteOrder::BigEndian;
                row[x * 2 + big] = std::uint8_t(code);
                row[x * 2 + !big] = std::uint8_t(code >> 8);
            }
            for (int i = width * 2; i < wordStrides[p]; ++i)
                row[i] = std::uint8_t(170 + p * 20 + i + y);
        }
    }
    return result;
}
}
