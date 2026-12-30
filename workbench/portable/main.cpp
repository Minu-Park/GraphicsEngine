#include "PortableRender.h"
#include "WorkbenchFixtureComposition.h"
#include "WorkbenchFixtures.h"
#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuProcessing.h"
#include "data/GraphicsImageReader.h"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string_view>
#include <utility>

namespace {

using namespace ge::workbench;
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
    if (revision == (std::numeric_limits<std::uint64_t>::max)()) {
        std::cerr << "The last sequence has no adjacent sequence to compose\n";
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

    GraphicsEngine engine(GraphicsEngine::Config{kWorkbenchFrameBudget});
    auto registered = engine.registerProducer({"workbench"});
    if (!registered) return 1;
    auto producer = std::move(registered).value();
    auto& context = producer.context();
    auto image = makeSyntheticFrame(FixtureKind::Image, revision, context);
    auto range = makeSyntheticFrame(FixtureKind::Range, revision, context);
    if (!image || !range) return 1;
    const auto sourceImage = makeFixtureRenderSource(FixtureKind::Image, generation, std::move(image).value());
    const auto sourceRange = makeFixtureRenderSource(FixtureKind::Range, generation, std::move(range).value());
    if (!sourceImage || !sourceRange) return 1;
    auto rawRaster = renderImage(*sourceImage, kImageResourceId);
    auto rangeRaster = renderRange(*sourceRange, kRangeResourceId);
    auto composed = composeSyntheticImage(sourceImage->frame(), context);
    if (!rawRaster || !rangeRaster || !composed) return 1;
    const auto sourceComposition = makeFixtureRenderSource(FixtureKind::Image, generation, std::move(composed).value());
    if (!sourceComposition) return 1;
    auto metrics = GraphicsCpu::analyze(GraphicsImageReader(
        GraphicsImageHandle(sourceComposition->frame(), sourceComposition->images().front())));
    if (!metrics) return 1;
    auto composedRaster = renderImage(*sourceComposition, kImageResourceId);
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
