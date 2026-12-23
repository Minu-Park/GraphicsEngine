#pragma once

#include "data/GraphicsRangeGeometry.h"

namespace GraphicsMeshProjection
{
/** Project indexed mesh faces on the regular, calibrated RangeGeometry grid.
 *
 * Uses pure C++ 2D orthographic triangle rasterization with barycentric depth
 * interpolation and a Z-buffer (maximum depth for Positive, minimum depth for
 * Negative). No VTK, Qt, viewer, or point-splat fallback is involved.
 *
 * Deterministic boundary policy:
 * - Triangles are normalized to counter-clockwise winding in the (u, v) plane;
 *   degenerate triangles with zero projected area are skipped.
 * - Grid samples whose normalized barycentric coordinates satisfy
 *   w0, w1, w2 >= -1e-12 are included (inclusive boundary so outer vertices,
 *   edges, and shared interior edges are covered without holes).
 * - Samples outside this tolerance are excluded; depth updates are
 *   order-independent (max/min Z-buffer).
 *
 * Depth and validity use the caller's GraphicsFrameAssembler reservations;
 * missed cells are NaN/zero. No coverage (or non-finite coordinates / invalid
 * triangle indices) returns InvalidInput. A cancellation observed during
 * rasterization or by the final pre-seal check returns the same error without
 * transferring output samples.
 * The mesh's coordinate unit is preserved and its backing is not retained.
 */
[[nodiscard]] GraphicsResult<RangeFrame> project(
    GraphicsFrameAssembler& builder, const SurfaceMeshData& mesh,
    const GraphicsRangeGeometry::ProjectionOptions& options,
    const std::atomic_bool* cancelled = nullptr);
}
