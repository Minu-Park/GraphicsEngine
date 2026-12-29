#include "PortableRender.h"

#include "data/GraphicsPointReader.h"
#include "data/GraphicsRangeReader.h"
#include "engine/GraphicsFrameInternals.h"

namespace ge::workbench::portable {

GraphicsResult<Raster> renderImage(const GraphicsRenderSource& source, std::string_view resourceId)
{
    for (const auto& image : source.images())
        if (image.descriptor.id == resourceId)
        {
            const GraphicsImageHandle handle(source.frame(), image);
            return imageRaster(GraphicsImageReader(handle));
        }
    return GraphicsFrameError::InvalidInput;
}

GraphicsResult<Raster> renderRange(const GraphicsRenderSource& source, std::string_view resourceId)
{
    for (const auto& resource : source.ranges())
    {
        if (resource.descriptor.id != resourceId) continue;
        const GraphicsRangeHandle handle(source.frame(), resource);
        const RangeFrame& range = *handle;
        if (!range.isValid() || range.usesPixelGridXY() || range.lengthUnit == GraphicsLengthUnit::Unspecified)
            return GraphicsFrameError::InvalidInput;
        constexpr std::size_t maxPoints = 1024U * 1024U;
        if (static_cast<std::size_t>(range.width) > maxPoints / static_cast<std::size_t>(range.height))
            return GraphicsFrameError::Capacity;
        const GraphicsRangeReader reader(handle);
        if (!reader) return GraphicsFrameError::InvalidInput;
        std::vector<Point> points;
        points.reserve(static_cast<std::size_t>(range.width) * range.height);
        for (int y = 0; y < range.height; ++y)
            for (int x = 0; x < range.width; ++x)
            {
                const GraphicsRangePosition position = reader.position(x, y);
                if (position) points.push_back({position.x, position.y, position.height});
            }
        return pointRaster(points);
    }
    return GraphicsFrameError::InvalidInput;
}

namespace {
GraphicsResult<Raster> renderPoints(const GraphicsPointReader& points, const GraphicsTriangleReader& triangles)
{
    const GraphicsLengthUnit unit = points.lengthUnit();
    if (unit != GraphicsLengthUnit::Millimeter && unit != GraphicsLengthUnit::Micrometer
        && unit != GraphicsLengthUnit::Nanometer) return GraphicsFrameError::InvalidInput;
    if (points.count() > 1024U * 1024U) return GraphicsFrameError::Capacity;
    std::vector<Point> coordinates;
    coordinates.reserve(points.count());
    for (std::size_t i = 0; i < points.count(); ++i)
    {
        const GraphicsPointPosition position = points.position(i);
        coordinates.push_back({convertGraphicsLength(position.x, unit, GraphicsLengthUnit::Millimeter),
                               convertGraphicsLength(position.y, unit, GraphicsLengthUnit::Millimeter),
                               convertGraphicsLength(position.z, unit, GraphicsLengthUnit::Millimeter)});
    }
    std::vector<std::uint32_t> indices;
    if (triangles)
    {
        indices.reserve(triangles.count() * 3U);
        for (std::size_t triangle = 0; triangle < triangles.count(); ++triangle)
        {
            const auto corners = triangles[triangle];
            indices.insert(indices.end(), corners.begin(), corners.end());
        }
    }
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    auto span = builder.adopt(std::move(indices));
    if (!span) return span.error();
    return pointRaster(coordinates, span.value());
}
} // namespace

GraphicsResult<Raster> renderCloud(const GraphicsRenderSource& source, std::string_view resourceId)
{
    for (const auto& resource : source.pointClouds())
        if (resource.descriptor.id == resourceId)
        {
            const GraphicsPointCloudHandle cloud(source.frame(), resource);
            if (!cloud->isValid()) return GraphicsFrameError::InvalidInput;
            const GraphicsPointReader points(cloud);
            if (!points) return GraphicsFrameError::InvalidInput;
            return renderPoints(points, GraphicsTriangleReader());
        }
    return GraphicsFrameError::InvalidInput;
}

GraphicsResult<Raster> renderMesh(const GraphicsRenderSource& source, std::string_view resourceId)
{
    for (const auto& resource : source.surfaces())
        if (resource.descriptor.id == resourceId)
        {
            const GraphicsSurfaceHandle mesh(source.frame(), resource);
            if (!mesh->isValid()) return GraphicsFrameError::InvalidInput;
            const GraphicsPointReader points(mesh);
            const GraphicsTriangleReader triangles(mesh);
            if (!points || !triangles) return GraphicsFrameError::InvalidInput;
            return renderPoints(points, triangles);
        }
    return GraphicsFrameError::InvalidInput;
}

} // namespace ge::workbench::portable
