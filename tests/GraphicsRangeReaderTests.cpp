// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsRangeFixture.h"
#include "data/GraphicsRangeReader.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace
{
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
constexpr auto kMillimeter = GraphicsLengthUnit::Millimeter;

struct Producer
{
    graphics_frame_detail::GraphicsFrameAssembler builder{graphics_frame_detail::GraphicsFrameContext::local()};

    template <typename T>
    GraphicsSpan<T> put(std::vector<T> samples)
    {
        return builder.adopt(std::move(samples)).value();
    }

    /** Three columns and two rows; the second sample is masked and the last one is not finite. */
    RangeFrame range()
    {
        RangeFrame frame;
        frame.width = 3;
        frame.height = 2;
        frame.lengthUnit = kMillimeter;
        frame.zValues = put<float>({1.0F, 2.0F, 3.0F, 4.0F, 5.0F, kNaN});
        frame.validMask = put<std::uint8_t>({1U, 0U, 1U, 1U, 1U, 1U});
        return frame;
    }
};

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
    Producer producer;
    auto frame = producer.range();
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.zScale = 10.0;
    const GraphicsRangeReader range(publishedRange(frame));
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
    Producer producer;
    auto frame = producer.range();
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
    frame.xOffset = 100.0;
    frame.yOffset = 200.0;
    frame.xScale = 2.0;
    frame.yColumnStep = 1.0;
    frame.xRowStep = -1.0;
    frame.yScale = 3.0;
    const GraphicsRangeReader range(publishedRange(frame));
    assert(range.hasPhysicalXY() && range.hasEvenXY());
    assert(range.position(1, 1).xyz() == (std::array<double, 3>{101.0, 204.0, 5.0}));
    assert(same(range.physicalXY(1, 0, GraphicsLengthUnit::Micrometer), {102000.0, 201000.0}));
    assert(same(range.stepXY(2.0, -1.0, kMillimeter), {5.0, -1.0}));
    sameForLoops(range);
}

void explicitCoordinatesCanBeMissing()
{
    Producer producer;
    auto frame = producer.range();
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    frame.xValues = producer.put<float>({10.0F, 11.0F, 12.0F, kNaN, 14.0F, 15.0F});
    frame.yValues = producer.put<float>({20.0F, 21.0F, 22.0F, 23.0F, 24.0F, 25.0F});
    const GraphicsRangeReader range(publishedRange(frame));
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
    Producer producer;
    auto frame = producer.range();
    frame.zScale = 1.0e39;
    const GraphicsRangeReader range(publishedRange(frame));
    assert(*range.value(RangeFrameChannel::Range, 0, 0, kMillimeter) == 1.0e39);
    assert(!range.position(0, 0));
    sameForLoops(range);
}

void auxiliaryFieldsCanBeCodes()
{
    Producer producer;
    auto frame = producer.range();
    assert(!GraphicsRangeReader(publishedRange(frame)).field(RangeFrameChannel::Intensity));
    assert(!rangeFrameHasChannel(frame, RangeFrameChannel::Intensity));
    frame.intensityRaw = producer.put<std::uint16_t>({0U, 1U, 2U, 3U, 4U, 65535U});
    frame.intensityValidMask = producer.put<std::uint8_t>({0U, 1U, 1U, 1U, 1U, 1U});
    assert(rangeFrameHasChannel(frame, RangeFrameChannel::Intensity));
    const GraphicsRangeReader codes(publishedRange(frame));
    assert(codes.value(RangeFrameChannel::Intensity, 2, 1, kMillimeter) == 65535.0);
    assert(!codes.value(RangeFrameChannel::Intensity, 0, 0, kMillimeter));
    // The mask of the height does not decide about another field.
    assert(codes.value(RangeFrameChannel::Intensity, 1, 0, kMillimeter) == 1.0);
    // Numbers of the producer take precedence over its codes.
    frame.intensity = producer.put<float>({0.5F, 1.5F, 2.5F, 3.5F, 4.5F, 5.5F});
    const auto withNumbers = publishedRange(frame);
    assert(GraphicsRangeReader(withNumbers).value(RangeFrameChannel::Intensity, 1, 0, kMillimeter) == 1.5);
}

void missingFieldsAndInvalidRanges()
{
    Producer producer;
    auto frame = producer.range();
    const auto handle = publishedRange(frame);
    const GraphicsRangeReader range(handle);
    int calls = 0;
    range.visit(RangeFrameChannel::Confidence, kMillimeter, [&](const auto& values) {
        ++calls;
        assert(std::isnan(values(0, 0)));
    });
    assert(calls == 1);

    frame.width = 4;
    const GraphicsRangeReader invalid(publishedRange(frame));
    assert(!invalid && invalid.problem() != nullptr && !invalid.position(0, 0));
    invalid.visit(RangeFrameChannel::Range, kMillimeter, [](const auto&) { assert(false); });
    invalid.visitPositions([](const auto&) { assert(false); });
}

void handlesKeepTheFrame()
{
    GraphicsRangeHandle handle;
    assert(!handle && !handle.isValid() && !GraphicsRangeReader(handle));
    {
        Producer producer;
        handle = publishedRange(producer.range());
    }
    assert(handle && handle.isValid() && handle.descriptor().id == "range");
    assert(GraphicsRangeReader(handle).value(RangeFrameChannel::Range, 2, 0, kMillimeter) == 3.0);

    const auto same = findGraphicsRange(handle.frame(), "range");
    assert(same == handle && &*same == &*handle);
    assert(!findGraphicsRange(handle.frame(), "other"));
    // A copy of the samples in another frame is another resource.
    assert(publishedRange(*handle) != handle);

    handle.reset();
    assert(!handle && same.isValid());
    Producer producer;
    auto broken = producer.range();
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
    auxiliaryFieldsCanBeCodes();
    missingFieldsAndInvalidRanges();
}
