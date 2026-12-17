#include "PortableRender.h"

namespace ge::workbench::portable {

GraphicsResult<Raster> renderImage(const GraphicsRenderSource& source, std::string_view resourceId)
{
    for (const auto& image : source.images())
        if (image.descriptor.id == resourceId) return imageRaster(image.payload);
    return GraphicsFrameError::InvalidInput;
}

GraphicsResult<Raster> renderRange(const GraphicsRenderSource& source, std::string_view resourceId)
{
    for (const auto& resource : source.ranges())
    {
        if (resource.descriptor.id != resourceId) continue;
        const auto& range = resource.payload;
        if (!range.isValid() || range.usesPixelGridXY() || range.lengthUnit == GraphicsLengthUnit::Unspecified)
            return GraphicsFrameError::InvalidInput;
        constexpr std::size_t maxPoints = 1024U * 1024U;
        if (static_cast<std::size_t>(range.width) > maxPoints / static_cast<std::size_t>(range.height))
            return GraphicsFrameError::Capacity;
        std::vector<Point> points;
        points.reserve(static_cast<std::size_t>(range.width) * range.height);
        for (int y = 0; y < range.height; ++y)
            for (int x = 0; x < range.width; ++x)
            {
                const auto i = static_cast<std::size_t>(y) * range.width + x;
                if (range.physicalPointIsRenderable(i, x, y))
                    points.push_back({range.physicalXAt(i, x), range.physicalYAt(i, y), range.physicalZAt(i)});
            }
        return pointRaster(points);
    }
    return GraphicsFrameError::InvalidInput;
}

namespace {
GraphicsResult<Raster> renderXyz(const GraphicsSpan<float>& xyz, GraphicsLengthUnit unit,
                                 GraphicsSpan<std::uint32_t> indices = {})
{
    if (unit != GraphicsLengthUnit::Millimeter && unit != GraphicsLengthUnit::Micrometer
        && unit != GraphicsLengthUnit::Nanometer) return GraphicsFrameError::InvalidInput;
    if (xyz.size() / 3U > 1024U * 1024U) return GraphicsFrameError::Capacity;
    std::vector<Point> points;
    points.reserve(xyz.size() / 3U);
    const auto mm = [unit](float value) {
        return convertGraphicsLength(value, unit, GraphicsLengthUnit::Millimeter);
    };
    for (std::size_t i = 0; i < xyz.size(); i += 3U)
        points.push_back({mm(xyz[i]), mm(xyz[i + 1]), mm(xyz[i + 2])});
    return pointRaster(points, indices);
}
} // namespace

GraphicsResult<Raster> renderCloud(const GraphicsRenderSource& source, std::string_view resourceId)
{
    for (const auto& resource : source.pointClouds())
        if (resource.descriptor.id == resourceId)
        {
            const auto& cloud = resource.payload;
            if (!cloud.isValid()) return GraphicsFrameError::InvalidInput;
            return renderXyz(cloud.xyz, cloud.coordinateUnit);
        }
    return GraphicsFrameError::InvalidInput;
}

GraphicsResult<Raster> renderMesh(const GraphicsRenderSource& source, std::string_view resourceId)
{
    for (const auto& resource : source.surfaces())
        if (resource.descriptor.id == resourceId)
        {
            const auto& mesh = resource.payload;
            if (!mesh.isValid()) return GraphicsFrameError::InvalidInput;
            return renderXyz(mesh.xyz, mesh.coordinateUnit, mesh.triangles);
        }
    return GraphicsFrameError::InvalidInput;
}

} // namespace ge::workbench::portable
