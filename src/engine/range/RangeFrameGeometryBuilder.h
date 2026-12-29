#pragma once

/**
 * @file RangeFrameGeometryBuilder.h
 * @brief Derives physical point-cloud and surface-mesh caches from RangeFrame.
 */

#include "data/GraphicsResourceHandle.h"
#include "engine/GraphicsFrameInternals.h"

#include <cstddef>
#include <atomic>
#include <vector>


class RangeFrameGeometryBuilder final
{
public:
    /**
     * @brief Builds a physical XYZ point cloud when `RangeFrame::canDerivePointCloud()`.
     *
     * @param context Owner of the samples of the frame that holds the cloud.
     * @param frame Source grid. Samples that have a `GraphicsRangeReader::position()`
     *        become points in row-major order.
     * @param includeColors Whether colors, Intensity, and Confidence are copied.
     * @param rowPointStarts Optional output: the first point index of each source row,
     *        with `height + 1` entries whose last entry is the point count. Cleared
     *        when no cloud is built.
     * @param cancelled Optional caller-owned stop flag, valid for this call.
     *        Cancellation returns `GraphicsFrameError::InvalidInput` and clears rowPointStarts.
     * @param includeScalarFields When false, RGB is still copied but the
     *        Intensity and Confidence point fields are not built. Use this for a
     *        consumer whose point view has no scalar-field channel (for example
     *        the Script ABI).
     */
    [[nodiscard]] static GraphicsResult<GraphicsPointCloudHandle> buildPointCloud(
        GraphicsFrameContext& context,
        const GraphicsRangeHandle& frame,
        bool includeColors = true,
        std::vector<std::size_t>* rowPointStarts = nullptr,
        const std::atomic<bool>* cancelled = nullptr,
        bool includeScalarFields = true);
    /** Builds a physical XYZ triangle mesh when `RangeFrame::canDerivePointCloud()`.
     * Its scalar fields are the calibrated Height and independent Intensity/Confidence.
     */
    [[nodiscard]] static GraphicsResult<GraphicsSurfaceHandle> buildSurfaceMesh(
        GraphicsFrameContext& context,
        const GraphicsRangeHandle& frame);
};
