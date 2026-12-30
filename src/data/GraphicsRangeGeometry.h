#pragma once

#include "GraphicsResourceAssembly.h"
#include "GraphicsResourceHandle.h"
#include "data/detail/GraphicsFieldCopy.h"
#include "engine/GraphicsFrameInternals.h"

#include <atomic>
#include <cstddef>
#include <vector>


namespace GraphicsRangeGeometry
{
/** Whether the source is a complete grid of Cartesian coordinates in millimetres, according to its SFNC attributes. */
[[nodiscard]] bool canDeriveCartesianAbcView(const GraphicsSampleComponentResource& source) noexcept;
/** Adds a Range that refers to the coordinates of such a source. */
[[nodiscard]] GraphicsResult<GraphicsFrame> deriveCartesianAbcView(
    GraphicsFrameContext& context, const GraphicsFrame& frame, std::string_view sourceId, std::string_view rangeId);

enum class ProjectionPlane { XY, XZ, YZ };
enum class ProjectionSide { Positive, Negative };

struct ProjectionOptions
{
    static constexpr std::size_t maximumSamples = 2'000'000;
    ProjectionPlane plane = ProjectionPlane::XY;
    ProjectionSide side = ProjectionSide::Positive;
    double spacing = 1.0;
};

/** Projects finite XYZ onto the chosen coordinate plane in the cloud's unit.
 *  Points round to their nearest grid cell. The selected side keeps the
 *  greatest or least depth; ties retain the first point. Empty cells are NaN.
 *  Refuses malformed/nonfinite XYZ, invalid options
 *  or grids larger than maximumSamples. A cancellation observed by the final
 *  pre-seal check returns InvalidInput without transferring the output samples.
 *  Depth is written directly into the caller's reservation.
 */
[[nodiscard]] GraphicsResult<GraphicsHeightGrid> project(
    GraphicsFrameAssembler& builder, const GraphicsPointCloudHandle& cloud, const ProjectionOptions& options,
    const std::atomic_bool* cancelled = nullptr);

/**
 * Derives a frame with one point cloud: physical XYZ in row-major order using the RangeFrame calibration and geometry
 * mask. Colors follow the surviving points. So do the other fields, with their stored type, calibration, invalid value
 * and validity; an invalid value does not remove a point. The samples belong to @p context; there is no fallback
 * allocator or source retention.
 *
 * @param rowPointStarts Optional prefix table of height + 1 entries, including
 *        the total point count as the last entry. Cleared on failure.
 * @param cancelled Optional stop flag, valid for the duration of the call.
 *        Cancellation returns InvalidInput without a frame.
 *        Once observed, resetting the flag cannot resume this call.
 * @param includeScalarFields When false, only colors are retained if includeColors.
 */
[[nodiscard]] GraphicsResult<GraphicsPointCloudHandle> buildPointCloud(
    GraphicsFrameContext& context,
    const GraphicsRangeHandle& frame,
    bool includeColors = true,
    std::vector<std::size_t>* rowPointStarts = nullptr,
    const std::atomic<bool>* cancelled = nullptr,
    bool includeScalarFields = true);

/** Derives a frame with one physical mesh, taking each complete triangle of a grid cell.
 *  Its first scalar field is the Height; independent Intensity and Confidence follow with
 *  their validity and measurement descriptors.
 *  Shares the calibration contract of buildPointCloud; grid-height
 *  display surfaces with pixel-only X/Y do not produce physical meshes here.
 */
[[nodiscard]] GraphicsResult<GraphicsSurfaceHandle> buildSurfaceMesh(
    GraphicsFrameContext& context, const GraphicsRangeHandle& frame);

/** Restores a complete regular XY grid with one finite height per location.
 *  Exact duplicate positions with the same height are accepted. Writes rows in
 *  ascending Y, then X, into the caller's builder and preserves coordinate units.
 *
 *  The Range has the stored numbers of the points: Z, the color and every scalar field with its type, calibration and
 *  validity. X/Y are uniform if that gives the original coordinates apart from the rounding of their type, and explicit
 *  otherwise. "Intensity" and "Confidence" become the fields of the Range with these names. Only a "Height" that aliases
 *  the same Z measurement without an independent descriptor is left out, and so is a field with different values at one
 *  location. An incomplete integer color can be copied when a nonempty measured prefix remains in grid order; otherwise
 *  restoration is refused, since a color has no separate validity field.
 */
[[nodiscard]] GraphicsResult<GraphicsRestoredGrid> restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsPointCloudHandle& cloud);

/** Also requires two triangles meeting on a diagonal in every grid cell. */
[[nodiscard]] GraphicsResult<GraphicsRestoredGrid> restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsSurfaceHandle& mesh);
}
