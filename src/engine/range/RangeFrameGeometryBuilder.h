#pragma once

/**
 * @file RangeFrameGeometryBuilder.h
 * @brief Derives physical point-cloud and surface-mesh caches from RangeFrame.
 */

#include "graphics/data/GraphicsData.h"

#include <cstddef>
#include <optional>
#include <vector>

class RangeFrameGeometryBuilder final
{
public:
    /**
     * @brief Builds a physical XYZ point cloud when `RangeFrame::canDerivePointCloud()`.
     *
     * @param frame Source grid. Samples that pass `RangeFrame::physicalPointIsRenderable()`
     *        become points in row-major order.
     * @param includeColors Whether RGB, Intensity, and Confidence are copied.
     * @param rowPointStarts Optional output: the first point index of each source row,
     *        with `height + 1` entries whose last entry is the point count. Cleared
     *        when no cloud is built.
     */
    [[nodiscard]] static PointCloudData buildPointCloud(
        const RangeFrame& frame,
        bool includeColors = true,
        std::vector<std::size_t>* rowPointStarts = nullptr);
    /** Builds a physical XYZ triangle mesh when `RangeFrame::canDerivePointCloud()`. */
    [[nodiscard]] static std::optional<SurfaceMeshData> buildSurfaceMesh(const RangeFrame& frame);
};
