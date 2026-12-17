#ifdef NDEBUG
#undef NDEBUG
#endif

#include "PortableRender.h"
#include "tests/WorkbenchFixtureContract.h"
#include <backend/GraphicsEngine.h>
#include <data/GraphicsCpuProcessing.h>

#include <cassert>
#include <cmath>
#include <optional>
#include <utility>

using namespace ge::workbench;

int main()
{
    constexpr std::uint64_t generation = 17;
    std::optional<GraphicsRenderSource> retained;
    std::optional<GraphicsRenderSource> retainedRange;
    const std::uint8_t* imageBytes = nullptr;
    const float* rangeSamples = nullptr;
    {
        GraphicsEngine engine({kWorkbenchFrameBudget});
        auto producer = engine.registerProducer({"sdk-consumer"}).value();
        auto& context = producer.context();
        auto image = makeSyntheticFrame(FixtureKind::Image, tests::initial.sequence, context).value();
        auto range = makeSyntheticFrame(FixtureKind::Range, 0, context).value();
        imageBytes = image.images().front().payload.data();
        rangeSamples = range.ranges().front().payload.zValues.data();
        retained = makeFixtureRenderSource(FixtureKind::Image, generation, std::move(image));
        retainedRange = makeFixtureRenderSource(FixtureKind::Range, generation, std::move(range));
        assert(retained && (retained->revision() == GraphicsRenderRevision{generation, 0}));
        assert(retainedRange && (retainedRange->revision() == GraphicsRenderRevision{generation, 0}));
        assert(retained->sourceId() == fixtureSourceId(FixtureKind::Image));
        assert(retainedRange->sourceId() == fixtureSourceId(FixtureKind::Range));
        const auto* fixture = tests::checkedFixtureImage(retained->frame(), tests::initial);
        assert(fixture && fixture->data() == imageBytes);
        assert(fixture->pixels.allocation()->domainId() == context.domainId());

        const auto next = makeFixtureRenderSource(FixtureKind::Image, generation,
            makeSyntheticFrame(FixtureKind::Image, tests::nextFrame.sequence, context).value());
        assert(next && (next->revision() == GraphicsRenderRevision{generation, tests::nextFrame.sequence}));
        const auto* nextFixture = tests::checkedFixtureImage(next->frame(), tests::nextFrame);
        assert(nextFixture && nextFixture->data() != imageBytes);
        producer = GraphicsProducer{};
        engine.beginShutdown();
    }

    const auto* image = tests::checkedFixtureImage(retained->frame(), tests::initial);
    assert(image && image->data() == imageBytes);
    const auto& resource = retainedRange->ranges().front();
    const auto& range = resource.payload;
    const auto& metadata = retainedRange->frame().metadata();
    assert(metadata.frameIndex == 0 && metadata.frameId == kRangeResourceId && metadata.cohortId == "workbench");
    assert(resource.descriptor.id == kRangeResourceId && range.zValues.data() == rangeSamples);
    assert(range.width == 73 && range.height == 49 && range.lengthUnit == GraphicsLengthUnit::Micrometer);
    assert(range.xScale == 250 && range.yScale == 500 && range.zScale == 125);
    assert(!range.physicalPointIsRenderable(8 * 73 + 48));
    const auto stats = GraphicsCpu::analyze(*image);
    assert(stats && stats.value().count == 161 * 97 && stats.value().minimum == 24
        && stats.value().maximum == 238);
    const auto raster = portable::renderImage(*retained, kImageResourceId);
    assert(raster && raster.value().width == 161 && raster.value().height == 97);
    assert(raster.value().rgb[3 * 161] == 24); // First pixel of row two, not row-one padding.
    const auto rangeRaster = portable::renderRange(*retainedRange, kRangeResourceId);
    assert(rangeRaster && !rangeRaster.value().rgb.empty());
    assert(portable::renderRange(*retained, kImageResourceId).error() == GraphicsFrameError::InvalidInput);
}
