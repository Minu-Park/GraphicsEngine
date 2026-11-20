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
 *          A camera user transform multiplies normalized device coordinates,
 *          which are anisotropic: one NDC unit spans `width/2` pixels
 *          horizontally and `height/2` vertically. The installed matrix is
 *          therefore the NDC conjugation of the pixel-space operation,
 *          `M = D^-1 * (S * R) * D` with `D = diag(width/2, height/2)`, so the
 *          picture rotates as a rigid motion and square cells stay square. It
 *          depends on the viewport and is rebuilt when the window size changes.
 *
 *          Pointer deltas arrive in the displayed orientation while
 *          `vtkInteractorStyleTrackballCamera` treats them as untransformed
 *          display deltas, so orbit and spin undo the pixel-space `S * R` first.
 *          Pan and dolly convert real window positions through the composite
 *          projection and already follow the pointer, so they are not corrected
 *          again.
 */

#include "graphics/data/GraphicsData.h"

#include <array>
#include <cmath>
#include <cstddef>

namespace GraphicsScreenProjection
{
/**
 * @brief Screen rotation and reflection that place a grid like its 2D view.
 * @details `rotationDegrees` and `reflected` describe the image in pixel
 *          space. The projection itself must be built for a viewport, because
 *          normalized device coordinates are anisotropic: see
 *          `normalizedDeviceMatrix`.
 */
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
    if (width == 0 || height == 0 || range.xValues.size() != range.yValues.size()
        || range.xValues.size() < width * height)
    {
        return {};
    }

    // A single row or column still has one usable edge direction. Rotation is
    // then defined even though the other axis has no extent, and a reflection
    // about that empty axis cannot change the picture.
    const std::size_t lastRow = width * (height - 1);
    const auto columnDirection = [&](const std::size_t row, double& x, double& y)
    {
        if (width < 2) return false;
        x = double(range.xValues[row + width - 1]) - range.xValues[row];
        y = double(range.yValues[row + width - 1]) - range.yValues[row];
        return std::isfinite(x) && std::isfinite(y) && (x != 0.0 || y != 0.0);
    };
    const auto rowDirection = [&](const std::size_t column, double& x, double& y)
    {
        if (height < 2) return false;
        x = double(range.xValues[lastRow + column]) - range.xValues[column];
        y = double(range.yValues[lastRow + column]) - range.yValues[column];
        return std::isfinite(x) && std::isfinite(y) && (x != 0.0 || y != 0.0);
    };
    const auto degrees = [](const double x, const double y)
    {
        return std::atan2(y, x) * 180.0 / 3.14159265358979323846;
    };

    // Compare the physical directions of columns and rows along the grid edges.
    // A different corner is tried when a boundary position is unusable.
    for (const std::size_t row : {std::size_t{0}, lastRow})
    {
        double columnX = 0.0, columnY = 0.0;
        if (!columnDirection(row, columnX, columnY)) continue;
        for (const std::size_t column : {std::size_t{0}, width - 1})
        {
            double rowX = 0.0, rowY = 0.0;
            if (!rowDirection(column, rowX, rowY)) break;
            const double cross = columnX * rowY - columnY * rowX;
            if (cross == 0.0 || !std::isfinite(cross)) continue;
            // A screen rotation of -atan2(column) brings the column direction to
            // +X. The row direction then lands on +Y exactly when the cross
            // product is positive; otherwise the image must also be reflected.
            return {-degrees(columnX, columnY), cross > 0.0};
        }
        // One-row grid: orientation is fully determined by the column edge.
        return {-degrees(columnX, columnY), false};
    }

    // One-column grid: rows must land on the screen-down axis.
    for (const std::size_t column : {std::size_t{0}, width - 1})
    {
        double rowX = 0.0, rowY = 0.0;
        if (!rowDirection(column, rowX, rowY)) continue;
        return {90.0 - degrees(rowX, rowY), true};
    }
    return {};
}

/**
 * @brief Builds the camera `UserTransform` matrix for a viewport.
 * @param transform Pixel-space rotation and reflection to apply.
 * @param width Render-window width in pixels; identity is returned when not positive.
 * @param height Render-window height in pixels; identity is returned when not positive.
 * @returns Row-major 4x4 matrix to install as the camera user transform.
 *
 * @details A camera user transform multiplies normalized device coordinates, which
 *          are anisotropic: one NDC unit spans `width/2` pixels horizontally but
 *          `height/2` vertically. A rotation written directly in NDC therefore
 *          shears the image on a non-square viewport — a 30-degree grid reached
 *          148 degrees of orthogonality at 1920x480. The transform must be the
 *          NDC conjugation of the pixel-space operation,
 *          `M = D^-1 * (S * R) * D` with `D = diag(width/2, height/2)`, so the
 *          picture rotates as a rigid motion and squares stay squares.
 */
[[nodiscard]] inline std::array<double, 16> normalizedDeviceMatrix(
    const Transform& transform,
    const int width,
    const int height) noexcept
{
    std::array<double, 16> matrix{1.0, 0.0, 0.0, 0.0,
                                  0.0, 1.0, 0.0, 0.0,
                                  0.0, 0.0, 1.0, 0.0,
                                  0.0, 0.0, 0.0, 1.0};
    if (transform.isIdentity()) return matrix;
    if (width <= 0 || height <= 0) return matrix;

    const double aspect = static_cast<double>(width) / static_cast<double>(height);
    const double angle = transform.rotationDegrees * 3.14159265358979323846 / 180.0;
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    const double reflection = transform.reflected ? -1.0 : 1.0;

    // D^-1 * (S * R) * D expands to the following; the 1/aspect and aspect
    // factors cancel the anisotropic scaling exactly.
    matrix[0] = cosine;
    matrix[1] = -sine / aspect;
    matrix[4] = reflection * sine * aspect;
    matrix[5] = reflection * cosine;
    return matrix;
}

/**
 * @brief Maps a displayed pixel delta back to the untransformed pixel delta.
 * @details Applies the pixel-space inverse `R(-angle) * S`; a reflected axis is
 *          inverted before the rotation. Pixel space is isotropic, so no
 *          viewport size participates: rotating the image is a true rotation,
 *          which is what keeps a square grid square on a non-square viewport.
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
 * @details Pixel space is isotropic, so the inverse is exact for any viewport
 *          shape and needs no window size.
 */
[[nodiscard]] inline Delta displayedDeltaToUntransformed(const Transform& transform,
                                                         const double dx,
                                                         const double dy) noexcept
{
    return fromScreenSpace(transform, {dx, dy});
}

/**
 * @brief Converts a displayed pixel position as if it were a delta about a center.
 * @details Spin compares two pointer angles about the viewport center, so only the
 *          offset from the center may be transformed; the center itself is fixed.
 */
[[nodiscard]] inline Delta displayedPointToUntransformed(const Transform& transform,
                                                         const double x,
                                                         const double y,
                                                         const double centerX,
                                                         const double centerY) noexcept
{
    const Delta result = fromScreenSpace(transform, {x - centerX, y - centerY});
    return {centerX + result.x, centerY + result.y};
}
}
