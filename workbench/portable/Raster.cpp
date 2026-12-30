#include "Raster.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <ostream>
#include <utility>

namespace ge::workbench::portable {

bool Raster::writePpm(std::ostream& destination) const
{
    if (width <= 0 || height <= 0 || rgb.size() != 3U * static_cast<std::size_t>(width) * height)
        return false;
    destination << "P6\n" << width << ' ' << height << "\n255\n";
    destination.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return static_cast<bool>(destination);
}

GraphicsResult<Raster> imageRaster(const GraphicsImageReader& image)
{
    if (!image.isValid() || image.data() == nullptr || image.width <= 0 || image.height <= 0)
        return GraphicsFrameError::InvalidInput;
    const bool mono = image.isStandardFormat() && image.name() == "Mono8";
    const bool rgb = image.isStandardFormat() && image.name() == "RGB8";
    if (!mono && !rgb) return GraphicsFrameError::InvalidInput;
    // A bounded artifact backend, not a full-resolution interactive renderer.
    constexpr std::size_t maxPixels = 16U * 1024U * 1024U;
    if (static_cast<std::size_t>(image.width) > maxPixels / static_cast<std::size_t>(image.height))
        return GraphicsFrameError::Capacity;
    Raster raster{image.width, image.height,
        std::vector<std::uint8_t>(3U * static_cast<std::size_t>(image.width) * image.height)};
    for (int y = 0; y < image.height; ++y)
    {
        const auto* src = image.data() + static_cast<std::size_t>(y) * image.stride;
        auto* dst = raster.rgb.data() + 3U * static_cast<std::size_t>(y) * raster.width;
        if (rgb) std::copy_n(src, 3U * raster.width, dst);
        else
            for (int x = 0; x < raster.width; ++x) std::fill_n(dst + 3U * x, 3, src[x]);
    }
    return raster;
}

namespace {

struct Projected {
    double u;
    double v;
    double depth;
};

// Orthographic isometric view, using one scale factor for both screen axes.
Projected project(const Point& p)
{
    return {(p.x - p.y) * 0.7071067811865476,
            (p.x + p.y - 2.0 * p.z) * 0.408248290463863,
            (p.x + p.y + p.z) * 0.5773502691896258};
}

} // namespace

GraphicsResult<Raster> pointRaster(
    const std::vector<Point>& millimeters, GraphicsSpan<std::uint32_t> triangleIndices)
{
    if (millimeters.empty()) return GraphicsFrameError::InvalidInput;
    if (triangleIndices.size() % 3U) return GraphicsFrameError::InvalidInput;
    if (triangleIndices.size() > 12U * 1024U) return GraphicsFrameError::Capacity;
    for (const auto index : triangleIndices)
        if (index >= millimeters.size()) return GraphicsFrameError::InvalidInput;
    auto lo = project(millimeters.front());
    auto hi = lo;
    double minZ = millimeters.front().z, maxZ = minZ;
    for (const auto& p : millimeters)
    {
        const auto spot = project(p);
        if (!std::isfinite(spot.u) || !std::isfinite(spot.v) || !std::isfinite(spot.depth))
            return GraphicsFrameError::InvalidInput;
        lo.u = (std::min)(lo.u, spot.u);
        lo.v = (std::min)(lo.v, spot.v);
        hi.u = (std::max)(hi.u, spot.u);
        hi.v = (std::max)(hi.v, spot.v);
        minZ = (std::min)(minZ, p.z);
        maxZ = (std::max)(maxZ, p.z);
    }

    constexpr int width = 480, height = 360, pad = 12;
    const auto uSpan = hi.u - lo.u, vSpan = hi.v - lo.v, zSpan = maxZ - minZ;
    const auto extent = (std::max)(uSpan, vSpan);
    if (!std::isfinite(extent) || !std::isfinite(zSpan)) return GraphicsFrameError::InvalidInput;
    const auto scale = extent > 0 ? ((std::min)(width, height) - 2 * pad - 1) / extent : 0.0;
    if (!std::isfinite(scale)) return GraphicsFrameError::InvalidInput;
    const auto left = (width - 1 - uSpan * scale) * 0.5;
    const auto top = (height - 1 - vSpan * scale) * 0.5;

    const auto screen = [&](const Projected& spot) {
        return std::pair<int, int>{static_cast<int>(std::lround(left + (spot.u - lo.u) * scale)),
                                   static_cast<int>(std::lround(top + (spot.v - lo.v) * scale))};
    };
    Raster raster{width, height, std::vector<std::uint8_t>(width * height * 3, 12)};
    std::vector<double> depth(width * height, -(std::numeric_limits<double>::infinity)());
    for (const auto& p : millimeters)
    {
        const auto spot = project(p);
        const auto [x, y] = screen(spot);
        const double zRatio = zSpan > 0 ? (p.z - minZ) / zSpan : 0.5;
        // Draw tiny points; keep holes and silhouette visible without inferring topology.
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int i = (y + dy) * width + x + dx;
                if (spot.depth <= depth[i]) continue;
                depth[i] = spot.depth;
                auto* dst = raster.rgb.data() + 3 * i;
                dst[0] = static_cast<std::uint8_t>(40.0 + 160.0 * zRatio);
                dst[1] = static_cast<std::uint8_t>(110.0 + 110.0 * zRatio);
                dst[2] = static_cast<std::uint8_t>(210.0 - 100.0 * zRatio);
            }
    }
    // Draw submitted connectivity (including back-facing edges), not shading.
    const auto edge = [&](std::uint32_t a, std::uint32_t b) {
        const auto [x0, y0] = screen(project(millimeters[a]));
        const auto [x1, y1] = screen(project(millimeters[b]));
        const auto steps = (std::max)({1, std::abs(x1 - x0), std::abs(y1 - y0)});
        for (int step = 0; step <= steps; ++step)
        {
            const double t = static_cast<double>(step) / steps;
            const auto x = std::lround(x0 + (x1 - x0) * t);
            const auto y = std::lround(y0 + (y1 - y0) * t);
            std::fill_n(raster.rgb.data() + 3 * (y * width + x), 3, 245);
        }
    };
    for (std::size_t i = 0; i < triangleIndices.size(); i += 3)
    {
        edge(triangleIndices[i], triangleIndices[i + 1]);
        edge(triangleIndices[i + 1], triangleIndices[i + 2]);
        edge(triangleIndices[i + 2], triangleIndices[i]);
    }
    return raster;
}

} // namespace ge::workbench::portable
