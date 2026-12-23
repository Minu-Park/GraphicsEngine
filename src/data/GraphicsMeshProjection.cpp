#include "data/GraphicsMeshProjection.h"

#include "data/detail/GraphicsPointProjection.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace
{
using GraphicsRangeGeometry::detail::stopRequested;

// Dimensionless barycentric tolerance for inclusive boundary coverage:
// absorbs IEEE-754 double rounding (~1e-15) on exact vertices and edges while
// cleanly excluding points genuinely outside a triangle (e.g. >= 1e-9).
constexpr double kBarycentricEpsilon = 1.0e-12;
constexpr double kBoundsPadSamples = 1.0e-9;

[[nodiscard]] inline double edgeFunction(
    const double ax, const double ay,
    const double bx, const double by,
    const double px, const double py) noexcept
{
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}
}

GraphicsResult<RangeFrame> GraphicsMeshProjection::project(
    GraphicsFrameAssembler& builder, const SurfaceMeshData& mesh,
    const GraphicsRangeGeometry::ProjectionOptions& options, const std::atomic_bool* cancelled)
{
    if (stopRequested(cancelled) || !mesh.isValid()) return GraphicsFrameError::InvalidInput;
    const auto layout = GraphicsRangeGeometry::detail::describeProjection(mesh.xyz, options);
    if (!layout || stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;

    auto rasterRes = GraphicsRangeGeometry::detail::projectionRaster(
        builder, *layout, options.spacing, mesh.coordinateUnit);
    if (!rasterRes) return rasterRes.error();
    auto raster = std::move(rasterRes).value();
    auto& range = raster.range;

    const auto [u, v, depth] = layout->axes;
    const bool positive = options.side == GraphicsRangeGeometry::ProjectionSide::Positive;
    const double xOffset = range.xOffset;
    const double yOffset = range.yOffset;
    const double spacing = options.spacing;
    const double invSpacing = 1.0 / spacing;
    const int width = range.width;
    const int height = range.height;
    const std::size_t vertexCount = mesh.xyz.size() / 3U;

    bool any = false;
    for (std::size_t base = 0; base < mesh.triangles.size(); base += 3U)
    {
        if (base % 12288U == 0U && stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;

        const std::uint32_t i0 = mesh.triangles[base];
        const std::uint32_t i1 = mesh.triangles[base + 1U];
        const std::uint32_t i2 = mesh.triangles[base + 2U];
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
        {
            return GraphicsFrameError::InvalidInput;
        }

        const std::size_t o0 = static_cast<std::size_t>(i0) * 3U;
        const std::size_t o1 = static_cast<std::size_t>(i1) * 3U;
        const std::size_t o2 = static_cast<std::size_t>(i2) * 3U;

        double x0 = mesh.xyz[o0 + u];
        double y0 = mesh.xyz[o0 + v];
        double z0 = mesh.xyz[o0 + depth];

        double x1 = mesh.xyz[o1 + u];
        double y1 = mesh.xyz[o1 + v];
        double z1 = mesh.xyz[o1 + depth];

        double x2 = mesh.xyz[o2 + u];
        double y2 = mesh.xyz[o2 + v];
        double z2 = mesh.xyz[o2 + depth];

        double area2 = edgeFunction(x0, y0, x1, y1, x2, y2);
        if (!std::isfinite(area2) || area2 == 0.0) continue;

        if (area2 < 0.0)
        {
            std::swap(x1, x2);
            std::swap(y1, y2);
            std::swap(z1, z2);
            area2 = -area2;
        }

        const double invArea2 = 1.0 / area2;
        if (!std::isfinite(invArea2)) continue;

        const double minX = std::min({x0, x1, x2});
        const double maxX = std::max({x0, x1, x2});
        const double minY = std::min({y0, y1, y2});
        const double maxY = std::max({y0, y1, y2});

        const double rawColMin = std::floor((minX - xOffset) * invSpacing - kBoundsPadSamples);
        const double rawColMax = std::ceil((maxX - xOffset) * invSpacing + kBoundsPadSamples);
        const double rawRowMin = std::floor((minY - yOffset) * invSpacing - kBoundsPadSamples);
        const double rawRowMax = std::ceil((maxY - yOffset) * invSpacing + kBoundsPadSamples);

        const int colMin = std::max(0, static_cast<int>(rawColMin));
        const int colMax = std::min(width - 1, static_cast<int>(rawColMax));
        const int rowMin = std::max(0, static_cast<int>(rawRowMin));
        const int rowMax = std::min(height - 1, static_cast<int>(rawRowMax));
        if (colMin > colMax || rowMin > rowMax) continue;

        for (int row = rowMin; row <= rowMax; ++row)
        {
            if (stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
            const double py = yOffset + static_cast<double>(row) * spacing;
            const std::size_t rowOffset = static_cast<std::size_t>(row) * static_cast<std::size_t>(width);

            for (int col = colMin; col <= colMax; ++col)
            {
                const double px = xOffset + static_cast<double>(col) * spacing;

                const double w0 = edgeFunction(x1, y1, x2, y2, px, py) * invArea2;
                if (w0 < -kBarycentricEpsilon) continue;
                const double w1 = edgeFunction(x2, y2, x0, y0, px, py) * invArea2;
                if (w1 < -kBarycentricEpsilon) continue;
                const double w2 = edgeFunction(x0, y0, x1, y1, px, py) * invArea2;
                if (w2 < -kBarycentricEpsilon) continue;

                const double cw0 = std::clamp(w0, 0.0, 1.0);
                const double cw1 = std::clamp(w1, 0.0, 1.0);
                const double cw2 = std::clamp(w2, 0.0, 1.0);
                const double weightSum = cw0 + cw1 + cw2;
                if (weightSum <= 0.0 || !std::isfinite(weightSum)) continue;

                const float z = static_cast<float>((cw0 * z0 + cw1 * z1 + cw2 * z2) / weightSum);
                if (!std::isfinite(z)) continue;

                const std::size_t index = rowOffset + static_cast<std::size_t>(col);
                if (!raster.validMask[index] || (positive ? z > raster.zValues[index] : z < raster.zValues[index]))
                {
                    raster.zValues[index] = z;
                    raster.validMask[index] = 1;
                    any = true;
                }
            }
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
