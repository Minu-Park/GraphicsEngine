#pragma once

/**
 * @file ScreenProjection.h
 * @brief Screen-space projection that aligns a 3D view to its 2D source grid.
 *
 * @details A camera `UserTransform` is concatenated into the projection matrix
 *          (`vtkCamera::ComputeProjectionTransform`), so it acts in normalized
 *          device coordinates: it rotates and reflects the finished image, never
 *          the world geometry. World coordinates, picking, and exports keep the
 *          original source frame.
 *
 *          VTK builds that transform as `M = S * R`, because `vtkTransform`
 *          concatenates in place and the reflection is applied first. Pointer
 *          deltas arrive in the displayed orientation while
 *          `vtkInteractorStyleTrackballCamera` treats them as untransformed
 *          display deltas, so orbit and spin undo `M` first. Pan and dolly
 *          convert real window positions through the composite projection and
 *          already follow the pointer, so they are not corrected again.
 */

#include "graphics/data/GraphicsData.h"

#include <cmath>
#include <cstddef>

namespace GraphicsScreenProjection
{
/** @brief Rotation and reflection of the finished image, in normalized device coordinates. */
struct Transform
{
    double rotationDegrees = 0.0;
    bool reflected = false;

    [[nodiscard]] bool isIdentity() const noexcept
    {
        return rotationDegrees == 0.0 && !reflected;
    }
};

struct Delta
{
    double x = 0.0;
    double y = 0.0;
};

/**
 * @brief Returns the screen rotation and reflection that place a grid like its 2D view.
 * @details Columns increase to the right and rows increase downward, matching
 *          Range2D and image presentation. A uniform grid uses the sign of its
 *          pitches; an explicit grid uses the physical edge directions, so a
 *          rotated or sheared grid keeps its geometric distortion and only its
 *          screen orientation is corrected. Degenerate grids are left untouched.
 */
[[nodiscard]] inline Transform sourceGridTransform(const RangeFrame& range) noexcept
{
    // Pixel rows run downward while the 3D row index runs upward.
    if (range.usesPixelGridXY())
    {
        return {0.0, true};
    }

    if (range.xValues.empty() || range.yValues.empty())
    {
        if (!std::isfinite(range.xScale) || !std::isfinite(range.yScale)
            || range.xScale == 0.0 || range.yScale == 0.0)
        {
            return {};
        }
        const bool xReversed = range.xScale < 0.0;
        return {xReversed ? 180.0 : 0.0, xReversed == (range.yScale < 0.0)};
    }

    const auto width = static_cast<std::size_t>(range.width);
    const auto height = static_cast<std::size_t>(range.height);
    if (width < 2 || height < 2 || range.xValues.size() != range.yValues.size()
        || range.xValues.size() < width * height)
    {
        return {};
    }

    // Compare the physical directions of columns and rows along the grid edges.
    // A different corner is tried when a boundary position is unusable.
    const std::size_t lastRow = width * (height - 1);
    for (const std::size_t row : {std::size_t{0}, lastRow})
    {
        const double columnX = double(range.xValues[row + width - 1]) - range.xValues[row];
        const double columnY = double(range.yValues[row + width - 1]) - range.yValues[row];
        for (const std::size_t column : {std::size_t{0}, width - 1})
        {
            const double rowX = double(range.xValues[lastRow + column]) - range.xValues[column];
            const double rowY = double(range.yValues[lastRow + column]) - range.yValues[column];
            const double cross = columnX * rowY - columnY * rowX;
            if (!std::isfinite(cross) || cross == 0.0
                || !std::isfinite(columnX) || !std::isfinite(columnY))
            {
                continue;
            }
            // A screen rotation of -atan2(column) brings the column direction to
            // +X. The row direction then lands on +Y exactly when the cross
            // product is positive; otherwise the image must also be reflected.
            return {-std::atan2(columnY, columnX) * 180.0 / 3.14159265358979323846,
                    cross > 0.0};
        }
    }
    return {};
}

/**
 * @brief Maps a displayed normalized-device delta back to untransformed display space.
 * @details Applies `M^-1 = R(-angle) * S`; a reflected axis is inverted before the rotation.
 */
[[nodiscard]] inline Delta fromScreenSpace(const Transform& transform, const Delta& delta) noexcept
{
    const double angle = -transform.rotationDegrees * 3.14159265358979323846 / 180.0;
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    const double y = transform.reflected ? -delta.y : delta.y;
    return {delta.x * cosine - y * sine, delta.x * sine + y * cosine};
}

/**
 * @brief Converts a displayed pixel delta into the untransformed pixel delta.
 * @param transform Applied screen projection.
 * @param dx Horizontal displayed delta in pixels.
 * @param dy Vertical displayed delta in pixels; VTK display Y points up.
 * @param width Render-window width in pixels; the delta is unchanged when not positive.
 * @param height Render-window height in pixels; the delta is unchanged when not positive.
 * @details The camera transform acts on normalized coordinates, so each axis is
 *          normalized by half the window size before the inverse and restored
 *          afterwards. A non-square window therefore keeps an exact inverse.
 */
[[nodiscard]] inline Delta displayedDeltaToUntransformed(const Transform& transform,
                                                         const double dx,
                                                         const double dy,
                                                         const int width,
                                                         const int height) noexcept
{
    if (width <= 0 || height <= 0)
    {
        return {dx, dy};
    }
    const double halfWidth = width / 2.0;
    const double halfHeight = height / 2.0;
    const Delta result = fromScreenSpace(transform, {dx / halfWidth, dy / halfHeight});
    return {result.x * halfWidth, result.y * halfHeight};
}

/**
 * @brief Converts a displayed pixel position into untransformed display space about a center.
 * @details Spin compares two angles about the viewport center, so the inverse must
 *          keep the center fixed instead of mapping a delta alone.
 */
[[nodiscard]] inline Delta displayedPointToUntransformed(const Transform& transform,
                                                         const double x,
                                                         const double y,
                                                         const double centerX,
                                                         const double centerY,
                                                         const int width,
                                                         const int height) noexcept
{
    if (width <= 0 || height <= 0)
    {
        return {x, y};
    }
    const double halfWidth = width / 2.0;
    const double halfHeight = height / 2.0;
    const Delta result = fromScreenSpace(transform,
                                         {(x - centerX) / halfWidth, (y - centerY) / halfHeight});
    return {centerX + result.x * halfWidth, centerY + result.y * halfHeight};
}
}
