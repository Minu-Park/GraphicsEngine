#pragma once

#include "data/GraphicsPointReader.h"
#include "data/GraphicsRangeGeometry.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

// Internal projection policy shared by the CPU point raster and the Viewer
// mesh-ray adapter. None of these layout types is installed.
namespace GraphicsRangeGeometry::detail
{
struct ProjectionGrid
{
    int width;
    int height;
};

struct ProjectionBounds
{
    std::array<double, 3> low;
    std::array<double, 3> high;
};

struct ProjectionEstimate
{
    double width = 0.0;
    double height = 0.0;

    [[nodiscard]] bool fitsLimit() const noexcept
    {
        return width >= 1 && height >= 1 && width * height <= ProjectionOptions::maximumSamples;
    }
};

struct ProjectionLayout
{
    ProjectionGrid grid;
    std::array<std::size_t, 3> axes;
    std::array<double, 3> low;
    std::array<double, 3> high;
};

/** Heights in the cells of a projection. `Height` is `double` for coordinates that `float` would round. */
template <typename Height>
struct ProjectionRaster
{
    /** NaN where nothing was projected yet. */
    GraphicsWriteRegion<Height> heights;

    [[nodiscard]] static GraphicsResult<ProjectionRaster> reserve(GraphicsFrameAssembler& builder, const RangeFrame& range)
    {
        const auto count = static_cast<std::size_t>(range.width) * static_cast<std::size_t>(range.height);
        auto reserved = builder.reserve<Height>(count);
        if (!reserved) return reserved.error();
        std::fill_n(reserved.value().data(), count, std::numeric_limits<Height>::quiet_NaN());
        return ProjectionRaster{std::move(reserved).value()};
    }

    /** Keeps a finite height if it is the first one of its cell, or nearer to the chosen side than the present one. */
    void add(const std::size_t index, const Height height, const bool positive) const noexcept
    {
        Height& present = heights[index];
        if (std::isnan(present) || (positive ? height > present : height < present)) present = height;
    }
};

#ifdef GRAPHICSENGINE_TEST_PROJECTION_CANCEL
// Compiled only into the isolated cancellation test, never the SDK.
void testBeforeProjectionSeal(const std::atomic_bool* cancelled) noexcept;
#endif

[[nodiscard]] inline bool stopRequested(const std::atomic_bool* cancelled)
{
    return cancelled && cancelled->load(std::memory_order_relaxed);
}

/** Nothing unless every point is valid. */
[[nodiscard]] std::optional<ProjectionBounds> projectionBounds(const GraphicsPointReader& points);
[[nodiscard]] ProjectionEstimate estimateProjection(const ProjectionBounds& bounds, const ProjectionOptions& options);
[[nodiscard]] std::optional<ProjectionLayout> describeProjection(
    const GraphicsPointReader& points, const ProjectionOptions& options);
/** Everything about the projected Range except its heights. */
[[nodiscard]] RangeFrame projectionRange(const ProjectionLayout& layout, double spacing, GraphicsLengthUnit unit);
}
