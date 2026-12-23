#pragma once

#include "data/GraphicsRenderSource.h"
#include "engine/GraphicsFrameInternals.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace ge::workbench {

enum class FixtureKind { Image, Range };

inline constexpr std::size_t kWorkbenchFrameBudget = 32U * 1024U * 1024U;
inline constexpr char kImageResourceId[] = "synthetic-image";
inline constexpr char kRangeResourceId[] = "synthetic-range";
inline constexpr char kCompositeFrameId[] = "synthetic-composite";

[[nodiscard]] const char* fixtureSourceId(FixtureKind kind) noexcept;

// Each call publishes independent immutable backing; revision is an explicit
// knob for replay, not an input source or view-generation authority.
[[nodiscard]] GraphicsResult<GraphicsFrame> makeSyntheticFrame(FixtureKind kind, std::uint64_t revision = 0,
    GraphicsFrameContext& context = GraphicsFrameContext::local());

[[nodiscard]] bool isFixtureFrame(FixtureKind kind, const GraphicsFrame& frame) noexcept;

// Packet identity comes from the same source registry and the frame's own
// sequence in both consumers. The caller supplies the presentation generation.
[[nodiscard]] std::optional<GraphicsRenderSource> makeFixtureRenderSource(FixtureKind kind,
    std::uint64_t generation, GraphicsFrame frame);

} // namespace ge::workbench
