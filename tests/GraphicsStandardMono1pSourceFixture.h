#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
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

// The same independently specified 26 codes in the complete PFNC
// image-continuous sequence, rather than row-padded Binary storage.
inline constexpr std::array<std::uint8_t, 4> continuousBytes{0xA9, 0x4D, 0x4A, 0x02};
inline constexpr std::array<std::uint8_t, 4> binaryRows{0xA9, 0x0D, 0x52, 0x12};
inline constexpr const char* coverageCases[]{"absent", "whole-grid", "part-zero"};

inline GraphicsSampleComponentLayout continuousLayout()
{
    auto result = layout(2);
    result.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
    result.parts[0].source.partId = 3U;
    return result;
}

inline GraphicsResult<GraphicsFrame> continuousFrame(
    graphics_frame_detail::GraphicsFrameContext& context, const int reportMode)
{
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 92U;
    auto source = builder.addSourceComponent("binary-original", continuousLayout(),
        {{continuousBytes.data(), continuousBytes.size()}}, "Original Mono1p", "capture");
    source.capture().attributes.setReal("ExposureTime", 19.5, "us");
    if (reportMode != 0)
    {
        using State = GraphicsRasterSampleCoverage;
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            reportMode == 2 ? std::optional<std::uint32_t>{0U} : std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{
                {0, 0, 11, 2, State::Measured}, {11, 0, 2, 1, State::Unavailable},
                {11, 1, 2, 1, State::Unknown}}};
    }
    return builder.publish();
}
}
