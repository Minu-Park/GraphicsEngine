#include "PortableRender.h"
#include "WorkbenchFixtures.h"
#include "data/GraphicsCpuProcessing.h"
#include "engine/GraphicsFrameBuilder.h"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <utility>

namespace {

using ge::workbench::FixtureKind;
using ge::workbench::makeSyntheticFrame;
using namespace ge::workbench::portable;

bool save(const std::filesystem::path& path, const Raster& raster)
{
    std::ofstream output(path, std::ios::binary);
    if (!raster.writePpm(output)) return false;
    output.close();
    return static_cast<bool>(output);
}

} // namespace

int main(int argc, char** argv)
{
    std::uint64_t revision = 0;
    std::uint64_t generation = 1;
    const auto parse = [](std::string_view text, std::uint64_t& value) {
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size();
    };
    if (argc < 2 || argc > 4 || (argc >= 3 && !parse(argv[2], revision))
        || (argc == 4 && (!parse(argv[3], generation) || generation == 0)))
    {
        std::cerr << "Usage: GraphicsEngineWorkbenchPortable <existing output directory> [sequence] [generation]\n";
        return 2;
    }
    const std::filesystem::path directory(argv[1]);
    const auto original = directory / "image.ppm";
    const auto points = directory / "range.ppm";
    const auto processed = directory / "composition.ppm";
    if (!std::filesystem::is_directory(directory) || std::filesystem::exists(original)
        || std::filesystem::exists(points) || std::filesystem::exists(processed))
    {
        std::cerr << "Provide an existing directory without image.ppm, range.ppm or composition.ppm\n";
        return 2;
    }

    auto image = makeSyntheticFrame(FixtureKind::Image, revision);
    auto range = makeSyntheticFrame(FixtureKind::Range, revision);
    auto adjacent = makeSyntheticFrame(FixtureKind::Image, (revision % 8 + 1) % 8);
    if (!image || !range || !adjacent) return 1;
    const auto sourceImage = GraphicsRenderSource::make("image", {generation, revision}, std::move(image).value());
    const auto sourceRange = GraphicsRenderSource::make("range", {generation, revision}, std::move(range).value());
    if (!sourceImage || !sourceRange) return 1;
    auto rawRaster = renderImage(*sourceImage, "synthetic-image");
    auto rangeRaster = renderRange(*sourceRange, "synthetic-range");

    const auto& a = sourceImage->images()[0].payload;
    const auto& b = adjacent.value().images()[0].payload;
    auto composed = GraphicsCpu::compose(GraphicsFrameContext::local(), a.width + b.width, a.height,
        a, {{0, 0, a.width, a.height}, 0, 0}, b, {{0, 0, b.width, b.height}, a.width, 0});
    if (!rawRaster || !rangeRaster || !composed) return 1;
    auto metrics = GraphicsCpu::analyze(composed.value());
    if (!metrics) return 1;
    GraphicsFrameBuilder builder;
    builder.setMetadata(sourceImage->frame().metadata());
    builder.addImage("composition", std::move(composed).value(), "Side-by-side revisions");
    auto frame = std::move(builder).publish();
    if (!frame) return 1;
    const auto sourceComposition = GraphicsRenderSource::make(sourceImage->sourceId(), sourceImage->revision(), std::move(frame).value());
    if (!sourceComposition) return 1;
    auto composedRaster = renderImage(*sourceComposition, "composition");
    if (!composedRaster || !save(original, rawRaster.value()) || !save(points, rangeRaster.value())
        || !save(processed, composedRaster.value()))
    {
        std::cerr << "Could not write portable preview files\n";
        return 1;
    }

    std::cout << sourceImage->sourceId() << " and " << sourceRange->sourceId()
              << " generation " << sourceImage->revision().generation << " sequence " << sourceImage->revision().sequence
              << "; composition samples " << metrics.value().count << ", mean " << metrics.value().mean << '\n';
}
