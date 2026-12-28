#pragma once

#include "GraphicsStandardRgbAlignedSourceFixture.h"
#include "GraphicsStandardRgbPlanarSourceFixture.h"

// Coverage belongs to a logical raster, not the storage plane's byte rows.
// Reuse the established independently declared PFNC RGB/BGR golden samples.
namespace GraphicsStandardColorCoverageSourceFixture
{
namespace Planar = GraphicsStandardRgbPlanarSourceFixture;
namespace Aligned = GraphicsStandardRgbAlignedSourceFixture;
using State = GraphicsRasterSampleCoverage;
using Regions = std::vector<GraphicsRasterCoverageRegion>;
inline constexpr int width = Planar::width, height = Planar::height;
enum class Report { Absent, WholeRegions, WholeComplete, PartRegions };
struct Case
{
    const char* name;
    int format; // 0: RGB8, 1--3: word planar, 4: BGR8a32.
    Report report;
};
inline constexpr Case cases[]{
    {"rgb8-whole", 0, Report::WholeRegions}, {"rgb10-whole", 1, Report::WholeRegions},
    {"rgb12-whole", 2, Report::WholeRegions}, {"rgb16-whole", 3, Report::WholeRegions},
    {"rgb8-absent", 0, Report::Absent}, {"rgb10-plane-only", 1, Report::PartRegions},
    {"rgb12-complete", 2, Report::WholeComplete}, {"bgr8a32-whole", 4, Report::WholeRegions},
    {"bgr8a32-part", 4, Report::PartRegions}, {"bgr8a32-absent", 4, Report::Absent},
};
inline bool isAligned(const Case& spec) { return spec.format == 4; }
inline const Planar::WordCase* wordCase(const Case& spec)
{
    return spec.format > 0 && spec.format < 4 ? &Planar::wordCases[spec.format - 1] : nullptr;
}
inline bool projectsCoverage(const Case& spec)
{
    return spec.report != Report::Absent && (spec.report != Report::PartRegions || isAligned(spec));
}
inline State expectedCoverage(const Case& spec, int x, int y)
{
    if (!projectsCoverage(spec) || spec.report == Report::WholeComplete || x < 2)
        return State::Measured;
    return y == 0 ? State::Unavailable : State::Unknown;
}
inline GraphicsImagePixelFormat pixelFormat(const Case& spec)
{
    const auto* word = wordCase(spec);
    return isAligned(spec) ? GraphicsImagePixelFormat::BGR24
        : word ? word->output : GraphicsImagePixelFormat::RGB24;
}
inline auto packing(const Case& spec)
{
    const auto* word = wordCase(spec);
    return word ? word->packing : GraphicsImagePacking::Packed;
}
inline std::uint16_t code(const Case& spec, int x, int y, std::size_t channel)
{
    const auto* word = wordCase(spec);
    return word ? Planar::wordCode(*word, x, y, channel) : Planar::colors[y][x][channel];
}
inline std::vector<std::uint8_t> imageCodes(const Case& spec)
{
    const auto* word = wordCase(spec);
    if (!isAligned(spec))
        return Planar::interleavedCodes(word ? Planar::wordBytes(*word) : Planar::bytes(),
            word ? Planar::wordStrides : Planar::strides, word ? 2 : 1);
    std::vector<std::uint8_t> result;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            for (int c = 2; c >= 0; --c) result.push_back(Planar::colors[y][x][c]);
    return result;
}
inline GraphicsResult<GraphicsFrame> sourceFrame(
    graphics_frame_detail::GraphicsFrameContext& context, const Case& spec)
{
    const auto* word = wordCase(spec);
    const auto planar = word ? Planar::wordBytes(*word) : Planar::bytes();
    const auto aligned = Aligned::bytes(true);
    const auto layout = isAligned(spec) ? Aligned::layout(Aligned::bgrCode)
        : word ? Planar::wordLayout(*word) : Planar::layout();
    std::vector<GraphicsSamplePartSource> parts;
    if (isAligned(spec)) parts.push_back({aligned.data(), aligned.size()});
    else for (const auto& plane : planar) parts.push_back({plane.data(), plane.size()});
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 83U;
    auto source = builder.addSourceComponent("color-original", layout, parts.data(), parts.size(),
        "Original color", "capture");
    source.capture().attributes.setReal("ExposureTime", 32.5, "us");
    if (spec.report != Report::Absent)
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            spec.report == Report::PartRegions ? std::optional<std::uint32_t>(0U) : std::nullopt,
            spec.report == Report::WholeComplete ? GraphicsRasterCoverage(GraphicsCompleteRasterCoverage{})
                : GraphicsRasterCoverage(Regions{{0,0,2,2,State::Measured},
                    {2,0,1,1,State::Unavailable}, {2,1,1,1,State::Unknown}})};
    return builder.publish();
}
} // namespace GraphicsStandardColorCoverageSourceFixture
