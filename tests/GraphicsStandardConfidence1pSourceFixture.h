#pragma once

#include "GraphicsStandardMono1pSourceFixture.h"

// PFNC Confidence1p has one measured bit per sample. The same independently
// specified bit values exercise both documented complete packing layouts.
namespace GraphicsStandardConfidence1pSourceFixture
{
namespace Binary = GraphicsStandardMono1pSourceFixture;
using State = GraphicsRasterSampleCoverage;
inline constexpr int width = Binary::width, height = Binary::height;
inline constexpr std::uint32_t code = 0x010100C5U;
struct Case { const char* name; bool continuous; int reportMode; };
inline constexpr Case cases[]{
    {"line-padded", false, 0}, {"line-padded-part-zero", false, 2},
    {"continuous", true, 0}, {"continuous-whole-grid", true, 1}};

inline std::vector<std::uint8_t> bytes(const Case& spec)
{
    return spec.continuous ? std::vector<std::uint8_t>(Binary::continuousBytes.begin(), Binary::continuousBytes.end())
                           : Binary::bytes(3);
}

inline GraphicsResult<GraphicsFrame> sourceFrame(graphics_frame_detail::GraphicsFrameContext& context, const Case& spec)
{
    auto layout = spec.continuous ? Binary::continuousLayout() : Binary::layout(3);
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, std::nullopt, {}};
    layout.parts[0].source.partId = 7U;
    const auto raw = bytes(spec);
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 93U;
    auto source = builder.addSourceComponent("confidence-original", layout, {{raw.data(), raw.size()}},
        "Reported Confidence1p", "capture");
    source.capture().attributes.setReal("ExposureTime", 20.5, "us");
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
