#pragma once

#include "GraphicsStandardMono1pSourceFixture.h"

namespace GraphicsStandardConfidence1SourceFixture
{
namespace Binary = GraphicsStandardMono1pSourceFixture;
using State = GraphicsRasterSampleCoverage;
inline constexpr int width = Binary::width, height = Binary::height;
inline constexpr std::uint32_t code = 0x010800C4U;
struct Case { const char* name; int stride; int reportMode; };
inline constexpr Case cases[]{
    {"tight", width, 0}, {"padded-whole-grid", width+3, 1}, {"padded-part-zero", width+3, 2}};

// PFNC Confidence1 is unpacked. The same independent 0/1 observations
// occupy individual bytes, with the standard zero padding within each byte.
inline std::vector<std::uint8_t> bytes(const Case& spec)
{
    std::vector<std::uint8_t> result(static_cast<std::size_t>(spec.stride) * height, 0xBCU);
    for (int y=0; y<height; ++y)
        for (int x=0; x<width; ++x)
            result[y*spec.stride+x] = static_cast<std::uint8_t>(Binary::codes[y][x]);
    return result;
}

inline GraphicsResult<GraphicsFrame> sourceFrame(graphics_frame_detail::GraphicsFrameContext& context, const Case& spec)
{
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{width, height};
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, std::uint64_t(spec.stride)*8U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    part.source.partId = 11U;
    const auto raw = bytes(spec);
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 94U;
    auto source = builder.addSourceComponent("unpacked-confidence", layout, {{raw.data(), raw.size()}},
        "Reported Confidence1", "capture");
    source.capture().attributes.setReal("ExposureTime", 21.5, "us");
    if (spec.reportMode != 0)
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            spec.reportMode == 2 ? std::optional<std::uint32_t>{0U} : std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{
                {0, 0, 11, 2, State::Measured}, {11, 0, 2, 1, State::Unavailable},
                {11, 1, 2, 1, State::Unknown}}};
    return builder.publish();
}

inline State coverageAt(const Case& spec, const int x, const int y)
{
    return !spec.reportMode || x < 11 ? State::Measured : y == 0 ? State::Unavailable : State::Unknown;
}
}
