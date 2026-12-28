#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstdint>
#include <vector>

// PFNC 2.5 §3.2 and official pixel format values, plus Basler stereo
// (Confidence8) and blaze (Confidence16 little-endian) product documentation.
// Independent complete, byte-strided normal samples; zero is a measured
// confidence code, not an indication that the confidence sample is missing.
namespace GraphicsStandardConfidenceSourceFixture
{
inline constexpr int width = 3, height = 2;
using State = GraphicsRasterSampleCoverage;
using Regions = std::vector<GraphicsRasterCoverageRegion>;
struct Case
{
    const char* name;
    std::uint32_t code;
    int bits, stride, reportMode;
    std::array<std::uint16_t, width * height> samples;
    std::vector<std::uint8_t> bytes;
};
inline const Case cases[]{
    {"confidence8", 0x010800C6U, 8, 5, 0, {0, 17, 255, 90, 128, 240},
        {0,17,255,0xAA,0xBB,90,128,240,0xCC,0xDD}},
    {"confidence16", 0x011000C7U, 16, 8, 0, {0, 257, 65535, 16384, 32769, 61440},
        {0,0,1,1,255,255,0xAA,0xBB,0,64,1,128,0,240,0xCC,0xDD}},
    {"confidence8-part", 0x010800C6U, 8, 5, 1, {0, 17, 255, 90, 128, 240},
        {0,17,255,0xAA,0xBB,90,128,240,0xCC,0xDD}},
    {"confidence16-whole", 0x011000C7U, 16, 8, 2, {0, 257, 65535, 16384, 32769, 61440},
        {0,0,1,1,255,255,0xAA,0xBB,0,64,1,128,0,240,0xCC,0xDD}},
};
inline GraphicsSampleComponentLayout layout(const Case& spec)
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, spec.code, std::nullopt, {}};
    result.extent = GraphicsSampleExtent{width, height};
    result.parts.resize(1U);
    auto& part = result.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = result.extent;
    part.byteOrder = spec.bits == 16 ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, std::uint64_t(spec.stride * 8)};
    part.source.partId = 2U;
    return result;
}
inline GraphicsResult<GraphicsFrame> sourceFrame(graphics_frame_detail::GraphicsFrameContext& context, const Case& spec)
{
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 84U;
    auto source = builder.addSourceComponent("confidence-original", layout(spec),
        {{spec.bytes.data(),spec.bytes.size()}}, "Original confidence", "capture");
    source.capture().attributes.setReal("ExposureTime", 16.5, "us");
    if (spec.reportMode != 0)
    {
        source.capture().content = GraphicsContentKind::Confidence;
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            spec.reportMode == 1 ? std::optional<std::uint32_t>(0U) : std::nullopt,
            Regions{{0,0,2,2,State::Measured}, {2,0,1,1,State::Unavailable}, {2,1,1,1,State::Unknown}}};
    }
    return builder.publish();
}
inline std::vector<std::uint8_t> words(const Case& spec)
{
    std::vector<std::uint8_t> result;
    for (auto sample : spec.samples)
    {
        result.push_back(static_cast<std::uint8_t>(sample));
        result.push_back(static_cast<std::uint8_t>(sample >> 8U));
    }
    return result;
}
inline State expectedCoverage(const Case& spec, int x, int y)
{
    if (!spec.reportMode || x < 2) return State::Measured;
    return y == 0 ? State::Unavailable : State::Unknown;
}
}
