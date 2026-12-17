#pragma once

#include "engine/GraphicsFrame.h"

#include <cstdint>

namespace ge::workbench {

enum class FixtureKind { Image, Range };

// Each call publishes independent immutable backing; revision is an explicit
// knob for replay, not an input source or view-generation authority.
[[nodiscard]] GraphicsResult<GraphicsFrame> makeSyntheticFrame(FixtureKind kind, std::uint64_t revision = 0);

} // namespace ge::workbench
