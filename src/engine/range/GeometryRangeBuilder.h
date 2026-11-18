#pragma once

#include "GraphicsEngineExport.h"
#include "engine/GraphicsFrame.h"
#include "graphics/data/GraphicsData.h"

#include <atomic>
#include <optional>

namespace GeometryRangeBuilder
{
enum class Plane { XY, XZ, YZ };
enum class Side { Positive, Negative };

struct ProjectionOptions
{
    static constexpr std::size_t maximumSamples = 2'000'000;
    Plane plane = Plane::XY;
    Side side = Side::Positive;
    double spacing = 1.0;

    [[nodiscard]] bool operator==(const ProjectionOptions& other) const noexcept
    {
        return plane == other.plane && side == other.side && spacing == other.spacing;
    }
};

struct ProjectionGrid
{
    int width = 0;
    int height = 0;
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

[[nodiscard]] GRAPHICSENGINE_EXPORT std::optional<ProjectionBounds> projectionBounds(
    const GraphicsSampleBuffer<float>& xyz);
[[nodiscard]] GRAPHICSENGINE_EXPORT ProjectionEstimate estimateProjection(
    const ProjectionBounds& bounds, const ProjectionOptions& options);

/** Restores a complete, single-height, uniform XY grid from the original vertices. */
[[nodiscard]] std::optional<RangeFrame> restoreGrid(const PointCloudData& cloud);
[[nodiscard]] std::optional<RangeFrame> restoreGrid(const SurfaceMeshData& mesh);

/** Estimates dimensions without allocating the output raster. */
[[nodiscard]] GRAPHICSENGINE_EXPORT std::optional<ProjectionGrid> projectionGrid(
    const GraphicsSampleBuffer<float>& xyz, const ProjectionOptions& options);

/** Samples the first triangle hit or nearest-depth point per cell; leaves absent cells invalid. */
[[nodiscard]] GRAPHICSENGINE_EXPORT std::optional<RangeFrame> project(
    const PointCloudData& cloud, const ProjectionOptions& options, const std::atomic_bool* cancelled = nullptr);
[[nodiscard]] GRAPHICSENGINE_EXPORT std::optional<RangeFrame> project(
    const SurfaceMeshData& mesh, const ProjectionOptions& options, const std::atomic_bool* cancelled = nullptr);

/** Appends a projected range in the source's group. Failed attempts preserve the frame. */
[[nodiscard]] GRAPHICSENGINE_EXPORT std::optional<std::string> projectIntoFrame(
    GraphicsFrame& frame, const std::string& sourceId, const ProjectionOptions& options,
    const std::atomic_bool* cancelled = nullptr);
}
