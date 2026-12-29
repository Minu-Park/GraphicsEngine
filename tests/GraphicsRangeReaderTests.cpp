// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsResourceFixture.h"
#include "data/GraphicsRangeReader.h"

#include <GraphicsEngine/frame/GraphicsFrameBuilder.h>

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace
{
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
constexpr auto kMillimeter = GraphicsLengthUnit::Millimeter;

/** Three columns and two rows; the second sample is masked and the last one is not finite. */
RangeSamples smallRange()
{
    RangeSamples samples(3, 2, {1.0F, 2.0F, 3.0F, 4.0F, 5.0F, kNaN});
    samples.lengthUnit = kMillimeter;
    samples.validMask = {1U, 0U, 1U, 1U, 1U, 1U};
    return samples;
}

GraphicsRangeReader read(const RangeSamples& samples)
{
    return GraphicsRangeReader(publishedRange(samples));
}

bool same(const GraphicsRangeXY& a, const GraphicsRangeXY& b) { return a.x == b.x && a.y == b.y; }

/** Both ways to read positions agree for each sample. */
void sameForLoops(const GraphicsRangeReader& range)
{
    int calls = 0;
    range.visitPositions([&](const auto& positions) {
        ++calls;
        for (int row = 0; row < range.height(); ++row)
            for (int column = 0; column < range.width(); ++column)
            {
                const auto one = range.position(column, row);
                const auto fromLoop = positions(column, row);
                assert(static_cast<bool>(one) == static_cast<bool>(fromLoop));
                if (one) assert(one.xyz() == fromLoop.xyz());
            }
    });
    assert(calls == 1);
}

void positionsWithoutPhysicalCoordinatesAreColumnsAndRows()
{
    auto samples = smallRange();
    samples.lengthUnit = GraphicsLengthUnit::Micrometer;
    samples.z.scale = 10.0;
    const auto range = read(samples);
    assert(range && !range.hasPhysicalXY() && !range.hasEvenXY() && !range.physicalXY(0, 0, kMillimeter));
    // Only the height has a unit.
    assert(range.position(2, 0).xyz() == (std::array<double, 3>{2.0, 0.0, 30.0 * 0.001}));
    assert(range.position(1, 1).xyz() == (std::array<double, 3>{1.0, 1.0, 50.0 * 0.001}));
    assert(!range.position(1, 0) && !range.position(2, 1));
    assert(!range.position(-1, 0) && !range.position(3, 0) && !range.position(0, 2));
    sameForLoops(range);
}

void evenGridsHaveSteps()
{
    auto samples = smallRange();
    samples.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
    samples.xOffset = 100.0;
    samples.yOffset = 200.0;
    samples.xScale = 2.0;
    samples.yColumnStep = 1.0;
    samples.xRowStep = -1.0;
    samples.yScale = 3.0;
    const auto range = read(samples);
    assert(range.hasPhysicalXY() && range.hasEvenXY());
    assert(range.position(1, 1).xyz() == (std::array<double, 3>{101.0, 204.0, 5.0}));
    assert(same(range.physicalXY(1, 0, GraphicsLengthUnit::Micrometer), {102000.0, 201000.0}));
    assert(same(range.stepXY(2.0, -1.0, kMillimeter), {5.0, -1.0}));
    sameForLoops(range);
}

void explicitCoordinatesCanBeMissing()
{
    auto samples = smallRange();
    samples.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    samples.xValues = {10.0F, 11.0F, 12.0F, kNaN, 14.0F, 15.0F};
    samples.yValues = {20.0F, 21.0F, 22.0F, 23.0F, 24.0F, 25.0F};
    const auto range = read(samples);
    assert(range.hasPhysicalXY() && !range.hasEvenXY());
    assert(range.position(2, 0).xyz() == (std::array<double, 3>{12.0, 22.0, 3.0}));
    // The height is valid, but not its place.
    assert(range.value(RangeFrameChannel::Range, 0, 1, kMillimeter) == 4.0 && !range.position(0, 1));
    // The place of a masked height is known.
    assert(same(range.physicalXY(1, 0, kMillimeter), {11.0, 21.0}));
    sameForLoops(range);
}

void numbersThatCannotBeDrawnHaveNoPosition()
{
    auto samples = smallRange();
    samples.z.scale = 1.0e39;
    const auto range = read(samples);
    assert(*range.value(RangeFrameChannel::Range, 0, 0, kMillimeter) == 1.0e39);
    assert(!range.position(0, 0));
    sameForLoops(range);
}

void auxiliaryFieldsAreIndependent()
{
    auto samples = smallRange();
    assert(!read(samples).field(RangeFrameChannel::Intensity));
    assert(!rangeFrameHasChannel(*publishedRange(samples), RangeFrameChannel::Intensity));
    samples.intensityValues = {0.0F, 1.0F, 2.0F, 3.0F, 4.0F, 65535.0F};
    samples.intensityValidMask = {0U, 1U, 1U, 1U, 1U, 1U};
    assert(rangeFrameHasChannel(*publishedRange(samples), RangeFrameChannel::Intensity));
    const auto range = read(samples);
    assert(range.value(RangeFrameChannel::Intensity, 2, 1, kMillimeter) == 65535.0);
    assert(!range.value(RangeFrameChannel::Intensity, 0, 0, kMillimeter));
    // The mask of the height does not decide about another field.
    assert(range.value(RangeFrameChannel::Intensity, 1, 0, kMillimeter) == 1.0);
}

/** Integers and doubles of the producer, with a calibration and a value for "no sample". */
void samplesKeepTheirType()
{
    GraphicsFrameBuilder builder;
    const auto target = builder.addRange("range", 2, 2);
    target->lengthUnit = kMillimeter;
    target->z.scale = 0.25;
    target->z.offset = -1.0;
    target->z.invalidValue = 65535.0;
    const auto z = target.addZ<std::uint16_t>();
    const auto x = target.addX<double>();
    const auto y = target.addY<std::int32_t>();
    target->y.scale = 0.5;
    for (int row = 0; row < 2; ++row)
        for (int column = 0; column < 2; ++column)
        {
            z.row(row)[column] = static_cast<std::uint16_t>(row == 1 && column == 1 ? 65535 : 100 + row * 2 + column);
            x.row(row)[column] = 1.0e6 + 1.0e-6 * column;
            y.row(row)[column] = -3 * row;
        }
    const auto frame = std::move(builder.publish()).value();
    const GraphicsRangeReader range(GraphicsRangeHandle(frame, frame.ranges().front()));
    assert(range && range.hasPhysicalXY());
    assert(range.position(1, 0).xyz() == (std::array<double, 3>{1.0e6 + 1.0e-6, 0.0, 24.25}));
    assert(range.position(0, 1).xyz() == (std::array<double, 3>{1.0e6, -1.5, 24.5}));
    assert(!range.position(1, 1) && !range.value(RangeFrameChannel::Range, 1, 1, kMillimeter));
    assert(range.field(RangeFrameChannel::Range).value(1, 1) == 65535.0);
    sameForLoops(range);
}

/** A frame keeps a Range whose samples GraphicsEngine cannot read, and the reader tells the reason. */
void unreadableSamplesAreReported()
{
    const std::array<std::uint8_t, 4> bytes{1U, 2U, 3U, 4U};
    GraphicsSampleComponentLayout layout;
    layout.extent = GraphicsSampleExtent{2U, 2U};
    layout.parts.emplace_back();
    layout.channels.emplace_back().role = GraphicsChannelRole::CoordinateC;
    GraphicsFrameBuilder builder;
    const auto source = builder.addSourceComponent("vendor", layout, {{bytes.data(), bytes.size()}});
    builder.addRange("range", 2, 2)->z.samples = source.channel(0U);
    const auto frame = std::move(builder.publish()).value();
    const GraphicsRangeReader range(GraphicsRangeHandle(frame, frame.ranges().front()));
    assert(!range && range.problem() != nullptr && !range.position(0, 0));
}

void missingFieldsAndEmptyReaders()
{
    const auto range = read(smallRange());
    int calls = 0;
    range.visit(RangeFrameChannel::Confidence, kMillimeter, [&](const auto& values) {
        ++calls;
        assert(std::isnan(values(0, 0)));
    });
    assert(calls == 1);

    const GraphicsRangeReader none{GraphicsRangeHandle()};
    assert(!none && none.problem() != nullptr && !none.position(0, 0));
    none.visit(RangeFrameChannel::Range, kMillimeter, [](const auto&) { assert(false); });
    none.visitPositions([](const auto&) { assert(false); });
}

void handlesKeepTheFrame()
{
    GraphicsRangeHandle handle;
    assert(!handle && !handle.isValid() && !GraphicsRangeReader(handle));
    handle = publishedRange(smallRange());
    assert(handle && handle.isValid() && handle.descriptor().id == "range");
    assert(GraphicsRangeReader(handle).value(RangeFrameChannel::Range, 2, 0, kMillimeter) == 3.0);

    const auto same = findGraphicsResource(handle.frame(), handle.frame().ranges(), "range");
    assert(same == handle && &*same == &*handle);
    assert(!findGraphicsResource(handle.frame(), handle.frame().ranges(), "other"));
    // The same samples in another frame are another resource.
    assert(publishedRange(smallRange()) != handle);

    handle.reset();
    assert(!handle && same.isValid());
    auto broken = smallRange();
    broken.width = 4;
    assert(!publishedRange(broken));
}
} // namespace

int main()
{
    handlesKeepTheFrame();
    positionsWithoutPhysicalCoordinatesAreColumnsAndRows();
    evenGridsHaveSteps();
    explicitCoordinatesCanBeMissing();
    numbersThatCannotBeDrawnHaveNoPosition();
    auxiliaryFieldsAreIndependent();
    samplesKeepTheirType();
    unreadableSamplesAreReported();
    missingFieldsAndEmptyReaders();
}
