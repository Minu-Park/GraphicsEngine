#pragma once

#include "data/GraphicsRangeGeometry.h"

namespace GraphicsMeshProjection
{
/** Project indexed mesh faces on the regular, calibrated RangeGeometry grid.
 *
 * Uses VTK's static cell locator, including its tolerance (spacing * 1e-8)
 * and hit selection. No Qt, viewer, or point-splat fallback is involved.
 * Depth and validity use the caller's GraphicsFrameBuilder reservations;
 * missed cells are NaN/zero. No coverage returns InvalidInput. A cancellation
 * observed by the final pre-seal check returns the same error without
 * transferring output samples.
 * The mesh's coordinate unit is preserved and its backing is not retained.
 */
[[nodiscard]] GraphicsResult<RangeFrame> project(
    GraphicsFrameBuilder& builder, const SurfaceMeshData& mesh,
    const GraphicsRangeGeometry::ProjectionOptions& options,
    const std::atomic_bool* cancelled = nullptr);
}
