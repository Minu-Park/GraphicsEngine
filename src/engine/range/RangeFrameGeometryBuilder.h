#pragma once

/**
 * @file RangeFrameGeometryBuilder.h
 * @brief Derives physical point-cloud and surface-mesh caches from RangeFrame.
 */

#include "graphics/data/GraphicsData.h"

#include <optional>

class RangeFrameGeometryBuilder final
{
public:
    /** Builds a physical XYZ point cloud when `RangeFrame::canDerivePointCloud()`. */
    [[nodiscard]] static PointCloudData buildPointCloud(
        const RangeFrame& frame,
        bool includeColors = true);
    /** Builds a physical XYZ triangle mesh when `RangeFrame::canDerivePointCloud()`. */
    [[nodiscard]] static std::optional<SurfaceMeshData> buildSurfaceMesh(const RangeFrame& frame);
};
