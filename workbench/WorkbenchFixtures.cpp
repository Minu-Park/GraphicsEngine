#include "WorkbenchFixtures.h"

#include "data/GraphicsResourceAssembly.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace ge::workbench {
namespace {

GraphicsResult<GraphicsFrame> makeImage(std::uint64_t revision, GraphicsFrameContext& context)
{
    constexpr int width = 161, height = 97, stride = 168;
    const auto phase = static_cast<int>(revision % 8);
    GraphicsFrameAssembler builder(context);
    auto pixels = builder.reserve<std::uint8_t>(stride * height);
    if (!pixels) return pixels.error();

    for (int y = 0; y < height; ++y)
    {
        auto* row = pixels.value().data() + y * stride;
        for (int x = 0; x < width; ++x)
        {
            const bool marker = x >= 14 + 3 * phase && x < 50 + 3 * phase && y >= 10 && y < 38;
            const bool notch = x >= 14 + 3 * phase && x < 28 + 3 * phase && y >= 26;
            row[x] = static_cast<std::uint8_t>(marker && !notch ? 238 : 24 + x / 2 + y / 3 + phase * 4);
        }
        std::fill(row + width, row + stride, 0xcd);
    }

    GraphicsImage image;
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    image.bitsPerPixel = 8;
    image.frameSequence = revision;
    image.pixels = builder.seal(std::move(pixels).value());
    builder.metadata() = {"Synthetic workbench", "workbench", kImageResourceId, revision};
    builder.addImage(kImageResourceId, std::move(image), "Padded Mono8");
    return std::move(builder).publish();
}

GraphicsResult<GraphicsFrame> makeRange(std::uint64_t revision, GraphicsFrameContext& context)
{
    constexpr int width = 73, height = 49, count = width * height;
    const auto phase = static_cast<int>(revision % 8);
    GraphicsFrameAssembler builder(context);
    auto z = builder.reserve<float>(count);
    if (!z) return z.error();
    auto mask = builder.reserve<std::uint8_t>(count);
    if (!mask) return mask.error();

    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            const auto i = y * width + x;
            const auto hill = (std::max)(0, 32 - std::abs(x - (27 + phase)) - 2 * std::abs(y - 18));
            z.value().data()[i] = static_cast<float>(20 + x / 3 + y / 2 + 3 * hill + phase);
            mask.value().data()[i] = x >= 48 && x < 56 && y >= 8 && y < 14 ? 0 : 1;
        }
    }

    RangeFrame range;
    range.width = width;
    range.height = height;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xScale = 250.0;
    range.yScale = 500.0;
    range.z.scale = 125.0;
    range.z.offset = -500.0;
    range.xOffset = -1000.0;
    range.yOffset = 2000.0;
    GraphicsResourceSamples samples(builder, kRangeResourceId, {}, width, height);
    samples.add(builder.seal(std::move(z).value()), GraphicsChannelRole::CoordinateC, range.z.samples);
    samples.add(builder.seal(std::move(mask).value()), GraphicsChannelRole::Validity, range.z.validity);
    builder.metadata() = {"Synthetic workbench", "workbench", kRangeResourceId, revision};
    builder.addRange(kRangeResourceId, std::move(range), "Calibrated height map");
    return std::move(builder).publish();
}

} // namespace

const char* fixtureSourceId(FixtureKind kind) noexcept
{
    switch (kind) {
    case FixtureKind::Image: return "image";
    case FixtureKind::Range: return "range";
    }
    return "";
}

GraphicsResult<GraphicsFrame> makeSyntheticFrame(FixtureKind kind, std::uint64_t revision,
                                                 GraphicsFrameContext& context)
{
    switch (kind)
    {
    case FixtureKind::Image: return makeImage(revision, context);
    case FixtureKind::Range: return makeRange(revision, context);
    }
    return GraphicsFrameError::InvalidInput;
}

bool isFixtureFrame(FixtureKind kind, const GraphicsFrame& frame) noexcept
{
    if (!frame.isValid()) return false;
    switch (kind) {
    case FixtureKind::Image:
        return frame.images().size() == 1 && frame.images().front().descriptor.id == kImageResourceId;
    case FixtureKind::Range:
        return frame.ranges().size() == 1 && frame.ranges().front().descriptor.id == kRangeResourceId;
    }
    return false;
}

std::optional<GraphicsRenderSource> makeFixtureRenderSource(FixtureKind kind,
    std::uint64_t generation, GraphicsFrame frame)
{
    if (!isFixtureFrame(kind, frame) || !frame.metadata().frameIndex) return std::nullopt;
    const std::uint64_t sequence = *frame.metadata().frameIndex;
    return GraphicsRenderSource::make(fixtureSourceId(kind), {generation, sequence}, std::move(frame));
}

} // namespace ge::workbench
