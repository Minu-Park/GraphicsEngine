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

} // namespace ge::workbench::portable
