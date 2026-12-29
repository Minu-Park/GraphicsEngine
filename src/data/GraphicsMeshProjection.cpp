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

/** Whether a triangle covers a cell. Stops without a complete raster when it is cancelled. */
template <typename Height, typename Positions>
bool coverCells(const GraphicsRangeGeometry::detail::ProjectionRaster<Height>& raster, const Positions& positions,
                const GraphicsTriangleReader& triangles, const RangeFrame& range,
                const GraphicsRangeGeometry::detail::ProjectionLayout& layout,
                const GraphicsRangeGeometry::ProjectionOptions& options, const std::atomic_bool* const cancelled)
{
    const auto [u, v, depth] = layout.axes;
    const bool positive = options.side == GraphicsRangeGeometry::ProjectionSide::Positive;
    const double xOffset = range.xOffset;
    const double yOffset = range.yOffset;
    const double spacing = options.spacing;
    const double invSpacing = 1.0 / spacing;
    const int width = range.width;
    const int height = range.height;

    bool any = false;
    for (std::size_t triangle = 0; triangle < triangles.count(); ++triangle)
    {
        if (triangle % 4096U == 0U && stopRequested(cancelled)) return false;

        const auto corners = triangles[triangle];
        const auto first = positions(corners[0]).xyz();
        const auto second = positions(corners[1]).xyz();
        const auto third = positions(corners[2]).xyz();
        double x0 = first[u], y0 = first[v], z0 = first[depth];
        double x1 = second[u], y1 = second[v], z1 = second[depth];
        double x2 = third[u], y2 = third[v], z2 = third[depth];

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
            if (stopRequested(cancelled)) return false;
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

                const auto z = static_cast<Height>((cw0 * z0 + cw1 * z1 + cw2 * z2) / weightSum);
                if (!std::isfinite(z)) continue;

                raster.add(rowOffset + static_cast<std::size_t>(col), z, positive);
                any = true;
            }
        }
    }

    return any;
}

template <typename Height>
GraphicsResult<GraphicsHeightGrid> projectTriangles(
    GraphicsFrameAssembler& builder, const GraphicsPointReader& points, const GraphicsTriangleReader& triangles,
    const GraphicsRangeGeometry::detail::ProjectionLayout& layout,
    const GraphicsRangeGeometry::ProjectionOptions& options, const std::atomic_bool* const cancelled)
{
    auto range = GraphicsRangeGeometry::detail::projectionRange(layout, options.spacing, points.lengthUnit());
    auto raster = GraphicsRangeGeometry::detail::ProjectionRaster<Height>::reserve(builder, range);
    if (!raster) return raster.error();
    bool any = false;
    points.visitPositions([&](const auto& positions) {
        any = coverCells(raster.value(), positions, triangles, range, layout, options, cancelled);
    });
#ifdef GRAPHICSENGINE_TEST_PROJECTION_CANCEL
    GraphicsRangeGeometry::detail::testBeforeProjectionSeal(cancelled);
#endif
    if (!any || stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
    return GraphicsHeightGrid{std::move(range), builder.seal(std::move(raster).value().heights)};
}
}

GraphicsResult<GraphicsHeightGrid> GraphicsMeshProjection::project(
    GraphicsFrameAssembler& builder, const GraphicsSurfaceHandle& mesh,
    const GraphicsRangeGeometry::ProjectionOptions& options, const std::atomic_bool* cancelled)
{
    if (stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
    const GraphicsPointReader points(mesh);
    const GraphicsTriangleReader triangles(mesh);
    if (!triangles) return GraphicsFrameError::InvalidInput;
    const auto layout = GraphicsRangeGeometry::detail::describeProjection(points, options);
    if (!layout || stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
    return points.fitFloat() ? projectTriangles<float>(builder, points, triangles, *layout, options, cancelled)
                             : projectTriangles<double>(builder, points, triangles, *layout, options, cancelled);
}
