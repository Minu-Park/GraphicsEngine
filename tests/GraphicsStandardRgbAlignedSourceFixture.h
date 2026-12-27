#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <cstdint>
#include <vector>

// PFNC 2.5 §6.5: RGB8a32 has three original channels and a zero
// alignment byte. The trailing byte is not an alpha measurement.
namespace GraphicsStandardRgbAlignedSourceFixture
{
inline constexpr std::uint32_t rgbCode = 0x0220012DU, bgrCode = 0x0220012EU;
inline constexpr int width = 3, height = 2, stride = 15;
inline constexpr int colors[height][width][3] = {
    {{19,71,203}, {0,255,17}, {234,43,99}},
    {{110,7,65}, {35,129,254}, {8,90,170}},
};
inline GraphicsSampleComponentLayout layout(const std::uint32_t code = rgbCode)
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, std::nullopt, {}};
    result.extent = GraphicsSampleExtent{width, height};
    result.parts.resize(1U);
    auto& part = result.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = result.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, stride * 8U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    return result;
}
inline std::vector<std::uint8_t> bytes(const bool bgr = false)
{
    std::vector<std::uint8_t> raw{
        19,71,203,0, 0,255,17,0, 234,43,99,0, 0xA1,0xA2,0xA3,
        110,7,65,0, 35,129,254,0, 8,90,170,0, 0xB1,0xB2,0xB3,
    };
    if (bgr)
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                std::swap(raw[y * stride + x * 4], raw[y * stride + x * 4 + 2]);
    return raw;
}
}
