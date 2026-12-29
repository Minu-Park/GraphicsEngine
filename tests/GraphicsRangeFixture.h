#pragma once

#include "data/GraphicsResourceHandle.h"
#include "engine/GraphicsFrameInternals.h"

#include <utility>

/** A Range as the only resource of a published frame; empty if a frame cannot hold it. */
[[nodiscard]] inline GraphicsRangeHandle publishedRange(RangeFrame range)
{
    using namespace graphics_frame_detail;
    GraphicsFrameAssembler assembler(GraphicsFrameContext::local());
    assembler.addRange("range", std::move(range));
    const auto frame = std::move(assembler).publish();
    return frame ? GraphicsRangeHandle(frame.value(), frame.value().ranges().front()) : GraphicsRangeHandle();
}
