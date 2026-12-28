#pragma once

#include <GraphicsEngine/GraphicsFrame.h>
#include <array>
#include <cstdint>
#include <vector>

// PFNC 2.5 §§7.2, 9.1: complete, ordered semiplanar Y and CbCr.
namespace GraphicsStandardYcbcr420SourceFixture {
inline constexpr std::uint32_t code = 0x020C0112U;
inline constexpr int width = 4, height = 4;
using PlaneBytes = std::array<std::vector<std::uint8_t>, 2>;
using Rgb = std::array<std::uint8_t, 3>;
inline constexpr std::uint8_t luma[height][width] = {
    {100,116,100,116}, {132,148,132,148}, {0,255,135,135}, {32,200,135,135},
};
inline constexpr std::uint8_t chroma[height/2][width] = {
    {96,144,160,112}, {128,128,74,174},
};
inline constexpr std::array<std::uint8_t, width * height * 2> derivedCodes{
    100,96,116,144,100,160,116,112,
    132,96,148,144,132,160,148,112,
    0,128,255,128,135,74,135,174,
    32,128,200,128,135,74,135,174,
};
inline constexpr Rgb rgb[height][width] = {
    {{122,100,43}, {138,116,59}, {78,100,157}, {94,116,173}},
    {{154,132,75}, {170,148,91}, {110,132,189}, {126,148,205}},
    {{0,0,0}, {255,255,255}, {200,121,39}, {200,121,39}},
    {{32,32,32}, {200,200,200}, {200,121,39}, {200,121,39}},
};
inline PlaneBytes bytes(const std::array<int, 2>& strides)
{
    PlaneBytes result;
    for (int y = 0; y < height; ++y)
    {
        result[0].insert(result[0].end(), luma[y], luma[y] + width);
        result[0].insert(result[0].end(), strides[0] - width, std::uint8_t(190 + y));
    }
    for (int y = 0; y < height/2; ++y)
    {
        result[1].insert(result[1].end(), chroma[y], chroma[y] + width);
        result[1].insert(result[1].end(), strides[1] - width, std::uint8_t(210 + y));
    }
    return result;
}
inline GraphicsSampleComponentLayout layout(const std::array<int, 2>& strides)
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, {}, {}};
    result.extent = GraphicsSampleExtent{width, height};
    result.parts.resize(2);
    for (std::size_t p = 0; p < result.parts.size(); ++p)
    {
        auto& part = result.parts[p];
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = GraphicsSampleExtent{std::uint64_t(p == 0 ? width : width/2), std::uint64_t(p == 0 ? height : height/2)};
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, std::uint64_t(strides[p] * 8)};
        part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
        part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    }
    return result;
}
inline GraphicsResult<GraphicsFrame> sourceFrame(graphics_frame_detail::GraphicsFrameContext& context,
    const PlaneBytes& raw, const GraphicsSampleComponentLayout& declared, bool completeReport)
{
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 42U;
    const std::array<GraphicsSamplePartSource, 2> parts{{
        {raw[0].data(), raw[0].size()}, {raw[1].data(), raw[1].size()}}};
    auto source = builder.addSourceComponent("dart-e-420", declared, parts.data(), parts.size(), "Dart E YCbCr420", "capture");
    source.capture().attributes.setReal("ExposureTime", 20.5, "us");
    if (completeReport)
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};
    return builder.publish();
}
} // namespace GraphicsStandardYcbcr420SourceFixture
