#pragma once

/** @file RangeSurfaceGeometry.h
 * @brief CPU-only organized Surface preparation; creates no VTK objects.
 */
#include "graphics/data/GraphicsData.h"
#include <vtkType.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

/** Immutable after publication; shared between the worker cache and GUI binding. */
struct RangeSurfaceTopology
{
    template <class Index> struct Cells { std::vector<Index> offsets, connectivity; };
    int width = 0, height = 0;
    bool explicitCoordinates = false;
    std::vector<std::uint8_t> renderable;
    std::vector<vtkIdType> pointIds;
    std::vector<std::size_t> validIndices;
    std::variant<Cells<vtkTypeInt32>, Cells<vtkTypeInt64>> cells;
};

/** Owns arrays bound read-only by the GUI renderer; the source remains untouched. */
struct RangeSurfaceGeometry
{
    struct Range { bool valid = false; double minimum = 0, maximum = 1; };
    std::shared_ptr<RangeSurfaceTopology> topology;
    std::vector<float> xyz, heights, intensity, confidence;
    std::vector<std::uint8_t> rgb;
    Range heightRange, intensityRange, confidenceRange;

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
