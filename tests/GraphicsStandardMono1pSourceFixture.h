#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <cstdint>
#include <vector>

// Official PFNC 2.5 §§6.3.1, 6.7. These are deliberately awkward
// bit positions and a real non-byte-aligned width, with separate rows.
namespace GraphicsStandardMono1pSourceFixture
{
inline constexpr std::uint32_t code = 0x01010037U;
inline constexpr int width = 13, height = 2;
inline constexpr int strides[] = {2, 3};
inline constexpr int codes[height][width] = {
    {1,0,0,1,0,1,0,1,1,0,1,1,0},
    {0,1,0,0,1,0,1,0,0,1,0,0,1},
};
inline constexpr std::uint8_t rows[height][2] = {{0xA9, 0x0D}, {0x52, 0x12}};

inline GraphicsSampleComponentLayout layout(const int stride)
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, std::nullopt, {}};
    result.extent = GraphicsSampleExtent{width, height};
    result.parts.resize(1U);
    auto& part = result.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = result.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, static_cast<std::uint64_t>(stride) * 8U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    return result;
}

inline std::vector<std::uint8_t> bytes(const int stride)
{
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(stride) * height, 0xCCU);
    for (int y = 0; y < height; ++y)
        std::copy_n(rows[y], 2, raw.data() + y * stride);
    return raw;
}
}
