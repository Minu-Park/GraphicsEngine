#pragma once

#include "GraphicsCpuProcessing.h"

#include <optional>
#include <vector>

namespace GraphicsCpu {

struct PixelLine { int x1 = 0, y1 = 0, x2 = 0, y2 = 0; };
struct PhysicalLine { double x1, y1, x2, y2; };

struct RangeLineProfile
{
    PixelLine line;
    // With no distanceUnit the axis is in source pixels, and endpoints are absent.
    std::optional<GraphicsLengthUnit> distanceUnit;
    std::optional<PhysicalLine> endpoints;
    std::vector<double> distance;
    std::vector<double> values;
    SampleStatistics statistics;
};

// Walks the rounded source-pixel path in endpoint order, retaining invalid
// values as NaN. A coincident request selects the source center row; clamping
// can also collapse the sampling path without changing the reported endpoints.
// The whole axis falls back to pixels if any sampled physical XY is missing.
// The selected range field uses outputUnit; auxiliary fields remain native.
// Invalid source layout returns no result. The source is borrowed for the
// call and never copied or retained.
[[nodiscard]] GRAPHICSENGINECPU_EXPORT std::optional<RangeLineProfile> profileRangeLine(
    const RangeFrame& frame, RangeFrameChannel channel, GraphicsLengthUnit outputUnit, PixelLine requested);

} // namespace GraphicsCpu
