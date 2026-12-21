#pragma once

/** @file RangeSurfaceGeometry.h
 * @brief VTK's index/storage policy for the renderer-neutral CPU surface builder.
 */
#include "data/detail/GraphicsRangeSurfaceStorage.h"
#include "graphics/data/GraphicsData.h"

#include <vtkType.h>

#include <atomic>
#include <optional>

struct RangeSurfaceTopology
    : GraphicsRangeGeometry::detail::RangeSurfaceTopologyStorage<vtkIdType, vtkTypeInt32, vtkTypeInt64>
{};

struct RangeSurfaceGeometry
    : GraphicsRangeGeometry::detail::RangeSurfaceGeometryStorage<RangeSurfaceTopology>
{
    /** Builds exact row-major geometry, sharing unchanged topology and reusable buffers.
     * Cancellation returns no output. Caller must not mutate a published topology.
     * All OpenMP work belongs to this call; the engine dispatches one derived job.
     */
    [[nodiscard]] static std::optional<RangeSurfaceGeometry> build(
        const RangeFrame& frame, std::shared_ptr<RangeSurfaceTopology> previous = {},
        const std::atomic<bool>* cancelled = nullptr);
    /** Reuses private arrays only; the caller must have exclusive access. */
    [[nodiscard]] static std::optional<RangeSurfaceGeometry> build(
        const RangeFrame& frame, std::shared_ptr<RangeSurfaceTopology> previous,
        const std::atomic<bool>* cancelled, RangeSurfaceGeometry reuse);
};
