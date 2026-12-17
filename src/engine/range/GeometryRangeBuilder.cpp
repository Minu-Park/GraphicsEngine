#include "GeometryRangeBuilder.h"

#include "data/GraphicsRangeGeometry.h"
#include "engine/GraphicsFrameBuilder.h"

#include <vtkCellArray.h>
#include <vtkGenericCell.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkStaticCellLocator.h>

#include <QUuid>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace
{
using GeometryRangeBuilder::Plane;
using GeometryRangeBuilder::ProjectionOptions;
using GeometryRangeBuilder::Side;

struct ProjectionLayout
{
    GeometryRangeBuilder::ProjectionGrid grid;
    std::array<std::size_t, 3> axes{};
    std::array<double, 3> low{};
    std::array<double, 3> high{};
};

std::optional<std::array<std::size_t, 3>> projectionAxes(const Plane plane)
{
    switch (plane)
    {
    case Plane::XY: return std::array<std::size_t, 3>{0, 1, 2};
    case Plane::XZ: return std::array<std::size_t, 3>{0, 2, 1};
    case Plane::YZ: return std::array<std::size_t, 3>{1, 2, 0};
    }
    return std::nullopt;
}

bool stopRequested(const std::atomic_bool* cancelled)
{
    return cancelled && cancelled->load(std::memory_order_relaxed);
}

std::optional<ProjectionLayout> describeProjection(const GraphicsSpan<float>& xyz,
                                                   const ProjectionOptions& options)
{
    const auto axes = projectionAxes(options.plane);
    const auto bounds = GeometryRangeBuilder::projectionBounds(xyz);
    if (!axes || !bounds) return std::nullopt;
    const auto estimate = GeometryRangeBuilder::estimateProjection(*bounds, options);
    if (!estimate.fitsLimit()) return std::nullopt;
    return ProjectionLayout{{static_cast<int>(estimate.width), static_cast<int>(estimate.height)},
                            *axes, bounds->low, bounds->high};
}

struct ProjectionRasterRegions
{
    RangeFrame range;
    GraphicsWriteRegion<float> zValues;
    GraphicsWriteRegion<std::uint8_t> validMask;
};

GraphicsResult<ProjectionRasterRegions> projectionRaster(
    GraphicsFrameBuilder& builder,
    const ProjectionLayout& layout,
    const double spacing,
    const GraphicsLengthUnit unit)
{
    const auto count = static_cast<std::size_t>(layout.grid.width) * static_cast<std::size_t>(layout.grid.height);
    auto zRes = builder.reserve<float>(count);
    if (!zRes) return zRes.error();
    auto maskRes = builder.reserve<std::uint8_t>(count);
    if (!maskRes) return maskRes.error();

    ProjectionRasterRegions regions;
    regions.range.width = layout.grid.width;
    regions.range.height = layout.grid.height;
    regions.range.lengthUnit = unit;
    regions.range.xOffset = layout.low[layout.axes[0]];
    regions.range.yOffset = layout.low[layout.axes[1]];
    regions.range.xScale = regions.range.yScale = spacing;
    regions.zValues = std::move(zRes).value();
    regions.validMask = std::move(maskRes).value();
    std::fill_n(regions.zValues.data(), count, std::numeric_limits<float>::quiet_NaN());
    std::fill_n(regions.validMask.data(), count, std::uint8_t{0});
    return regions;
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
    const auto layout = describeProjection(xyz, options);
    if (!layout) return std::nullopt;
    return layout->grid;
}

std::optional<GeometryRangeBuilder::ProjectionBounds> GeometryRangeBuilder::projectionBounds(
    const GraphicsSpan<float>& xyz)
{
    if (xyz.empty() || xyz.size() % 3 != 0) return std::nullopt;
    ProjectionBounds bounds;
    bounds.low.fill(std::numeric_limits<double>::infinity());
    bounds.high.fill(-std::numeric_limits<double>::infinity());
    for (std::size_t index = 0; index < xyz.size(); ++index)
    {
        const double value = xyz[index];
        if (!std::isfinite(value)) return std::nullopt;
        const auto axis = index % 3;
        bounds.low[axis] = std::min(bounds.low[axis], value);
        bounds.high[axis] = std::max(bounds.high[axis], value);
    }
    return bounds;
}

GeometryRangeBuilder::ProjectionEstimate GeometryRangeBuilder::estimateProjection(
    const ProjectionBounds& bounds, const ProjectionOptions& options)
{
    const auto axes = projectionAxes(options.plane);
    if (!axes || !std::isfinite(options.spacing) || options.spacing <= 0
        || (options.side != Side::Positive && options.side != Side::Negative)) return {};
    const auto count = [&](const std::size_t axis) {
        return std::ceil((bounds.high[axis] - bounds.low[axis]) / options.spacing) + 1.0;
    };
    return {count((*axes)[0]), count((*axes)[1])};
}

GraphicsResult<RangeFrame> GeometryRangeBuilder::project(
    GraphicsFrameBuilder& builder, const PointCloudData& cloud, const ProjectionOptions& options,
    const std::atomic_bool* cancelled)
{
    if (stopRequested(cancelled) || !cloud.isValid()) return GraphicsFrameError::InvalidInput;
    const auto layout = describeProjection(cloud.xyz, options);
    if (!layout || stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;

    auto rasterRes = projectionRaster(builder, *layout, options.spacing, cloud.coordinateUnit);
    if (!rasterRes) return rasterRes.error();
    auto raster = std::move(rasterRes).value();
    auto& range = raster.range;
    const auto [u, v, depth] = layout->axes;
    const bool positive = options.side == Side::Positive;
    for (std::size_t base = 0; base < cloud.xyz.size(); base += 3)
    {
        if (base % 12288 == 0 && stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
        const auto column = std::lround((cloud.xyz[base + u] - range.xOffset) / options.spacing);
        const auto row = std::lround((cloud.xyz[base + v] - range.yOffset) / options.spacing);
        const auto index = static_cast<std::size_t>(row) * range.width + column;
        const float z = cloud.xyz[base + depth];
        if (!raster.validMask[index] || (positive ? z > raster.zValues[index] : z < raster.zValues[index]))
        {
            raster.validMask[index] = 1;
            raster.zValues[index] = z;
        }
    }
    range.zValues = builder.seal(std::move(raster.zValues));
    range.validMask = builder.seal(std::move(raster.validMask));
    return range;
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
    const auto layout = describeProjection(mesh.xyz, options);
    if (!layout || stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;

    auto rasterRes = projectionRaster(builder, *layout, options.spacing, mesh.coordinateUnit);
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
