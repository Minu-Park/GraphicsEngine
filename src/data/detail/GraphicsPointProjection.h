#pragma once

#include "data/GraphicsRangeGeometry.h"
#include "engine/GraphicsFrameInternals.h"

#include <array>
#include <optional>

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

struct ProjectionRasterRegions
{
    RangeFrame range;
    GraphicsWriteRegion<float> zValues;
    GraphicsWriteRegion<std::uint8_t> validMask;
};

#ifdef GRAPHICSENGINE_TEST_PROJECTION_CANCEL
// Compiled only into the isolated cancellation test, never the SDK.
void testBeforeProjectionSeal(const std::atomic_bool* cancelled) noexcept;
#endif

[[nodiscard]] inline bool stopRequested(const std::atomic_bool* cancelled)
{
    return cancelled && cancelled->load(std::memory_order_relaxed);
}

[[nodiscard]] std::optional<ProjectionBounds> projectionBounds(const GraphicsSpan<float>& xyz);
[[nodiscard]] ProjectionEstimate estimateProjection(const ProjectionBounds& bounds, const ProjectionOptions& options);
[[nodiscard]] std::optional<ProjectionLayout> describeProjection(
    const GraphicsSpan<float>& xyz, const ProjectionOptions& options);
[[nodiscard]] GraphicsResult<ProjectionRasterRegions> projectionRaster(
    GraphicsFrameAssembler& builder, const ProjectionLayout& layout, double spacing, GraphicsLengthUnit unit);
}
