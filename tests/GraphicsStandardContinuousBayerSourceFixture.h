#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstdint>
#include <vector>

// Official PFNC 2.5 §§3.1.7, 6.3.1, 6.7 and Pixel Format Values.
// The fixed three-by-four complete original has no line padding. Each
// independent literal code sequence is shared by the four distinct CFA phases.
namespace GraphicsStandardContinuousBayerSourceFixture
{
inline constexpr int width = 3, height = 4;
struct Depth
{
    int bits;
    std::array<std::uint16_t, width * height> samples;
    std::vector<std::uint8_t> bytes;
};
inline const Depth depths[]{
    {10, {0, 1, 1023, 512, 341, 700, 32, 992, 255, 511, 17, 944},
        {0x00, 0x04, 0xF0, 0x3F, 0x80, 0x55, 0xF1, 0x0A, 0x02, 0xF8, 0xFF, 0xFC, 0x17, 0x01, 0xEC}},
    {12, {0, 257, 4095, 2048, 1365, 2748, 128, 3968, 1023, 2047, 17, 3776},
        {0x00, 0x10, 0x10, 0xFF, 0x0F, 0x80, 0x55, 0xC5, 0xAB, 0x80, 0x00, 0xF8, 0xFF, 0xF3, 0x7F, 0x11, 0x00, 0xEC}},
    {14, {0, 291, 16383, 8192, 5461, 10940, 512, 15872, 4095, 8191, 17, 15104},
        {0x00, 0xC0, 0x48, 0xF0, 0xFF, 0x03, 0x80, 0x55, 0x15, 0xAF, 0x0A, 0x20, 0x00, 0xF8, 0xFF, 0xCF, 0xFF, 0x17, 0x01, 0x00, 0xEC}},
};

struct Case
{
    const char* name;
    std::uint32_t code;
    int depthIndex;
    GraphicsImagePixelFormat wordView;
    std::array<char, 4> tile;
};
using Format = GraphicsImagePixelFormat;
inline const Case cases[]{
    {"BayerGR10p", 0x010A0056U, 0, Format::BayerGR10, {'G', 'R', 'B', 'G'}},
    {"BayerRG10p", 0x010A0058U, 0, Format::BayerRG10, {'R', 'G', 'G', 'B'}},
    {"BayerGB10p", 0x010A0054U, 0, Format::BayerGB10, {'G', 'B', 'R', 'G'}},
    {"BayerBG10p", 0x010A0052U, 0, Format::BayerBG10, {'B', 'G', 'G', 'R'}},
    {"BayerGR12p", 0x010C0057U, 1, Format::BayerGR12, {'G', 'R', 'B', 'G'}},
    {"BayerRG12p", 0x010C0059U, 1, Format::BayerRG12, {'R', 'G', 'G', 'B'}},
    {"BayerGB12p", 0x010C0055U, 1, Format::BayerGB12, {'G', 'B', 'R', 'G'}},
    {"BayerBG12p", 0x010C0053U, 1, Format::BayerBG12, {'B', 'G', 'G', 'R'}},
    {"BayerGR14p", 0x010E0105U, 2, Format::BayerGR14, {'G', 'R', 'B', 'G'}},
    {"BayerRG14p", 0x010E0106U, 2, Format::BayerRG14, {'R', 'G', 'G', 'B'}},
    {"BayerGB14p", 0x010E0107U, 2, Format::BayerGB14, {'G', 'B', 'R', 'G'}},
    {"BayerBG14p", 0x010E0108U, 2, Format::BayerBG14, {'B', 'G', 'G', 'R'}},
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
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    part.source.partId = 5U;
    return result;
}

inline GraphicsResult<GraphicsFrame> sourceFrame(graphics_frame_detail::GraphicsFrameContext& context,
    const Case& spec, int reportMode = 0)
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    const auto& depth = depths[spec.depthIndex];
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 82U;
    auto source = builder.addSourceComponent("continuous-bayer", layout(spec),
        {{depth.bytes.data(), depth.bytes.size()}}, "Original continuous Bayer", "capture");
    source.capture().attributes.setReal("ExposureTime", 15.5, "us");
    if (reportMode != 0)
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            reportMode == 1 ? std::optional<std::uint32_t>(0U) : std::nullopt,
            Regions{{0, 0, 2, 4, State::Measured}, {2, 0, 1, 2, State::Unavailable},
                {2, 2, 1, 2, State::Unknown}}};
    return builder.publish();
}

inline std::vector<std::uint8_t> wordBytes(const Case& spec)
{
    std::vector<std::uint8_t> words;
    for (const auto code : depths[spec.depthIndex].samples)
    {
        words.push_back(static_cast<std::uint8_t>(code & 0xFFU));
        words.push_back(static_cast<std::uint8_t>(code >> 8U));
    }
    return words;
}
}
