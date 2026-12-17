#ifdef NDEBUG
#undef NDEBUG
#endif

#include "WorkbenchFixtures.h"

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
    assert(range.physicalPointIsRenderable(crest));
    assert(std::abs(range.physicalXAt(crest, 27) - 5.75f) < 0.001f);
    assert(std::abs(range.physicalYAt(crest, 18) - 11.0f) < 0.001f);
    assert(std::abs(range.physicalZAt(crest) - 16.25f) < 0.001f);
    assert(!range.physicalPointIsRenderable(8 * 73 + 48) && range.physicalPointIsRenderable(8 * 73 + 47));

    const auto retainedZ = range.zValues;
    const auto retainedMask = range.validMask;
    frame = makeSyntheticFrame(FixtureKind::Range, 1).value();
    const auto& next = frame.ranges()[0].payload;
    assert(frame.metadata().frameIndex == 1 && next.zValues.data() != retainedZ.data());
    assert(retainedZ[crest] == 134.0f && next.zValues[crest] == 132.0f);
    assert(next.validMask.data() != retainedMask.data() && retainedMask[8 * 73 + 48] == 0U);
}

} // namespace

int main()
{
    imageRevisions();
    rangeRevisions();
    assert(makeSyntheticFrame(static_cast<FixtureKind>(255)).error() == GraphicsFrameError::InvalidInput);
}
