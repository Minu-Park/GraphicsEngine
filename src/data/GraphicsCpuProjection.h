#pragma once

#include "data/GraphicsImageReader.h"

#include "GraphicsCpuProcessing.h"

#include <optional>

namespace GraphicsCpu {

struct ProjectionBin
{
    double position = 0.0;
    double mean = 0.0;
    std::uint64_t count = 0;
    std::uint64_t total = 0;
};

struct ProjectionAxis
{
    std::vector<ProjectionBin> bins;
    // Statistics over finite bin means, not over source pixels.
    SampleStatistics statistics;
};

struct RectangleProjection
{
    ProjectionAxis horizontal;
    ProjectionAxis vertical;
    std::uint64_t total = 0;
    std::uint64_t count = 0;
    // A single unavailable coordinate switches both axes to pixel positions.
    std::optional<GraphicsLengthUnit> coordinateUnit;
};

// Returns no result for an invalid source. An out-of-source ROI has no bins.
// Included pixels contribute to total even when their value is invalid.
// A bin without a valid value has a NaN mean. Pixel positions are local bin centers.
[[nodiscard]] GRAPHICSENGINECPU_EXPORT std::optional<RectangleProjection> projectRectangle(
    const GraphicsImageReader& image, const RectangleRoi& roi);

// Physical coordinates are independent of the selected field's own validity.
[[nodiscard]] GRAPHICSENGINECPU_EXPORT std::optional<RectangleProjection> projectRectangle(
    const GraphicsRangeReader& range, const RangeFrameChannel& field, GraphicsLengthUnit outputUnit,
    const RectangleRoi& roi);

} // namespace GraphicsCpu
