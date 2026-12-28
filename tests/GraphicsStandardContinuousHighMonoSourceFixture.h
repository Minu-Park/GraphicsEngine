#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstdint>
#include <vector>

// PFNC 2.5 §§6.3.1, 6.7: explicit LSB-first image-continuous samples.
// For these complete 3x2 originals the next row starts inside a byte. The
// literal independent original codes and byte sequences are not generated
// by a production decoder or a row-padding conversion.
namespace GraphicsStandardContinuousHighMonoSourceFixture
{
inline constexpr int width = 3, height = 2;
struct Case
{
    std::uint32_t code;
    int bits;
    GraphicsImagePixelFormat wordView;
    std::array<std::uint16_t, width * height> samples;
    std::vector<std::uint8_t> bytes;
};
inline const Case cases[]{
    {0x010A0046U, 10, GraphicsImagePixelFormat::Mono10,
        {0, 1, 1023, 512, 341, 700},
        {0x00, 0x04, 0xF0, 0x3F, 0x80, 0x55, 0xF1, 0x0A}},
    {0x010C0047U, 12, GraphicsImagePixelFormat::Mono12,
        {0, 257, 4095, 2048, 1365, 2748},
        {0x00, 0x10, 0x10, 0xFF, 0x0F, 0x80, 0x55, 0xC5, 0xAB}},
    {0x010E0104U, 14, GraphicsImagePixelFormat::Mono14,
        {0, 291, 16383, 8192, 5461, 10940},
        {0x00, 0xC0, 0x48, 0xF0, 0xFF, 0x03, 0x80, 0x55, 0x15, 0xAF, 0x0A}},
};

// Independent line-padded representation of the same codes, for native
// alias controls. Each three-sample row starts at a fresh byte.
inline const std::vector<std::uint8_t> lineBytes[]{
    {0x00, 0x04, 0xF0, 0x3F, 0x00, 0x56, 0xC5, 0x2B},
    {0x00, 0x10, 0x10, 0xFF, 0x0F, 0x00, 0x58, 0x55, 0xBC, 0x0A},
    {0x00, 0xC0, 0x48, 0xF0, 0xFF, 0x03, 0x00, 0x60, 0x55, 0xC5, 0xAB, 0x02},
};

inline GraphicsSampleComponentLayout layout(const Case& spec)
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, spec.code, std::nullopt, {}};
    result.extent = GraphicsSampleExtent{width, height};
    result.parts.resize(1U);
    auto& part = result.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = result.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    part.source.partId = 3U;
    return result;
}

// Report mode: 0 absent, 1 exact ordered part, 2 complete component grid.
inline GraphicsResult<GraphicsFrame> sourceFrame(graphics_frame_detail::GraphicsFrameContext& context,
    const Case& spec, int reportMode = 0)
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 81U;
    auto source = builder.addSourceComponent("continuous-high-mono", layout(spec),
        {{spec.bytes.data(), spec.bytes.size()}}, "Original continuous high-bit Mono", "capture");
    source.capture().attributes.setReal("ExposureTime", 14.5, "us");
    if (reportMode != 0)
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            reportMode == 1 ? std::optional<std::uint32_t>(0U) : std::nullopt,
            Regions{{0, 0, 2, 2, State::Measured}, {2, 0, 1, 1, State::Unavailable}, {2, 1, 1, 1, State::Unknown}}};
    return builder.publish();
}
}
