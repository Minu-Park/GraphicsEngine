#pragma once

#include "WorkbenchFixtures.h"
#include "data/GraphicsCpuProcessing.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace ge::workbench {

// A new, bounded transform. Reuse the original accepted fixture when present.
// If the current output is a composite, rebuild its single source at the same
// sequence instead of recursively doubling the previous output.
[[nodiscard]] inline GraphicsResult<GraphicsFrame> composeSyntheticImage(
    const GraphicsFrame& current, GraphicsFrameContext& context)
{
    if (!current.isValid() || current.images().size() != 1
        || current.images().front().descriptor.id != kImageResourceId || !current.metadata().frameIndex)
        return GraphicsFrameError::InvalidInput;
    const std::uint64_t sequence = *current.metadata().frameIndex;
    if (sequence == (std::numeric_limits<std::uint64_t>::max)())
        return GraphicsFrameError::Capacity;

    GraphicsFrame left = current;
    if (current.metadata().frameId == kCompositeFrameId) {
        auto fixture = makeSyntheticFrame(FixtureKind::Image, sequence, context);
        if (!fixture) return fixture.error();
        left = std::move(fixture).value();
    } else if (current.metadata().frameId != kImageResourceId) {
        return GraphicsFrameError::InvalidInput;
    }
    auto right = makeSyntheticFrame(FixtureKind::Image, sequence + 1U, context);
    if (!right) return right.error();
    const auto& a = left.images().front().payload;
    const auto& b = right.value().images().front().payload;
    if (a.width > (std::numeric_limits<int>::max)() - b.width)
        return GraphicsFrameError::Capacity;

    auto image = GraphicsCpu::compose(context, a.width + b.width, (std::max)(a.height, b.height),
        a, {{0, 0, a.width, a.height}, 0, 0},
        b, {{0, 0, b.width, b.height}, a.width, 0});
    if (!image) return image.error();
    image.value().frameSequence = sequence + 1U;
    auto metadata = current.metadata();
    metadata.frameId = kCompositeFrameId;
    metadata.frameIndex = sequence + 1U;
    GraphicsFrameAssembler builder(context);
    builder.metadata() = metadata;
    builder.addImage(kImageResourceId, std::move(image).value(), "Image Composite");
    return std::move(builder).publish();
}

} // namespace ge::workbench
