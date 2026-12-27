#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

// PFNC 2.5 §3.1.3 and §8.2.1: generic, full-scale YCbCr only.
// The two orders have the same original measured luma and shared chroma.
namespace GraphicsStandardYcbcr422SourceFixture
{
inline constexpr int width = 4, height = 2, stride = 11;
struct Case
{
    std::uint32_t code;
    GraphicsImagePixelFormat format;
    bool cbFirst;
};
inline constexpr Case cases[] = {
    {0x0210003BU, GraphicsImagePixelFormat::YCbCr422_8, false},
    {0x02100043U, GraphicsImagePixelFormat::YCbCr422_8_CbYCrY, true},
};
struct Codes { int y, cb, cr; };
inline constexpr Codes codes[] = {
    {16,128,128}, {235,128,128}, {100,74,174}, {135,74,174},
    {0,128,128}, {255,128,128}, {250,0,255}, {20,0,255},
};
// Existing full-scale fixed-point inverse (up to one code of the PFNC
// floating-point equations), not limited-range 601/709 conversion.
inline constexpr std::array<int, 3> rgb[] = {
    {16,16,16}, {235,235,235}, {165,86,4}, {200,121,39},
    {0,0,0}, {255,255,255}, {255,203,23}, {198,0,0},
};

inline GraphicsSampleComponentLayout layout(const std::uint32_t code)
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

inline std::vector<std::uint8_t> bytes(const Case& fixture)
{
    std::vector<std::uint8_t> raw{
        16,128,235,128,100,74,135,174,0xA1,0xA2,0xA3,
        0,128,255,128,250,0,20,255,0xB1,0xB2,0xB3,
    };
    if (fixture.cbFirst)
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width * 2; x += 2)
                std::swap(raw[y * stride + x], raw[y * stride + x + 1]);
    return raw;
}
}
