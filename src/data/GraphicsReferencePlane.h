#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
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
        if (!finite(pointMm) || !finite(normal)) return std::nullopt;
        const double scale = (std::max)({std::abs(normal[0]), std::abs(normal[1]), std::abs(normal[2])});
        if (scale == 0.0) return std::nullopt;
        // Scale first so even very large or small finite normals can be normalized.
        for (double& component : normal) component /= scale;
        const double length = std::hypot(normal[0], normal[1], normal[2]);
        for (double& component : normal) component /= length;
        return GraphicsReferencePlane{pointMm, normal};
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

    std::array<double, 3> m_pointMm;
    std::array<double, 3> m_normal;
};
