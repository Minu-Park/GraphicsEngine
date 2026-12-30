#ifdef NDEBUG
#undef NDEBUG
#endif

#include "PortableRender.h"
#include "WorkbenchFixtureComposition.h"
#include "WorkbenchFixtures.h"
#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuProcessing.h"
#include "data/GraphicsResourceAssembly.h"
#include "engine/GraphicsFrameInternals.h"
#include "../../tests/GraphicsImageFixture.h"

#include <algorithm>
#include <array>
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

/** The memory of the part that a channel lies in. */
GraphicsSpan<std::uint8_t> channelBytes(const GraphicsFrame& frame, const GraphicsChannelRef& reference)
{
    for (const auto& component : frame.sourceComponents())
    {
        if (component.descriptor.id != reference.componentId) continue;
        const auto& declared = component.payload.layout.channels;
        const auto part = declared.empty()
            ? graphicsChannelLayout(component.payload.layout).channels[reference.channel].position->part
            : declared[reference.channel].position->part;
        return component.payload.partBytes[part];
    }
    return {};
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
        const auto rawHandle = imageHandle(image.frame());
        const GraphicsSpan<std::uint8_t> rawPixels = imageBytes(rawHandle);
        const auto& map = range.ranges()[0].payload;
        assert(rawPixels.allocation()->origin() == GraphicsAllocationOrigin::Managed);
        assert(rawPixels.allocation()->domainId() == context.domainId());
        assert(channelBytes(range.frame(), map.z.samples).allocation()->domainId() == context.domainId());
        assert(channelBytes(range.frame(), map.z.validity).allocation()->domainId() == context.domainId());
        assert(map.lengthUnit == GraphicsLengthUnit::Micrometer && map.xScale == 250 && map.z.scale == 125);
        assert((image.revision() == GraphicsRenderRevision{3, 0}) && image.sourceId() == "image");
        assert((range.revision() == GraphicsRenderRevision{3, 0}) && range.sourceId() == "range");
        assert(payloadDigest(rawPixels) == 0x9b4afb2fb2570a50ULL); // includes 0xCD padding

        retained = makeFixtureRenderSource(FixtureKind::Image, 3, composeSyntheticImage(image.frame(), context).value());
        assert(retained && (retained->revision() == GraphicsRenderRevision{3, 1}));
        assert(retained->sourceId() == image.sourceId() && retained->frame().metadata().frameId == kCompositeFrameId);
        assert(retained->images()[0].descriptor.id == kImageResourceId);
        const auto outputHandle = imageHandle(retained->frame());
        const GraphicsSpan<std::uint8_t> outputPixels = imageBytes(outputHandle);
        assert(GraphicsImageReader(outputHandle).stride == 322 && retained->frame().metadata().frameIndex == 1);
        assert(outputPixels.allocation()->domainId() == context.domainId());
        assert(outputPixels.data() != rawPixels.data() && payloadDigest(outputPixels) == 0x89f248f86e181259ULL);
        const auto metrics = GraphicsCpu::analyze(GraphicsImageReader(outputHandle)).value();
        assert(metrics.count == 322U * 97U && metrics.minimum == 24 && metrics.maximum == 238);
        const auto repeated = composeSyntheticImage(retained->frame(), context).value();
        assert(repeated.metadata().frameIndex == 2 && imageHandle(repeated)->width == 322);
        const auto repeatedPixels = imageBytes(repeated);
        assert(repeatedPixels[0] == 28 && repeatedPixels[161] == 32);

        const auto bytes = engine.stats().managedBytes;
        assert(bytes >= rawPixels.sizeBytes() + channelBytes(range.frame(), map.z.samples).sizeBytes()
            + channelBytes(range.frame(), map.z.validity).sizeBytes() + outputPixels.sizeBytes());
        GraphicsImportReport report;
        auto replay = owner.importFrame(retained->frame(), {}, &report).value();
        assert(report.sameFrame && report.copyBytes == 0 && report.reboundBytes == 0);
        assert(imageBytes(replay).allocation() == outputPixels.allocation());
        assert(engine.stats().managedBytes == bytes);

        const auto last = (std::numeric_limits<std::uint64_t>::max)();
        const auto beforeLast = makeSyntheticFrame(FixtureKind::Image, last - 1U, context).value();
        const auto lastComposite = composeSyntheticImage(beforeLast, context).value();
        assert(lastComposite.metadata().frameIndex == last);
        assert(composeSyntheticImage(lastComposite, context).error() == GraphicsFrameError::Capacity);
        auto capped = engine.registerProducer({"capped", 0U, 1024U}).value();
        assert(makeSyntheticFrame(FixtureKind::Image, 0, capped.context()).error()
            == GraphicsFrameError::Capacity);
        owner = GraphicsProducer{};
        assert(payloadDigest(outputPixels) == 0x89f248f86e181259ULL);
        engine.beginShutdown();
    }
    assert(retained && payloadDigest(imageBytes(retained->frame())) == 0x89f248f86e181259ULL);
    assert(renderImage(*retained, kImageResourceId).value().rgb[0] == 24);
}

} // namespace

int main()
{
    managedFixturePath();
    auto images = GraphicsRenderSource::make("image", {1, 0}, makeSyntheticFrame(FixtureKind::Image).value()).value();
    assert(images.sourceId() == "image" && images.revision().sequence == 0);
    const auto* originalPixels = imageBytes(images.frame()).data();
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
    assert(imageBytes(images.frame()).data() == originalPixels && originalPixels[0] == 24);
    const auto range = GraphicsRenderSource::make("range", {1, 0}, makeSyntheticFrame(FixtureKind::Range).value()).value();
    const auto geometry = renderRange(range, "synthetic-range").value();
    assert(geometry.width == 480 && geometry.height == 360);
    assert(std::any_of(geometry.rgb.cbegin(), geometry.rgb.cend(), [](auto sample) { return sample != 12; }));

    // One visible physical sample, one much higher masked sample. The former
    // fits at the exact center and the latter must not affect framing or color.
    GraphicsFrameBuilder builder;
    auto near = builder.addRange("masked", 2, 1);
    near->lengthUnit = GraphicsLengthUnit::Micrometer;
    near->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    near->xScale = 500;
    near->yScale = 800;
    near->z.scale = 250;
    const float nearZ[] = {4, 99};
    const std::uint8_t nearValid[] = {1, 0};
    near.addZ<float>(nearZ);
    near.addValidity(near->z, nearValid);
    auto masked = GraphicsRenderSource::make("range", {1, 1}, std::move(builder).publish().value()).value();
    auto singleton = renderRange(masked, "masked").value();
    const auto center = 3U * (180 * 480 + 240);
    assert(singleton.rgb[center] == 120 && singleton.rgb[center + 1] == 165 && singleton.rgb[center + 2] == 160);
    assert(std::count_if(singleton.rgb.cbegin(), singleton.rgb.cend(), [](auto sample) { return sample != 12; }) == 27);

    // Change encoded calibration without touching samples or their ownership.
    GraphicsFrameAssembler alteredBuilder;
    alteredBuilder.revise(range.frame());
    auto& alteredRange = alteredBuilder.content().ranges.front().payload;
    const auto unchanged = channelBytes(range.frame(), range.ranges()[0].payload.z.samples).data();
    alteredRange.z.scale *= 2;
    auto altered = GraphicsRenderSource::make("range", {1, 1},
        std::move(alteredBuilder).publish().value()).value();
    assert(channelBytes(altered.frame(), altered.ranges()[0].payload.z.samples).data() == unchanged);
    assert(renderRange(altered, "synthetic-range").value().rgb != geometry.rgb);
    // Same backing for the native micrometer cloud and mesh.
    GraphicsFrameAssembler xyzBuilder;
    GraphicsResourceSamples sharedSamples(xyzBuilder, "native-shared", {}, 4, 1);
    const auto sharedXyz = xyzBuilder.adopt(
        std::vector<float>{0, 0, 0, 2000, 0, 0, 0, 3000, 1000, 0, 2000, 3000}).value();
    GraphicsChannelRef xRef, yRef, zRef;
    sharedSamples.add(sharedXyz, {{GraphicsChannelRole::CoordinateA, &xRef},
                                  {GraphicsChannelRole::CoordinateB, &yRef},
                                  {GraphicsChannelRole::CoordinateC, &zRef}});
    PointCloudData cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Micrometer;
    cloud.pointCount = 4;
    cloud.x.samples = xRef;
    cloud.y.samples = yRef;
    cloud.z.samples = zRef;
    SurfaceMeshData mesh;
    mesh.lengthUnit = GraphicsLengthUnit::Micrometer;
    mesh.pointCount = 4;
    mesh.x.samples = xRef;
    mesh.y.samples = yRef;
    mesh.z.samples = zRef;
    const auto meshTriangles = xyzBuilder.adopt(std::vector<std::uint32_t>{0, 1, 2}).value();
    addGraphicsTriangles(xyzBuilder, "native-mesh", {}, meshTriangles, mesh);
    xyzBuilder.addPointCloud("native-points", cloud).addSurface("native-mesh", mesh);
    auto xyz = GraphicsRenderSource::make("geometry", {2, 9},
        std::move(xyzBuilder).publish().value()).value();
    assert(xyz.sourceId() == "geometry" && xyz.revision().generation == 2 && xyz.revision().sequence == 9);
    assert(channelBytes(xyz.frame(), xyz.pointClouds()[0].payload.x.samples).data()
        == channelBytes(xyz.frame(), xyz.surfaces()[0].payload.x.samples).data());
    const auto clouds = renderCloud(xyz, "native-points").value();
    const auto edges = renderMesh(xyz, "native-mesh").value();
    assert(clouds.rgb != edges.rgb);
    assert(std::count(clouds.rgb.cbegin(), clouds.rgb.cend(), 245) == 0);
    assert(std::count(edges.rgb.cbegin(), edges.rgb.cend(), 245) > 300);
    assert(!renderCloud(xyz, "native-mesh") && !renderMesh(xyz, "native-points"));

    // Equivalent canonical millimeter values render identically. Changing
    // triangle connectivity with the same vertices changes the edge pixels.
    GraphicsFrameBuilder mmBuilder;
    auto mmCloud = mmBuilder.addPointCloud("native-points", 4);
    mmCloud->lengthUnit = GraphicsLengthUnit::Millimeter;
    const float mmXyz[] = {0, 0, 0, 2, 0, 0, 0, 3, 1, 0, 2, 3};
    mmCloud.addXyz<float>(mmXyz);
    auto mmMesh = mmBuilder.addSurface("native-mesh", 4, 1);
    mmMesh->lengthUnit = GraphicsLengthUnit::Micrometer;
    const float meshXyz[] = {0, 0, 0, 2000, 0, 0, 0, 3000, 1000, 0, 2000, 3000};
    const std::uint32_t changedTriangles[] = {0, 1, 3};
    mmMesh.addXyz<float>(meshXyz);
    mmMesh.addTriangles(changedTriangles);
    auto changed = GraphicsRenderSource::make("geometry", {2, 10},
        std::move(mmBuilder).publish().value()).value();
    assert(renderCloud(changed, "native-points").value().rgb == clouds.rgb);
    assert(renderMesh(changed, "native-mesh").value().rgb != edges.rgb);

    GraphicsFrameBuilder badBuilder;
    auto badMesh = badBuilder.addSurface("invalid-index", 4, 1);
    badMesh->lengthUnit = GraphicsLengthUnit::Micrometer;
    const std::uint32_t badTriangles[] = {0, 1, 4};
    badMesh.addXyz<float>(meshXyz);
    badMesh.addTriangles(badTriangles);
    assert(!std::move(badBuilder).publish());
}
