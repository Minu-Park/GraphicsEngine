#ifdef NDEBUG
#undef NDEBUG
#endif

#include "PortableRender.h"
#include "WorkbenchFixtureComposition.h"
#include "WorkbenchFixtures.h"
#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuProcessing.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cassert>
#include <limits>
#include <optional>
#include <sstream>
#include <vector>

using namespace ge::workbench;
using namespace ge::workbench::portable;

namespace {

std::uint64_t payloadDigest(const GraphicsSpan<std::uint8_t>& pixels)
{
    std::uint64_t digest = 0xcbf29ce484222325ULL;
    for (const auto byte : pixels)
        digest = (digest ^ byte) * 1099511628211ULL;
    return digest;
}

void managedFixturePath()
{
    std::optional<GraphicsRenderSource> retained;
    {
        GraphicsEngine engine(GraphicsEngine::Config{kWorkbenchFrameBudget});
        auto owner = engine.registerProducer({"fixture-test"}).value();
        auto& context = owner.context();
        const auto image = makeFixtureRenderSource(FixtureKind::Image, 3,
            makeSyntheticFrame(FixtureKind::Image, 0, context).value()).value();
        const auto range = makeFixtureRenderSource(FixtureKind::Range, 3,
            makeSyntheticFrame(FixtureKind::Range, 0, context).value()).value();
        assert(!makeFixtureRenderSource(FixtureKind::Image, 3, range.frame()));
        assert(!makeFixtureRenderSource(FixtureKind::Image, 0, image.frame()));
        const auto& raw = image.images()[0].payload;
        const auto& map = range.ranges()[0].payload;
        assert(raw.pixels.allocation()->origin() == GraphicsAllocationOrigin::Managed);
        assert(raw.pixels.allocation()->domainId() == context.domainId());
        assert(map.zValues.allocation()->domainId() == context.domainId());
        assert(map.validMask.allocation()->domainId() == context.domainId());
        assert(map.lengthUnit == GraphicsLengthUnit::Micrometer && map.xScale == 250 && map.zScale == 125);
        assert((image.revision() == GraphicsRenderRevision{3, 0}) && image.sourceId() == "image");
        assert((range.revision() == GraphicsRenderRevision{3, 0}) && range.sourceId() == "range");
        assert(payloadDigest(raw.pixels) == 0x9b4afb2fb2570a50ULL); // includes 0xCD padding

        retained = makeFixtureRenderSource(FixtureKind::Image, 3, composeSyntheticImage(image.frame(), context).value());
        assert(retained && (retained->revision() == GraphicsRenderRevision{3, 1}));
        assert(retained->sourceId() == image.sourceId() && retained->frame().metadata().frameId == kCompositeFrameId);
        assert(retained->images()[0].descriptor.id == kImageResourceId);
        const auto& output = retained->images()[0].payload;
        assert(output.stride == 322 && output.frameSequence == 1);
        assert(output.pixels.allocation()->domainId() == context.domainId());
        assert(output.pixels.data() != raw.pixels.data() && payloadDigest(output.pixels) == 0x89f248f86e181259ULL);
        const auto metrics = GraphicsCpu::analyze(output).value();
        assert(metrics.count == 322U * 97U && metrics.minimum == 24 && metrics.maximum == 238);
        const auto repeated = composeSyntheticImage(retained->frame(), context).value();
        assert(repeated.metadata().frameIndex == 2 && repeated.images()[0].payload.width == 322);
        assert(repeated.images()[0].payload.data()[0] == 28 && repeated.images()[0].payload.data()[161] == 32);

        const auto bytes = engine.stats().managedBytes;
        assert(bytes >= raw.pixels.sizeBytes() + map.zValues.sizeBytes() + map.validMask.sizeBytes()
            + output.pixels.sizeBytes());
        GraphicsImportReport report;
        auto replay = owner.importFrame(retained->frame(), {}, &report).value();
        assert(report.sameFrame && report.copyBytes == 0 && report.reboundBytes == 0);
        assert(replay.images()[0].payload.pixels.allocation() == output.pixels.allocation());
        assert(engine.stats().managedBytes == bytes);

        const auto last = (std::numeric_limits<std::uint64_t>::max)();
        const auto beforeLast = makeSyntheticFrame(FixtureKind::Image, last - 1U, context).value();
        const auto lastComposite = composeSyntheticImage(beforeLast, context).value();
        assert(lastComposite.metadata().frameIndex == last && lastComposite.images()[0].payload.frameSequence == last);
        assert(composeSyntheticImage(lastComposite, context).error() == GraphicsFrameError::Capacity);
        auto capped = engine.registerProducer({"capped", 0U, 1024U}).value();
        assert(makeSyntheticFrame(FixtureKind::Image, 0, capped.context()).error()
            == GraphicsFrameError::Capacity);
        owner = GraphicsProducer{};
        assert(payloadDigest(output.pixels) == 0x89f248f86e181259ULL);
        engine.beginShutdown();
    }
    assert(retained && payloadDigest(retained->images()[0].payload.pixels) == 0x89f248f86e181259ULL);
    assert(renderImage(*retained, kImageResourceId).value().rgb[0] == 24);
}

} // namespace

int main()
{
    managedFixturePath();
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
    const auto range = GraphicsRenderSource::make("range", {1, 0}, makeSyntheticFrame(FixtureKind::Range).value()).value();
    const auto geometry = renderRange(range, "synthetic-range").value();
    assert(geometry.width == 480 && geometry.height == 360);
    assert(std::any_of(geometry.rgb.cbegin(), geometry.rgb.cend(), [](auto sample) { return sample != 12; }));

    // One visible physical sample, one much higher masked sample. The former
    // fits at the exact center and the latter must not affect framing or color.
    GraphicsFrameAssembler builder;
    RangeFrame near;
    near.width = 2;
    near.height = 1;
    near.lengthUnit = GraphicsLengthUnit::Micrometer;
    near.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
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
    GraphicsFrameAssembler alteredBuilder;
    auto alteredRange = range.ranges()[0].payload;
    const auto unchanged = alteredRange.zValues.data();
    alteredRange.zScale *= 2;
    alteredBuilder.addRange("synthetic-range", alteredRange);
    auto altered = GraphicsRenderSource::make("range", {1, 1},
        std::move(alteredBuilder).publish().value()).value();
    assert(altered.ranges()[0].payload.zValues.data() == unchanged);
    assert(renderRange(altered, "synthetic-range").value().rgb != geometry.rgb);
    // Same backing for the native micrometer cloud and mesh.
    GraphicsFrameAssembler xyzBuilder;
    PointCloudData cloud;
    cloud.coordinateUnit = GraphicsLengthUnit::Micrometer;
    cloud.xyz = xyzBuilder.adopt(std::vector<float>{0, 0, 0, 2000, 0, 0, 0, 3000, 1000, 0, 2000, 3000}).value();
    SurfaceMeshData mesh;
    mesh.xyz = cloud.xyz;
    mesh.coordinateUnit = cloud.coordinateUnit;
    mesh.triangles = xyzBuilder.adopt(std::vector<std::uint32_t>{0, 1, 2}).value();
    xyzBuilder.addPointCloud("native-points", cloud).addSurface("native-mesh", mesh);
    auto xyz = GraphicsRenderSource::make("geometry", {2, 9},
        std::move(xyzBuilder).publish().value()).value();
    assert(xyz.sourceId() == "geometry" && xyz.revision().generation == 2 && xyz.revision().sequence == 9);
    assert(xyz.pointClouds()[0].payload.xyz.data() == xyz.surfaces()[0].payload.xyz.data());
    const auto clouds = renderCloud(xyz, "native-points").value();
    const auto edges = renderMesh(xyz, "native-mesh").value();
    assert(clouds.rgb != edges.rgb);
    assert(std::count(clouds.rgb.cbegin(), clouds.rgb.cend(), 245) == 0);
    assert(std::count(edges.rgb.cbegin(), edges.rgb.cend(), 245) > 300);
    assert(!renderCloud(xyz, "native-mesh") && !renderMesh(xyz, "native-points"));

    // Equivalent canonical millimeter values render identically. Changing
    // triangle connectivity with the same vertices changes the edge pixels.
    GraphicsFrameAssembler mmBuilder;
    PointCloudData mm = cloud;
    mm.coordinateUnit = GraphicsLengthUnit::Millimeter;
    mm.xyz = mmBuilder.adopt(std::vector<float>{0, 0, 0, 2, 0, 0, 0, 3, 1, 0, 2, 3}).value();
    mesh.triangles = mmBuilder.adopt(std::vector<std::uint32_t>{0, 1, 3}).value();
    mmBuilder.addPointCloud("native-points", mm).addSurface("native-mesh", mesh);
    auto changed = GraphicsRenderSource::make("geometry", {2, 10},
        std::move(mmBuilder).publish().value()).value();
    assert(renderCloud(changed, "native-points").value().rgb == clouds.rgb);
    assert(renderMesh(changed, "native-mesh").value().rgb != edges.rgb);

    GraphicsFrameAssembler badBuilder;
    mesh.triangles = badBuilder.adopt(std::vector<std::uint32_t>{0, 1, 4}).value();
    badBuilder.addSurface("invalid-index", mesh);
    assert(!std::move(badBuilder).publish());
}
