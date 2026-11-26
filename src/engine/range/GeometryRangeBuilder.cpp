#include "GeometryRangeBuilder.h"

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
#include <iterator>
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

struct ProjectionRasterBuffers
{
    RangeFrame range;
    std::vector<float> zValues;
    std::vector<std::uint8_t> validMask;
};

ProjectionRasterBuffers projectionRaster(const ProjectionLayout& layout, const double spacing, const GraphicsLengthUnit unit)
{
    ProjectionRasterBuffers buffers;
    buffers.range.width = layout.grid.width;
    buffers.range.height = layout.grid.height;
    buffers.range.lengthUnit = unit;
    buffers.range.xOffset = layout.low[layout.axes[0]];
    buffers.range.yOffset = layout.low[layout.axes[1]];
    buffers.range.xScale = buffers.range.yScale = spacing;
    const auto count = static_cast<std::size_t>(buffers.range.width) * buffers.range.height;
    buffers.zValues.assign(count, std::numeric_limits<float>::quiet_NaN());
    buffers.validMask.assign(count, 0);
    return buffers;
}

struct GridAxis
{
    std::vector<float> coordinates;
    double origin = 0.0;
    double pitch = 0.0;

    bool describe()
    {
        std::sort(coordinates.begin(), coordinates.end());
        coordinates.erase(std::unique(coordinates.begin(), coordinates.end()), coordinates.end());
        if (coordinates.size() < 2 || coordinates.size() > std::numeric_limits<int>::max())
            return false;

        origin = coordinates.front();
        const double end = coordinates.back();
        pitch = (end - origin) / (coordinates.size() - 1);
        // Allow Float32 storage rounding while excluding deviations that approach a grid cell.
        const double tolerance = std::min(pitch / 1000.0, std::numeric_limits<float>::epsilon()
            * std::max({std::abs(origin), std::abs(end), pitch}));
        for (std::size_t index = 1; index + 1 < coordinates.size(); ++index)
        {
            if (std::abs(coordinates[index] - (origin + index * pitch)) > tolerance)
                return false;
        }
        return true;
    }

    [[nodiscard]] std::size_t indexOf(const float coordinate) const
    {
        return std::distance(coordinates.begin(),
                             std::lower_bound(coordinates.begin(), coordinates.end(), coordinate));
    }
};

struct RestoredGrid
{
    RangeFrame range;
    std::vector<std::size_t> vertexIndices;
};

std::optional<RestoredGrid> restore(const GraphicsSpan<float>& xyz,
                                    const GraphicsLengthUnit unit, const bool keepVertexIndices)
{
    const auto pointCount = xyz.size() / 3U;
    if (pointCount < 4 || xyz.size() % 3U != 0U)
        return std::nullopt;

    GridAxis x, y;
    x.coordinates.reserve(pointCount);
    y.coordinates.reserve(pointCount);
    for (std::size_t base = 0; base < xyz.size(); base += 3)
    {
        if (!std::isfinite(xyz[base]) || !std::isfinite(xyz[base + 1]) || !std::isfinite(xyz[base + 2]))
            return std::nullopt;
        x.coordinates.push_back(xyz[base]);
        y.coordinates.push_back(xyz[base + 1]);
    }
    if (!x.describe() || !y.describe() || x.coordinates.size() > pointCount / y.coordinates.size())
        return std::nullopt;

    const auto width = x.coordinates.size();
    const auto height = y.coordinates.size();
    const auto count = width * height;
    RestoredGrid restored;
    auto& range = restored.range;
    range.width = static_cast<int>(width);
    range.height = static_cast<int>(height);
    range.lengthUnit = unit;
    range.xScale = x.pitch;
    range.yScale = y.pitch;
    range.xOffset = x.origin;
    range.yOffset = y.origin;
    std::vector<float> zValues(count, std::numeric_limits<float>::quiet_NaN());
    if (keepVertexIndices) restored.vertexIndices.reserve(pointCount);

    std::size_t filled = 0;
    for (std::size_t base = 0; base < xyz.size(); base += 3)
    {
        const auto index = y.indexOf(xyz[base + 1]) * width + x.indexOf(xyz[base]);
        float& z = zValues[index];
        if (std::isnan(z))
        {
            z = xyz[base + 2];
            ++filled;
        }
        else if (z != xyz[base + 2])
        {
            return std::nullopt;
        }
        if (keepVertexIndices) restored.vertexIndices.push_back(index);
    }
    if (filled != count) return std::nullopt;
    GraphicsFrameBuilder builder;
    auto adopted = builder.adopt(std::move(zValues));
    if (!adopted) return std::nullopt;
    range.zValues = std::move(adopted).value();
    return restored;
}

bool coversGrid(const SurfaceMeshData& mesh, const RestoredGrid& grid)
{
    const auto width = static_cast<std::size_t>(grid.range.width);
    const auto cells = (width - 1) * (static_cast<std::size_t>(grid.range.height) - 1);
    if (mesh.triangles.size() % 6 != 0 || mesh.triangles.size() / 6 != cells)
        return false;

    std::vector<unsigned char> covered(cells);
    for (std::size_t base = 0; base < mesh.triangles.size(); base += 3)
    {
        std::array<std::size_t, 3> columns{}, rows{};
        for (std::size_t corner = 0; corner < 3; ++corner)
        {
            const auto vertex = mesh.triangles[base + corner];
            if (vertex >= grid.vertexIndices.size()) return false;
            const auto index = grid.vertexIndices[vertex];
            columns[corner] = index % width;
            rows[corner] = index / width;
        }
        const auto [left, right] = std::minmax_element(columns.begin(), columns.end());
        const auto [bottom, top] = std::minmax_element(rows.begin(), rows.end());
        if (*right - *left != 1 || *top - *bottom != 1) return false;

        unsigned int corners = 0;
        for (std::size_t i = 0; i < 3; ++i)
            corners |= 1U << ((rows[i] - *bottom) * 2U + columns[i] - *left);
        const auto missing = corners ^ 0x0fU;
        if (missing != 1 && missing != 2 && missing != 4 && missing != 8) return false;
        auto& cell = covered[*bottom * (width - 1) + *left];
        if ((cell & missing) != 0) return false;
        cell |= missing;
    }
    // Opposite omitted corners mean the two triangles meet along a diagonal.
    return std::all_of(covered.begin(), covered.end(), [](const auto cell) { return cell == 6 || cell == 9; });
}
}

std::optional<RangeFrame> GeometryRangeBuilder::restoreGrid(const PointCloudData& cloud)
{
    auto grid = restore(cloud.xyz, cloud.coordinateUnit, false);
    if (!grid) return std::nullopt;
    return std::move(grid->range);
}

std::optional<RangeFrame> GeometryRangeBuilder::restoreGrid(const SurfaceMeshData& mesh)
{
    auto grid = restore(mesh.xyz, mesh.coordinateUnit, true);
    if (!grid || !coversGrid(mesh, *grid)) return std::nullopt;
    return std::move(grid->range);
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

std::optional<RangeFrame> GeometryRangeBuilder::project(
    const PointCloudData& cloud, const ProjectionOptions& options, const std::atomic_bool* cancelled)
{
    if (stopRequested(cancelled) || !cloud.isValid()) return std::nullopt;
    const auto layout = describeProjection(cloud.xyz, options);
    if (!layout || stopRequested(cancelled)) return std::nullopt;

    auto raster = projectionRaster(*layout, options.spacing, cloud.coordinateUnit);
    auto& range = raster.range;
    const auto [u, v, depth] = layout->axes;
    const bool positive = options.side == Side::Positive;
    for (std::size_t base = 0; base < cloud.xyz.size(); base += 3)
    {
        if (base % 12288 == 0 && stopRequested(cancelled)) return std::nullopt;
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
    GraphicsFrameBuilder builder;
    auto zSpan = builder.adopt(std::move(raster.zValues));
    auto maskSpan = builder.adopt(std::move(raster.validMask));
    if (!zSpan || !maskSpan) return std::nullopt;
    range.zValues = std::move(zSpan).value();
    range.validMask = std::move(maskSpan).value();
    return range;
}

std::optional<std::string> GeometryRangeBuilder::projectIntoFrame(
    GraphicsFrame& frame, const std::string& sourceId, const ProjectionOptions& options,
    const std::atomic_bool* cancelled)
{
    GraphicsFrameBuilder builder;
    builder.revise(frame);
    const auto append = [&](auto& resource) -> std::optional<std::string> {
        auto range = project(resource.payload, options, cancelled);
        if (!range || stopRequested(cancelled)) return std::nullopt;
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        auto group = resource.descriptor.groupId.empty() ? id : resource.descriptor.groupId;
        builder.addRange(id, std::move(*range), "Projected Range", group);
        resource.descriptor.groupId = std::move(group);
        auto published = std::move(builder).publish();
        if (!published) return std::nullopt;
        frame = std::move(published).value();
        return id;
    };
    for (auto& resource : builder.content().surfaces)
        if (resource.descriptor.id == sourceId) return append(resource);
    for (auto& resource : builder.content().pointClouds)
        if (resource.descriptor.id == sourceId) return append(resource);
    return std::nullopt;
}

std::optional<RangeFrame> GeometryRangeBuilder::project(
    const SurfaceMeshData& mesh, const ProjectionOptions& options, const std::atomic_bool* cancelled)
{
    if (stopRequested(cancelled) || !mesh.isValid()) return std::nullopt;
    const auto layout = describeProjection(mesh.xyz, options);
    if (!layout || stopRequested(cancelled)) return std::nullopt;

    vtkNew<vtkPoints> points;
    const auto pointCount = mesh.xyz.size() / 3;
    points->SetNumberOfPoints(static_cast<vtkIdType>(pointCount));
    for (std::size_t point = 0; point < pointCount; ++point)
    {
        if (point % 4096 == 0 && stopRequested(cancelled)) return std::nullopt;
        points->SetPoint(static_cast<vtkIdType>(point), mesh.xyz.data() + point * 3);
    }

    vtkNew<vtkCellArray> cells;
    cells->AllocateExact(static_cast<vtkIdType>(mesh.triangles.size() / 3),
                         static_cast<vtkIdType>(mesh.triangles.size()));
    for (std::size_t base = 0; base < mesh.triangles.size(); base += 3)
    {
        if (base % 12288 == 0 && stopRequested(cancelled)) return std::nullopt;
        const vtkIdType vertices[] = {mesh.triangles[base], mesh.triangles[base + 1], mesh.triangles[base + 2]};
        cells->InsertNextCell(3, vertices);
    }
    vtkNew<vtkPolyData> polyData;
    polyData->SetPoints(points);
    polyData->SetPolys(cells);
    vtkNew<vtkStaticCellLocator> locator;
    locator->SetDataSet(polyData);
    locator->BuildLocator();

    auto raster = projectionRaster(*layout, options.spacing, mesh.coordinateUnit);
    auto& range = raster.range;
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
        if (stopRequested(cancelled)) return std::nullopt;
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
    if (!any) return std::nullopt;
    GraphicsFrameBuilder builder;
    auto zSpan = builder.adopt(std::move(raster.zValues));
    auto maskSpan = builder.adopt(std::move(raster.validMask));
    if (!zSpan || !maskSpan) return std::nullopt;
    range.zValues = std::move(zSpan).value();
    range.validMask = std::move(maskSpan).value();
    return range;
}
