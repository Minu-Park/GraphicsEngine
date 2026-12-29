#include "RangeFrameGeometryBuilder.h"

#include "data/GraphicsRangeGeometry.h"

GraphicsResult<PointCloudData> RangeFrameGeometryBuilder::buildPointCloud(
    GraphicsFrameAssembler& builder,
    const GraphicsRangeHandle& frame,
    const bool includeColors,
    std::vector<std::size_t>* const rowPointStarts,
    const std::atomic<bool>* const cancelled,
    const bool includeScalarFields)
{
    return GraphicsRangeGeometry::buildPointCloud(
        builder, frame, includeColors, rowPointStarts, cancelled, includeScalarFields);
}

GraphicsResult<SurfaceMeshData> RangeFrameGeometryBuilder::buildSurfaceMesh(
    GraphicsFrameAssembler& builder, const GraphicsRangeHandle& frame)
{
    return GraphicsRangeGeometry::buildSurfaceMesh(builder, frame);
}
