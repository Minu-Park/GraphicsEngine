#ifdef NDEBUG
#undef NDEBUG
#endif

#include "WorkbenchFixtures.h"

#include "data/GraphicsRangeReader.h"

#include <cassert>
#include <cmath>
#include <utility>

using ge::workbench::FixtureKind;
using ge::workbench::makeSyntheticFrame;

namespace {

void imageRevisions()
{
    auto frame = makeSyntheticFrame(FixtureKind::Image, 0).value();
    assert(frame.isValid() && frame.images().size() == 1 && frame.ranges().empty());
    assert(frame.metadata().frameIndex == 0 && frame.metadata().frameId == "synthetic-image");
    assert(frame.images()[0].descriptor.id == "synthetic-image");
    const auto& image = frame.images()[0].payload;
    assert(image.isValid() && image.pixelFormat == GraphicsImagePixelFormat::Mono8);
    assert(image.width == 161 && image.height == 97 && image.stride == 168 && image.bitsPerPixel == 8);
    const auto retained = image.pixels;
    assert(retained.size() == 168 * 97 && retained[0] == 24 && retained[161] == 0xcd);
    assert(retained[11 * 168 + 15] == 238 && retained[27 * 168 + 15] != 238);
    assert(retained[96 * 168 + 160] == 136);

    frame = makeSyntheticFrame(FixtureKind::Image, 1).value();
    const auto& next = frame.images()[0].payload;
    assert(frame.metadata().frameIndex == 1 && next.frameSequence == 1);
    assert(next.pixels.data() != retained.data());
    assert(next.pixels[0] == 28 && retained[0] == 24);
    assert(next.pixels[11 * 168 + 15] != 238 && retained[11 * 168 + 15] == 238);
}

void rangeRevisions()
{
    auto frame = makeSyntheticFrame(FixtureKind::Range, 0).value();
    assert(frame.isValid() && frame.ranges().size() == 1 && frame.images().empty());
    assert(frame.metadata().frameIndex == 0 && frame.metadata().frameId == "synthetic-range");
    assert(frame.ranges()[0].descriptor.id == "synthetic-range");
    const auto& range = frame.ranges()[0].payload;
    assert(range.isValid() && range.width == 73 && range.height == 49);
    assert(range.lengthUnit == GraphicsLengthUnit::Micrometer);
    assert(range.xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical);
    constexpr std::size_t crest = 18 * 73 + 27;
    const GraphicsRangeHandle firstHandle(frame, frame.ranges()[0]);
    const GraphicsRangeReader firstReader(firstHandle);
    const GraphicsRangePosition position = firstReader.position(27, 18);
    assert(position);
    assert(std::abs(position.x - 5.75) < 0.001);
    assert(std::abs(position.y - 11.0) < 0.001);
    assert(std::abs(position.height - 16.25) < 0.001);
    assert(!firstReader.position(48, 8) && firstReader.position(47, 8));

    const auto retainedZ = firstReader.field(RangeFrameChannel::Range).samples().view<float>().value();
    const auto retainedMask = frame.read(range.z.validity).view<std::uint8_t>().value();
    frame = makeSyntheticFrame(FixtureKind::Range, 1).value();
    const auto& next = frame.ranges()[0].payload;
    const GraphicsRangeReader nextReader(GraphicsRangeHandle(frame, frame.ranges()[0]));
    const auto nextZ = nextReader.field(RangeFrameChannel::Range).samples().view<float>().value();
    const auto nextMask = frame.read(next.z.validity).view<std::uint8_t>().value();
    assert(frame.metadata().frameIndex == 1 && nextZ.data != retainedZ.data);
    assert(retainedZ.data[crest] == 134.0f && nextZ.data[crest] == 132.0f);
    assert(nextMask.data != retainedMask.data && retainedMask.data[8 * 73 + 48] == 0U);
}

} // namespace

int main()
{
    imageRevisions();
    rangeRevisions();
    assert(makeSyntheticFrame(static_cast<FixtureKind>(255)).error() == GraphicsFrameError::InvalidInput);
}
