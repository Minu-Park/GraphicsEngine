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

#include "data/GraphicsRangeReader.h"

#include <array>
#include <cmath>
#include <optional>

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
 * @brief Orthonormal camera axes in world space.
 * @details Derived from a look direction and an up vector, the same inputs a
 *          producer hint supplies, so a projection can be composed without a live
 *          `vtkCamera`.
 */
struct CameraBasis
{
    std::array<double, 3> right{1.0, 0.0, 0.0};
    std::array<double, 3> up{0.0, 1.0, 0.0};
    bool valid = false;
};

/** @brief Builds the camera axes for a look direction and up vector. */
[[nodiscard]] inline CameraBasis cameraBasis(const std::array<double, 3>& lookDirection,
                                            const std::array<double, 3>& viewUp) noexcept
{
    const auto normalize = [](const std::array<double, 3>& v, std::array<double, 3>& out)
    {
        const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!std::isfinite(length) || length <= 0.0) return false;
        out = {v[0] / length, v[1] / length, v[2] / length};
        return true;
    };
    std::array<double, 3> look{}, up{};
    if (!normalize(lookDirection, look) || !normalize(viewUp, up)) return {};

    CameraBasis basis;
    basis.right = {look[1] * up[2] - look[2] * up[1],
                   look[2] * up[0] - look[0] * up[2],
                   look[0] * up[1] - look[1] * up[0]};
    std::array<double, 3> right{};
    if (!normalize(basis.right, right)) return {};
    basis.right = right;
    basis.up = {right[1] * look[2] - right[2] * look[1],
                right[2] * look[0] - right[0] * look[2],
                right[0] * look[1] - right[1] * look[0]};
    basis.valid = true;
    return basis;
}

/**
 * @brief Screen rotation and reflection that put a grid's axes onto the 2D layout.
 * @param columnDirection World direction in which grid columns increase.
 * @param rowDirection World direction in which grid rows increase.
 * @param basis Camera axes the vectors are viewed along.
 * @details Columns must end up running right and rows downward, matching Range2D.
 *          Composing through the camera means the result is correct for any camera
 *          orientation, including a producer hint whose `viewUp` already flips an
 *          axis: that case simply yields the identity instead of a double flip.
 */
[[nodiscard]] inline Transform gridTransformThroughCamera(const std::array<double, 3>& columnDirection,
                                                          const std::array<double, 3>& rowDirection,
                                                          const CameraBasis& basis) noexcept
{
    if (!basis.valid) return {};
    const auto dot = [](const std::array<double, 3>& a, const std::array<double, 3>& b)
    {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    // Screen-space directions of the grid axes on this camera.
    const double columnX = dot(columnDirection, basis.right);
    const double columnY = dot(columnDirection, basis.up);
    const double rowX = dot(rowDirection, basis.right);
    const double rowY = dot(rowDirection, basis.up);
    if (!std::isfinite(columnX) || !std::isfinite(columnY)
        || !std::isfinite(rowX) || !std::isfinite(rowY))
    {
        return {};
    }
    if (columnX * columnX + columnY * columnY <= 0.0) return {};

    // Rotate the column axis onto screen +X, then reflect only if rows ended up
    // pointing up instead of down.
    // From +0, so that a reversed axis is always half a turn and never minus half a turn.
    const double rotation = std::atan2(0.0 - columnY, columnX) * 180.0 / 3.14159265358979323846;
    const double angle = rotation * 3.14159265358979323846 / 180.0;
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    const double rotatedRowY = rowX * sine + rowY * cosine;
    if (std::abs(rotatedRowY) <= 1.0e-12) return {rotation, false};
    return {rotation, rotatedRowY > 0.0};
}

/** World directions in which the columns and the rows of a grid increase; zero for an axis without an extent. */
struct GridDirections
{
    std::array<double, 3> column{};
    std::array<double, 3> row{};
};

/**
 * @brief Returns the directions of a grid in X and Y, or nothing if they are not usable.
 * @details Without physical coordinates the column and the row are the world X and Y. An explicit grid uses the edges
 *          of the grid, so that a distorted one is presented by its overall orientation; another corner is tried when a
 *          position is unusable. The missing direction of a single row or column is perpendicular to the other one.
 */
[[nodiscard]] inline std::optional<GridDirections> gridDirections(const GraphicsRangeReader& range) noexcept
{
    using Direction = std::optional<std::array<double, 3>>;
    if (!range) return std::nullopt;
    if (!range.hasPhysicalXY()) return GridDirections{{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}};
    const auto unit = range.lengthUnit();
    const auto direction = [](const std::array<double, 2>& step) -> Direction {
        const double length = std::hypot(step[0], step[1]);
        if (!std::isfinite(length) || length == 0.0) return std::nullopt;
        return std::array<double, 3>{step[0] / length, step[1] / length, 0.0};
    };
    const auto cross = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return a[0] * b[1] - a[1] * b[0];
    };
    if (range.hasEvenXY())
    {
        const auto column = direction(range.stepXY(1.0, 0.0, unit));
        const auto row = direction(range.stepXY(0.0, 1.0, unit));
        if (!column || !row || cross(*column, *row) == 0.0) return std::nullopt;
        return GridDirections{*column, *row};
    }

    const int lastColumn = range.width() - 1;
    const int lastRow = range.height() - 1;
    const auto edge = [&](const int x0, const int y0, const int x1, const int y1) -> Direction {
        const auto from = range.physicalXY(x0, y0, unit);
        const auto to = range.physicalXY(x1, y1, unit);
        if (!from || !to) return std::nullopt;
        return direction({(*to)[0] - (*from)[0], (*to)[1] - (*from)[1]});
    };
    if (lastColumn == 0)
    {
        const auto row = edge(0, 0, 0, lastRow);
        if (!row) return std::nullopt;
        return GridDirections{{(*row)[1], -(*row)[0], 0.0}, *row};
    }
    for (const int y : {0, lastRow})
    {
        const auto column = edge(0, y, lastColumn, y);
        if (!column) continue;
        if (lastRow == 0) return GridDirections{*column, {-(*column)[1], (*column)[0], 0.0}};
        for (const int x : {0, lastColumn})
        {
            const auto row = edge(x, 0, x, lastRow);
            if (row && cross(*column, *row) != 0.0) return GridDirections{*column, *row};
        }
    }
    return std::nullopt;
}

/**
 * @brief Returns the screen rotation and reflection that place a grid like its 2D view.
 * @details Columns increase to the right and rows increase downward, matching
 *          Range2D and image presentation. Only the orientation on the screen is
 *          corrected; a rotated or sheared grid keeps its geometric distortion.
 *          A grid without usable directions is left untouched.
 */
[[nodiscard]] inline Transform gridTransformThroughCamera(const GraphicsRangeReader& range,
                                                          const CameraBasis& basis) noexcept
{
    const auto grid = gridDirections(range);
    return grid ? gridTransformThroughCamera(grid->column, grid->row, basis) : Transform{};
}

/** @brief The transform for a camera that looks along the height with X to the right. */
[[nodiscard]] inline Transform sourceGridTransform(const RangeFrame& range)
{
    CameraBasis basis;
    basis.valid = true;
    return gridTransformThroughCamera(GraphicsRangeReader(range), basis);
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
