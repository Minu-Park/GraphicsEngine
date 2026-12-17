#ifdef NDEBUG
#undef NDEBUG
#endif

#include "PortableRender.h"
#include "WorkbenchFixtures.h"
#include "data/GraphicsCpuProcessing.h"
#include "engine/GraphicsFrameBuilder.h"

#include <algorithm>
#include <cassert>
#include <sstream>
#include <vector>

using namespace ge::workbench;
using namespace ge::workbench::portable;

int main()
{
    auto images = GraphicsRenderSource::make("image", {1, 0}, makeSyntheticFrame(FixtureKind::Image).value()).value();
    assert(images.sourceId() == "image" && images.revision().sequence == 0);
    const auto* originalPixels = images.images()[0].payload.pixels.data();
    auto raster = renderImage(images, "synthetic-image").value();
    assert(raster.width == 161 && raster.height == 97 && raster.rgb.size() == 3 * 161 * 97);
    assert(raster.rgb[3U * (11 * 161 + 15)] == 238 && raster.rgb[3U * 161] == 24);
    for (std::size_t i = 0; i < raster.rgb.size(); i += 3)
        assert(raster.rgb[i] == raster.rgb[i + 1] && raster.rgb[i] == raster.rgb[i + 2]);
    std::ostringstream ppm;
    assert(raster.writePpm(ppm));
    assert(ppm.str().substr(0, 14) == "P6\n161 97\n255\n" && ppm.str().size() == 14 + raster.rgb.size());
    assert(!renderImage(images, "absent"));
    assert(!renderRange(images, "synthetic-image"));
    auto revised = GraphicsRenderSource::make("image", {1, 1},
        makeSyntheticFrame(FixtureKind::Image, 1).value()).value();
    assert(renderImage(revised, "synthetic-image").value().rgb[0] == 28);
    assert(images.images()[0].payload.pixels.data() == originalPixels && originalPixels[0] == 24);
    const auto& a = images.images()[0].payload;
    const auto& b = revised.images()[0].payload;
    auto composition = GraphicsCpu::compose(GraphicsFrameContext::local(), 322, 97,
        a, {{0, 0, 161, 97}, 0, 0}, b, {{0, 0, 161, 97}, 161, 0}).value();
    assert(composition.stride == 322 && composition.pixels[0] == 24 && composition.pixels[161] == 28);
    const auto metrics = GraphicsCpu::analyze(composition).value();
    assert(metrics.count == 322U * 97U && metrics.minimum == 24 && metrics.maximum == 238);

    const auto range = GraphicsRenderSource::make("range", {1, 0}, makeSyntheticFrame(FixtureKind::Range).value()).value();
    const auto geometry = renderRange(range, "synthetic-range").value();
    assert(geometry.width == 480 && geometry.height == 360);
    assert(std::any_of(geometry.rgb.cbegin(), geometry.rgb.cend(), [](auto sample) { return sample != 12; }));

    // One visible physical sample, one much higher masked sample. The former
    // fits at the exact center and the latter must not affect framing or color.
    GraphicsFrameBuilder builder;
    RangeFrame near;
    near.width = 2;
    near.height = 1;
    near.lengthUnit = GraphicsLengthUnit::Micrometer;
    near.xScale = 500;
    near.yScale = 800;
    near.zScale = 250;
    near.zValues = builder.adopt(std::vector<float>{4, 99}).value();
    near.validMask = builder.adopt(std::vector<std::uint8_t>{1, 0}).value();
    builder.addRange("masked", near);
    auto masked = GraphicsRenderSource::make("range", {1, 1}, std::move(builder).publish().value()).value();
    auto singleton = renderRange(masked, "masked").value();
    const auto center = 3U * (180 * 480 + 240);
    assert(singleton.rgb[center] == 120 && singleton.rgb[center + 1] == 165 && singleton.rgb[center + 2] == 160);
    assert(std::count_if(singleton.rgb.cbegin(), singleton.rgb.cend(), [](auto sample) { return sample != 12; }) == 27);

    // Change encoded calibration without touching samples or their ownership.
    GraphicsFrameBuilder alteredBuilder;
    auto alteredRange = range.ranges()[0].payload;
    const auto unchanged = alteredRange.zValues.data();
    alteredRange.zScale *= 2;
    alteredBuilder.addRange("synthetic-range", alteredRange);
    auto altered = GraphicsRenderSource::make("range", {1, 1},
        std::move(alteredBuilder).publish().value()).value();
    assert(altered.ranges()[0].payload.zValues.data() == unchanged);
    assert(renderRange(altered, "synthetic-range").value().rgb != geometry.rgb);
}
