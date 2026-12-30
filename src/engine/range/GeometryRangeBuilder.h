#pragma once

#include "GraphicsEngineExport.h"
#include "data/GraphicsPointReader.h"
#include "data/GraphicsResourceAssembly.h"
#include "data/detail/GraphicsFieldCopy.h"
#include "engine/GraphicsFrameInternals.h"

#include <array>
#include <atomic>
#include <optional>
#include <string>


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
    const GraphicsPointReader& points);
[[nodiscard]] GRAPHICSENGINE_EXPORT ProjectionEstimate estimateProjection(
    const ProjectionBounds& bounds, const ProjectionOptions& options);

/** Restores a complete, single-height, regular XY grid from the original vertices, with everything measured at them. */
[[nodiscard]] GRAPHICSENGINE_EXPORT GraphicsResult<GraphicsRestoredGrid> restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsPointCloudHandle& cloud);
[[nodiscard]] GRAPHICSENGINE_EXPORT GraphicsResult<GraphicsRestoredGrid> restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsSurfaceHandle& mesh);

/** Estimates dimensions without allocating the output raster. */
[[nodiscard]] GRAPHICSENGINE_EXPORT std::optional<ProjectionGrid> projectionGrid(
    const GraphicsPointReader& points, const ProjectionOptions& options);

/** Samples the first triangle hit or nearest-depth point per cell; leaves absent cells invalid. */
[[nodiscard]] GRAPHICSENGINE_EXPORT GraphicsResult<GraphicsHeightGrid> project(
    GraphicsFrameAssembler& builder, const GraphicsPointCloudHandle& cloud, const ProjectionOptions& options,
    const std::atomic_bool* cancelled = nullptr);
[[nodiscard]] GRAPHICSENGINE_EXPORT GraphicsResult<GraphicsHeightGrid> project(
    GraphicsFrameAssembler& builder, const GraphicsSurfaceHandle& mesh, const ProjectionOptions& options,
    const std::atomic_bool* cancelled = nullptr);

/** Appends a projected range in the source's group. Failed attempts preserve the frame. */
[[nodiscard]] GRAPHICSENGINE_EXPORT GraphicsResult<std::string> projectIntoFrame(
    GraphicsFrameContext& context, GraphicsFrame& frame, const std::string& sourceId,
    const ProjectionOptions& options, const std::atomic_bool* cancelled = nullptr);
}
