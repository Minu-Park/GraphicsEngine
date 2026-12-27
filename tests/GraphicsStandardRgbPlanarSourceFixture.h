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

inline std::vector<std::uint8_t> interleavedCodes(const PlaneBytes& original)
{
    std::vector<std::uint8_t> codes;
    codes.reserve(std::size_t(width * height * 3));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            for (std::size_t i = 0; i < original.size(); ++i)
                codes.push_back(original[i][std::size_t(y * strides[i] + x)]);
    return codes;
}

inline GraphicsResult<GraphicsFrame> sourceFrame(graphics_frame_detail::GraphicsFrameContext& context, const PlaneBytes& original, bool nextFrame = false, bool declaredPlaneIdentities = true)
{
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = nextFrame ? 12U : 11U;
    std::array<GraphicsSamplePartSource, 3> parts{};
    for (std::size_t i = 0; i < parts.size(); ++i)
        parts[i] = {original[i].data(), original[i].size()};
    auto declared = layout();
    if (!declaredPlaneIdentities)
        for (auto& part : declared.parts) part.format.reset();
    auto source = builder.addSourceComponent("rgb-source", declared, parts.data(), parts.size(), "RGB planes", "capture");
    source.capture().attributes.setReal("ExposureTime", 32.5, "us");
    return builder.publish();
}
}
