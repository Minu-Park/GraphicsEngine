#pragma once

#include "GraphicsRangeAssembly.h"
#include "GraphicsResourceHandle.h"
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
    GraphicsFrameAssembler& builder, const PointCloudData& cloud, const ProjectionOptions& options,
    const std::atomic_bool* cancelled = nullptr);

/**
 * Derives physical XYZ in row-major order using the RangeFrame calibration and
 * geometry mask. RGB follows the surviving points; invalid scalar observations
 * become NaN without removing geometry. All samples are reserved and sealed via
 * the caller's builder; there is no fallback allocator or source retention.
 *
 * @param rowPointStarts Optional prefix table of height + 1 entries, including
 *        the total point count as the last entry. Cleared on failure.
 * @param cancelled Optional stop flag, valid for the duration of the call.
 *        Cancellation returns InvalidInput without transferring output samples.
 *        Once observed, resetting the flag cannot resume this call.
 * @param includeScalarFields When false, only RGB is retained if includeColors.
 */
[[nodiscard]] GraphicsResult<PointCloudData> buildPointCloud(
    GraphicsFrameAssembler& builder,
    const GraphicsRangeHandle& frame,
    bool includeColors = true,
    std::vector<std::size_t>* rowPointStarts = nullptr,
    const std::atomic<bool>* cancelled = nullptr,
    bool includeScalarFields = true);

/** Derives a physical mesh, taking each complete triangle of a grid cell.
 *  Retains independent Intensity and Confidence as named point fields with
 *  their validity and measurement descriptors, in addition to calibrated Height.
 *  Shares the builder and calibration contract of buildPointCloud; grid-height
 *  display surfaces with pixel-only X/Y do not produce physical meshes here.
 */
[[nodiscard]] GraphicsResult<SurfaceMeshData> buildSurfaceMesh(
    GraphicsFrameAssembler& builder, const GraphicsRangeHandle& frame);

/** Restores a complete uniform XY grid with one finite height per location.
 *  Exact duplicate positions with the same height are accepted. Writes rows in
 *  ascending Y, then X, into the caller's builder and preserves coordinate units.
 */
[[nodiscard]] GraphicsResult<GraphicsHeightGrid> restoreGrid(
    GraphicsFrameAssembler& builder, const PointCloudData& cloud);

/** Also requires two triangles meeting on a diagonal in every grid cell. */
[[nodiscard]] GraphicsResult<GraphicsHeightGrid> restoreGrid(
    GraphicsFrameAssembler& builder, const SurfaceMeshData& mesh);
}
