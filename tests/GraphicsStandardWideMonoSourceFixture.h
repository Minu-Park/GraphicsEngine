#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

// Independent PFNC identifier, IEEE binary32 bits and expected numerical
// values. A word's byte order is a reported fact, not inferred from the code.
namespace GraphicsStandardWideMonoSourceFixture
{
inline constexpr int width = 3, height = 2, stride = width * 4 + 3;
struct Case
{
    std::uint32_t code;
    GraphicsImagePixelFormat format;
    bool floating;
    std::array<std::uint32_t, width * height> words;
    std::array<double, width * height> values;
};
inline constexpr Case cases[] = {
    {0x01200111U, GraphicsImagePixelFormat::Mono32, false,
        {16777216U, 16777217U, 4294967295U, 4294967294U, 7U, 0U},
        {16777216.0, 16777217.0, 4294967295.0, 4294967294.0, 7.0, 0.0}},
    {0x0120012FU, GraphicsImagePixelFormat::Mono32Float, true,
        {0x3F800000U, 0x3F800001U, 0xC0200000U, 0x40500000U, 0x3F800002U, 0x00000000U},
        {1.0, 1.0 + 1.0 / 8388608.0, -2.5, 3.25, 1.0 + 2.0 / 8388608.0, 0.0}},
};

inline GraphicsSampleByteOrder nativeOrder() noexcept
{
    const std::uint16_t one = 1U;
    return *reinterpret_cast<const std::uint8_t*>(&one) == 1U
        ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
}

inline GraphicsSampleComponentLayout layout(
    const std::uint32_t code, int columns = width, int rows = height, int rowBytes = stride)
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, std::nullopt, {}};
    result.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(columns), static_cast<std::uint64_t>(rows)};
    result.parts.resize(1U);
    auto& part = result.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = result.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, static_cast<std::uint64_t>(rowBytes) * 8U};
    part.byteOrder = nativeOrder();
    return result;
}

inline std::vector<std::uint8_t> bytes(const Case& fixture)
{
    std::vector<std::uint8_t> result(stride * height, 0xA5U);
    for (int row = 0; row < height; ++row)
        for (int column = 0; column < width; ++column)
            std::memcpy(result.data() + row * stride + column * 4,
                        &fixture.words[row * width + column], 4U);
    return result;
}
}
