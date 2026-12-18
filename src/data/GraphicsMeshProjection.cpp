#include "data/GraphicsMeshProjection.h"

#include "data/detail/GraphicsPointProjection.h"
#include "engine/GraphicsFrameBuilder.h"

#include <vtkCellArray.h>
#include <vtkGenericCell.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkStaticCellLocator.h>

#include <algorithm>
#include <utility>

using GraphicsRangeGeometry::detail::stopRequested;

GraphicsResult<RangeFrame> GraphicsMeshProjection::project(
    GraphicsFrameBuilder& builder, const SurfaceMeshData& mesh,
    const GraphicsRangeGeometry::ProjectionOptions& options, const std::atomic_bool* cancelled)
{
    if (stopRequested(cancelled) || !mesh.isValid()) return GraphicsFrameError::InvalidInput;
    const auto layout = GraphicsRangeGeometry::detail::describeProjection(mesh.xyz, options);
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
    if (options.side == GraphicsRangeGeometry::ProjectionSide::Negative) std::swap(start[depth], end[depth]);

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
#ifdef GRAPHICSENGINE_TEST_PROJECTION_CANCEL
    GraphicsRangeGeometry::detail::testBeforeProjectionSeal(cancelled);
#endif
    if (!any || stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
    range.zValues = builder.seal(std::move(raster.zValues));
    range.validMask = builder.seal(std::move(raster.validMask));
    return range;
}
