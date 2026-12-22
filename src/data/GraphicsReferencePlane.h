#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>

/** An oriented plane in the same calibrated millimetre coordinates as the source sample. */
class GraphicsReferencePlane final
{
public:
    /**
     * @brief Defines a plane through a point in mm; the normal points to the positive side.
     * @return No plane for a nonfinite point/normal or a zero normal.
     */
    [[nodiscard]] static std::optional<GraphicsReferencePlane> fromPointAndNormal(
        const std::array<double, 3>& pointMm, std::array<double, 3> normal) noexcept
    {
        if (!finite(pointMm)) return std::nullopt;
        const auto unit = normalized(normal);
        return unit ? std::optional<GraphicsReferencePlane>{GraphicsReferencePlane{pointMm, *unit}}
                    : std::nullopt;
    }

    /**
     * @brief Defines the plane through three calibrated points in mm, in pick order.
     * The positive side follows the right-hand rule from (second - first)
     * towards (third - first). Rejects repeated, collinear or numerically
     * indistinguishable directions, and nonfinite or unrepresentable deltas.
     */
    [[nodiscard]] static std::optional<GraphicsReferencePlane> fromThreePoints(
        const std::array<double, 3>& first, const std::array<double, 3>& second,
        const std::array<double, 3>& third) noexcept
    {
        if (!finite(first) || !finite(second) || !finite(third)) return std::nullopt;
        const auto u = normalized({second[0] - first[0], second[1] - first[1], second[2] - first[2]});
        const auto v = normalized({third[0] - first[0], third[1] - first[1], third[2] - first[2]});
        if (!u || !v) return std::nullopt;
        const std::array<double, 3> normal{
            (*u)[1] * (*v)[2] - (*u)[2] * (*v)[1],
            (*u)[2] * (*v)[0] - (*u)[0] * (*v)[2],
            (*u)[0] * (*v)[1] - (*u)[1] * (*v)[0]};
        // Dimensionless: the sine of the angle between unit directions.
        if (std::hypot(normal[0], normal[1], normal[2]) <= 32.0 * std::numeric_limits<double>::epsilon())
            return std::nullopt;
        return fromPointAndNormal(first, normal);
    }

    /**
     * @brief Returns the signed perpendicular distance of a calibrated point, in mm.
     * @return No distance for a nonfinite sample or an unrepresentable result.
     * @note Pixel coordinates, renderer coordinates and unitless inputs do not satisfy this contract.
     */
    [[nodiscard]] std::optional<double> signedDistanceMm(const std::array<double, 3>& pointMm) const noexcept
    {
        if (!finite(pointMm)) return std::nullopt;
        double distance = 0.0;
        for (std::size_t axis = 0; axis != m_normal.size(); ++axis) {
            if (m_normal[axis] != 0.0)
                distance += (pointMm[axis] - m_pointMm[axis]) * m_normal[axis];
        }
        return std::isfinite(distance) ? std::optional<double>{distance} : std::nullopt;
    }

private:
    GraphicsReferencePlane(const std::array<double, 3>& pointMm,
                           const std::array<double, 3>& unitNormal) noexcept
        : m_pointMm(pointMm), m_normal(unitNormal)
    {
    }

    static bool finite(const std::array<double, 3>& point) noexcept
    {
        return std::isfinite(point[0]) && std::isfinite(point[1]) && std::isfinite(point[2]);
    }

    static std::optional<std::array<double, 3>> normalized(std::array<double, 3> value) noexcept
    {
        if (!finite(value)) return std::nullopt;
        const double scale = (std::max)({std::abs(value[0]), std::abs(value[1]), std::abs(value[2])});
        if (scale == 0.0) return std::nullopt;
        // Scale first so large or small finite directions can be normalized.
        for (double& component : value) component /= scale;
        const double length = std::hypot(value[0], value[1], value[2]);
        for (double& component : value) component /= length;
        return value;
    }

    std::array<double, 3> m_pointMm;
    std::array<double, 3> m_normal;
};
