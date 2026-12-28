#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstdint>
#include <vector>

// PFNC Coord3D_C16 carries an unsigned code, not a full calibrated geometry.
// Basler stereo ace uses the format for Disparity; blaze uses it for Range.
// The producer explicitly reports the semantic kind in these normal fixtures.
namespace GraphicsStandardC16DiagnosticSourceFixture
{
using Kind = GraphicsContentKind;
using State = GraphicsRasterSampleCoverage;
using Regions = std::vector<GraphicsRasterCoverageRegion>;
inline constexpr int width = 3, height = 2, stride = 8;
inline constexpr std::array<std::uint16_t, width*height> samples{0,257,65535,16384,32769,61440};
inline constexpr std::array<std::uint8_t, stride*height> bytes{
    0,0,1,1,255,255,0xAC,0xBD,0,64,1,128,0,240,0xCE,0xDF};
struct Case { const char* name; Kind kind; bool coverage; };
inline constexpr Case cases[]{
    {"range", Kind::Range, false}, {"disparity", Kind::Disparity, false},
    {"range-coverage", Kind::Range, true}, {"disparity-coverage", Kind::Disparity, true},
    {"unreported-role", Kind::Unspecified, false},
};
inline GraphicsSampleComponentLayout layout()
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x011000B8U, std::nullopt, {}};
    result.extent = GraphicsSampleExtent{width,height};
    result.parts.resize(1);
    auto& part = result.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = result.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, std::uint64_t(stride*8)};
    part.byteOrder = GraphicsSampleByteOrder::LittleEndian;
    part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    part.source.partId = 4U;
    return result;
}
inline GraphicsResult<GraphicsFrame> sourceFrame(graphics_frame_detail::GraphicsFrameContext& context, const Case& spec)
{
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 85U;
    auto source = builder.addSourceComponent("coordinate-original",layout(),{{bytes.data(),bytes.size()}},
        "Original C16","capture");
    source.capture().content = spec.kind;
    source.capture().attributes.setReal("ExposureTime",13.5,"us");
    if (spec.coverage)
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U,
            Regions{{0,0,2,2,State::Measured},{2,0,1,1,State::Unavailable},{2,1,1,1,State::Unknown}}};
    return builder.publish();
}
inline std::vector<std::uint8_t> words()
{
    std::vector<std::uint8_t> result;
    for (auto sample : samples)
    {
        result.push_back(static_cast<std::uint8_t>(sample));
        result.push_back(static_cast<std::uint8_t>(sample >> 8U));
    }
    return result;
}
inline State coverageAt(const Case& spec,int x,int y)
{
    if (!spec.coverage || x<2) return State::Measured;
    return y==0 ? State::Unavailable : State::Unknown;
}
}
