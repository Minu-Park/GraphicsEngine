#include "RangeFrameGeometryBuilder.h"

#include "data/GraphicsRangeGeometry.h"

GraphicsResult<GraphicsPointCloudHandle> RangeFrameGeometryBuilder::buildPointCloud(
    GraphicsFrameContext& context,
    const GraphicsRangeHandle& frame,
    const bool includeColors,
    std::vector<std::size_t>* const rowPointStarts,
    const std::atomic<bool>* const cancelled,
    const bool includeScalarFields)
{
    return GraphicsRangeGeometry::buildPointCloud(
        context, frame, includeColors, rowPointStarts, cancelled, includeScalarFields);
}

GraphicsResult<GraphicsSurfaceHandle> RangeFrameGeometryBuilder::buildSurfaceMesh(
    GraphicsFrameContext& context, const GraphicsRangeHandle& frame)
{
    return GraphicsRangeGeometry::buildSurfaceMesh(context, frame);
}
