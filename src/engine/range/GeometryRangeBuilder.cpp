#include "GeometryRangeBuilder.h"

#include "data/GraphicsRangeGeometry.h"
#include "data/detail/GraphicsPointProjection.h"
#include "engine/GraphicsFrameBuilder.h"

#include <vtkCellArray.h>
#include <vtkGenericCell.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkStaticCellLocator.h>

#include <QUuid>

#include <algorithm>
#include <utility>

namespace
{
using GeometryRangeBuilder::ProjectionOptions;
using GeometryRangeBuilder::Side;
using GraphicsRangeGeometry::detail::stopRequested;

GraphicsRangeGeometry::ProjectionOptions pointProjectionOptions(const ProjectionOptions& options)
{
    using GeometryRangeBuilder::Plane;
    using GraphicsRangeGeometry::ProjectionPlane;
    using GraphicsRangeGeometry::ProjectionSide;
    static_assert(ProjectionOptions::maximumSamples == GraphicsRangeGeometry::ProjectionOptions::maximumSamples);
    static_assert(static_cast<int>(Plane::XY) == static_cast<int>(ProjectionPlane::XY));
    static_assert(static_cast<int>(Plane::XZ) == static_cast<int>(ProjectionPlane::XZ));
    static_assert(static_cast<int>(Plane::YZ) == static_cast<int>(ProjectionPlane::YZ));
    static_assert(static_cast<int>(Side::Positive) == static_cast<int>(ProjectionSide::Positive));
    static_assert(static_cast<int>(Side::Negative) == static_cast<int>(ProjectionSide::Negative));
    // Preserve out-of-range values for the common validation as well.
    return {static_cast<ProjectionPlane>(options.plane), static_cast<ProjectionSide>(options.side), options.spacing};
}

}

GraphicsResult<RangeFrame> GeometryRangeBuilder::restoreGrid(
    GraphicsFrameBuilder& builder, const PointCloudData& cloud)
{
    return GraphicsRangeGeometry::restoreGrid(builder, cloud);
}

GraphicsResult<RangeFrame> GeometryRangeBuilder::restoreGrid(
    GraphicsFrameBuilder& builder, const SurfaceMeshData& mesh)
{
    return GraphicsRangeGeometry::restoreGrid(builder, mesh);
}

std::optional<GeometryRangeBuilder::ProjectionGrid> GeometryRangeBuilder::projectionGrid(
    const GraphicsSpan<float>& xyz, const ProjectionOptions& options)
{
    const auto layout = GraphicsRangeGeometry::detail::describeProjection(xyz, pointProjectionOptions(options));
    if (!layout) return std::nullopt;
    return ProjectionGrid{layout->grid.width, layout->grid.height};
}

std::optional<GeometryRangeBuilder::ProjectionBounds> GeometryRangeBuilder::projectionBounds(
    const GraphicsSpan<float>& xyz)
{
    const auto bounds = GraphicsRangeGeometry::detail::projectionBounds(xyz);
    if (!bounds) return std::nullopt;
    return ProjectionBounds{bounds->low, bounds->high};
}

GeometryRangeBuilder::ProjectionEstimate GeometryRangeBuilder::estimateProjection(
    const ProjectionBounds& bounds, const ProjectionOptions& options)
{
    const auto estimate = GraphicsRangeGeometry::detail::estimateProjection(
        {bounds.low, bounds.high}, pointProjectionOptions(options));
    return {estimate.width, estimate.height};
}

GraphicsResult<RangeFrame> GeometryRangeBuilder::project(
    GraphicsFrameBuilder& builder, const PointCloudData& cloud, const ProjectionOptions& options,
    const std::atomic_bool* cancelled)
{
    return GraphicsRangeGeometry::project(builder, cloud, pointProjectionOptions(options), cancelled);
}

GraphicsResult<std::string> GeometryRangeBuilder::projectIntoFrame(
    GraphicsFrameContext& context, GraphicsFrame& frame, const std::string& sourceId,
    const ProjectionOptions& options, const std::atomic_bool* cancelled)
{
    GraphicsFrameBuilder builder(context);
    builder.revise(frame);
    const auto append = [&](auto& resource) -> GraphicsResult<std::string> {
        auto range = project(builder, resource.payload, options, cancelled);
        if (!range) return range.error();
        if (stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        auto group = resource.descriptor.groupId.empty() ? id : resource.descriptor.groupId;
        builder.addRange(id, std::move(range).value(), "Projected Range", group);
        resource.descriptor.groupId = std::move(group);
        auto published = std::move(builder).publish();
        if (!published) return published.error();
        frame = std::move(published).value();
        return id;
    };
    for (auto& resource : builder.content().surfaces)
        if (resource.descriptor.id == sourceId) return append(resource);
    for (auto& resource : builder.content().pointClouds)
        if (resource.descriptor.id == sourceId) return append(resource);
    return GraphicsFrameError::InvalidInput;
}

GraphicsResult<RangeFrame> GeometryRangeBuilder::project(
    GraphicsFrameBuilder& builder, const SurfaceMeshData& mesh, const ProjectionOptions& options,
    const std::atomic_bool* cancelled)
{
    if (stopRequested(cancelled) || !mesh.isValid()) return GraphicsFrameError::InvalidInput;
    const auto layout = GraphicsRangeGeometry::detail::describeProjection(mesh.xyz, pointProjectionOptions(options));
    if (!layout || stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;

    auto rasterRes = GraphicsRangeGeometry::detail::projectionRaster(builder, *layout, options.spacing, mesh.coordinateUnit);
    if (!rasterRes) return rasterRes.error();
    auto raster = std::move(rasterRes).value();
    auto& range = raster.range;

    vtkNew<vtkPoints> points;
    const auto pointCount = mesh.xyz.size() / 3;
    points->SetNumberOfPoints(static_cast<vtkIdType>(pointCount));
    for (std::size_t point = 0; point < pointCount; ++point)
    {
        if (point % 4096 == 0 && stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
        points->SetPoint(static_cast<vtkIdType>(point), mesh.xyz.data() + point * 3);
    }

    vtkNew<vtkCellArray> cells;
    cells->AllocateExact(static_cast<vtkIdType>(mesh.triangles.size() / 3),
                         static_cast<vtkIdType>(mesh.triangles.size()));
    for (std::size_t base = 0; base < mesh.triangles.size(); base += 3)
    {
        if (base % 12288 == 0 && stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
        const vtkIdType vertices[] = {mesh.triangles[base], mesh.triangles[base + 1], mesh.triangles[base + 2]};
        cells->InsertNextCell(3, vertices);
    }
    vtkNew<vtkPolyData> polyData;
    polyData->SetPoints(points);
    polyData->SetPolys(cells);
    vtkNew<vtkStaticCellLocator> locator;
    locator->SetDataSet(polyData);
    locator->BuildLocator();

    const auto [u, v, depth] = layout->axes;
    const auto margin = std::max(1.0, (layout->high[depth] - layout->low[depth]) * 0.001);
    double start[3]{}, end[3]{};
    start[depth] = layout->high[depth] + margin;
    end[depth] = layout->low[depth] - margin;
    if (options.side == Side::Negative) std::swap(start[depth], end[depth]);

    vtkNew<vtkGenericCell> cell;
    bool any = false;
    for (int row = 0; row < range.height; ++row)
    {
        if (stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
        start[v] = end[v] = range.yOffset + row * options.spacing;
        for (int column = 0; column < range.width; ++column)
        {
            start[u] = end[u] = range.xOffset + column * options.spacing;
            double distance{}, hit[3]{}, parametric[3]{};
            int subId{};
            vtkIdType cellId{};
            if (!locator->IntersectWithLine(start, end, options.spacing * 1.0e-8, distance,
                                           hit, parametric, subId, cellId, cell)) continue;
            const auto index = static_cast<std::size_t>(row) * range.width + column;
            raster.zValues[index] = static_cast<float>(hit[depth]);
            raster.validMask[index] = 1;
            any = true;
        }
    }
    if (!any) return GraphicsFrameError::InvalidInput;
    range.zValues = builder.seal(std::move(raster.zValues));
    range.validMask = builder.seal(std::move(raster.validMask));
    return range;
}
