#pragma once

/**
 * @file GraphicsPlanarGrid.h
 * @brief Double-precision affine mapping of a logical raster into a physical plane.
 */

#include "GraphicsLengthUnit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>

namespace graphics_frame_detail
{
using PlanarPoint = std::array<double, 2>;

/** Dimensionless bound on the normalized cross product, fixed by the 1.0 contract. */
inline constexpr double kPlanarCollinearityTolerance = 64.0 * std::numeric_limits<double>::epsilon();

[[nodiscard]] inline bool finitePlanarPoint(const PlanarPoint& point) noexcept
{
    return std::isfinite(point[0]) && std::isfinite(point[1]);
}

/**
 * A double fraction and a binary exponent keep intermediate products of finite numbers outside the double range
 * representable, also where long double has the same range as double.
 */
struct PlanarScaled
{
    double fraction = 0.0;
    int exponent = 0;

    [[nodiscard]] static PlanarScaled of(const double value) noexcept
    {
        PlanarScaled result;
        result.fraction = std::frexp(value, &result.exponent);
        return result;
    }

    [[nodiscard]] PlanarScaled normalized() const noexcept
    {
        auto result = of(fraction);
        if (result.fraction != 0.0) result.exponent += exponent;
        return result;
    }

    [[nodiscard]] std::optional<double> value() const noexcept
    {
        const double result = std::scalbn(fraction, exponent);
        if (!std::isfinite(result) || (fraction != 0.0 && result == 0.0)) return std::nullopt;
        return result;
    }
};
[[nodiscard]] inline PlanarScaled operator+(PlanarScaled a, PlanarScaled b) noexcept
{
    if (a.fraction == 0.0) return b;
    if (b.fraction == 0.0) return a;
    if (a.exponent < b.exponent) std::swap(a, b);
    return PlanarScaled{a.fraction + std::scalbn(b.fraction, b.exponent - a.exponent), a.exponent}.normalized();
}
[[nodiscard]] inline PlanarScaled operator-(PlanarScaled a, PlanarScaled b) noexcept
{
    b.fraction = -b.fraction;
    return a + b;
}
[[nodiscard]] inline PlanarScaled operator*(const PlanarScaled a, const PlanarScaled b) noexcept
{
    return PlanarScaled{a.fraction * b.fraction, a.exponent + b.exponent}.normalized();
}
[[nodiscard]] inline PlanarScaled operator/(const PlanarScaled a, const PlanarScaled b) noexcept
{
    return PlanarScaled{a.fraction / b.fraction, a.exponent - b.exponent}.normalized();
}

/** Combine opposite large terms before adding a small remaining term, or add small same-sign terms first. */
[[nodiscard]] inline PlanarScaled sumPlanarTerms(PlanarScaled a, PlanarScaled b, PlanarScaled c) noexcept
{
    std::array<PlanarScaled, 3> terms{a,b,c};
    std::sort(terms.begin(), terms.end(), [](const PlanarScaled left, const PlanarScaled right) {
        if (left.fraction == 0.0 || right.fraction == 0.0)
            return left.fraction != 0.0 && right.fraction == 0.0;
        return left.exponent == right.exponent ? std::abs(left.fraction) > std::abs(right.fraction)
            : left.exponent > right.exponent;
    });
    const auto opposite = [](const PlanarScaled x, const PlanarScaled y) {
        return x.fraction != 0.0 && y.fraction != 0.0 && std::signbit(x.fraction) != std::signbit(y.fraction);
    };
    if (opposite(terms[0], terms[1])) return terms[0] + terms[1] + terms[2];
    if (opposite(terms[0], terms[2])) return terms[0] + terms[2] + terms[1];
    return terms[2] + terms[1] + terms[0];
}

struct PlanarDirection
{
    PlanarPoint unit{};
    PlanarScaled magnitude;
};

[[nodiscard]] inline std::optional<PlanarDirection> normalizedPlanarDirection(const PlanarPoint& step) noexcept
{
    if (!finitePlanarPoint(step)) return std::nullopt;
    const double scale = (std::max)(std::abs(step[0]), std::abs(step[1]));
    if (scale == 0.0) return std::nullopt;
    const PlanarPoint scaled{step[0] / scale, step[1] / scale};
    const double norm = std::hypot(scaled[0], scaled[1]);
    return PlanarDirection{{scaled[0] / norm, scaled[1] / norm}, PlanarScaled::of(scale) * PlanarScaled::of(norm)};
}

[[nodiscard]] inline double planarCross(const PlanarPoint& a, const PlanarPoint& b) noexcept
{
    return a[0] * b[1] - a[1] * b[0];
}

struct PlanarBasis
{
    PlanarDirection column, row;
    double cross;
};

[[nodiscard]] inline std::optional<PlanarBasis> planarBasis(const PlanarPoint& origin, const PlanarPoint& column,
                                                           const PlanarPoint& row) noexcept
{
    if (!finitePlanarPoint(origin)) return std::nullopt;
    const auto c = normalizedPlanarDirection(column);
    const auto r = normalizedPlanarDirection(row);
    if (!c || !r) return std::nullopt;
    const double cross = planarCross(c->unit, r->unit);
    if (std::abs(cross) <= kPlanarCollinearityTolerance) return std::nullopt;
    return PlanarBasis{*c, *r, cross};
}

[[nodiscard]] inline bool validPlanarBasis(const PlanarPoint& origin, const PlanarPoint& column,
                                           const PlanarPoint& row) noexcept
{
    return planarBasis(origin, column, row).has_value();
}

[[nodiscard]] constexpr bool knownPhysicalLengthUnit(const GraphicsLengthUnit unit) noexcept
{
    return unit == GraphicsLengthUnit::Millimeter || unit == GraphicsLengthUnit::Micrometer
        || unit == GraphicsLengthUnit::Nanometer;
}
} // namespace graphics_frame_detail

/**
 * An affine physical grid. origin is the center of pixel (0,0), and the two steps
 * express one column or one row in lengthUnit. The default is not a calibration.
 */
struct GraphicsPlanarGrid
{
    using Point = std::array<double, 2>;

    Point origin{};
    Point columnStep{};
    Point rowStep{};
    GraphicsLengthUnit lengthUnit = GraphicsLengthUnit::Unspecified;

    [[nodiscard]] bool isValid() const noexcept
    {
        return graphics_frame_detail::knownPhysicalLengthUnit(lengthUnit)
            && graphics_frame_detail::validPlanarBasis(origin, columnStep, rowStep);
    }

    /** Physical point of a (possibly fractional) pixel-center coordinate. Not clipped to a raster. */
    [[nodiscard]] std::optional<Point> physicalAt(const Point& pixel) const noexcept
    {
        if (!isValid() || !graphics_frame_detail::finitePlanarPoint(pixel)) return std::nullopt;
        return mapped(pixel, origin);
    }

    /** Inverse of physicalAt(), in pixel-center coordinates. */
    [[nodiscard]] std::optional<Point> pixelAt(const Point& physical) const noexcept
    {
        using namespace graphics_frame_detail;
        if (!knownPhysicalLengthUnit(lengthUnit) || !finitePlanarPoint(physical)) return std::nullopt;
        const auto basis = planarBasis(origin, columnStep, rowStep);
        if (!basis) return std::nullopt;
        const auto x = PlanarScaled::of(physical[0]) - PlanarScaled::of(origin[0]);
        const auto y = PlanarScaled::of(physical[1]) - PlanarScaled::of(origin[1]);
        const auto cross = PlanarScaled::of(basis->cross);
        const auto& c = basis->column;
        const auto& r = basis->row;
        const auto column = ((x * PlanarScaled::of(r.unit[1]) - y * PlanarScaled::of(r.unit[0]))
            / (cross * c.magnitude)).value();
        const auto row = ((y * PlanarScaled::of(c.unit[0]) - x * PlanarScaled::of(c.unit[1]))
            / (cross * r.magnitude)).value();
        if (!column || !row) return std::nullopt;
        return Point{*column, *row};
    }

    /** Distance of two pixel-center coordinates in lengthUnit, without rounding their absolute positions first. */
    [[nodiscard]] std::optional<double> distance(const Point& a, const Point& b) const noexcept
    {
        using namespace graphics_frame_detail;
        if (!isValid() || !finitePlanarPoint(a) || !finitePlanarPoint(b)) return std::nullopt;
        const auto c = PlanarScaled::of(b[0]) - PlanarScaled::of(a[0]);
        const auto r = PlanarScaled::of(b[1]) - PlanarScaled::of(a[1]);
        const auto x = c * PlanarScaled::of(columnStep[0]) + r * PlanarScaled::of(rowStep[0]);
        const auto y = c * PlanarScaled::of(columnStep[1]) + r * PlanarScaled::of(rowStep[1]);
        // The smaller displacement may be beneath the double range yet the distance is representable.
        const int exponent = (std::max)(x.fraction == 0.0 ? y.exponent : x.exponent,
                                       y.fraction == 0.0 ? x.exponent : y.exponent);
        return PlanarScaled{std::hypot(std::scalbn(x.fraction, x.exponent - exponent),
                                      std::scalbn(y.fraction, y.exponent - exponent)), exponent}.normalized().value();
    }

    /** Area of a region expressed in square pixels, returned in lengthUnit squared. */
    [[nodiscard]] std::optional<double> area(const double squarePixels = 1.0) const noexcept
    {
        using namespace graphics_frame_detail;
        if (!knownPhysicalLengthUnit(lengthUnit) || !std::isfinite(squarePixels) || squarePixels < 0.0)
            return std::nullopt;
        const auto basis = planarBasis(origin, columnStep, rowStep);
        if (!basis) return std::nullopt;
        return (PlanarScaled::of(squarePixels) * PlanarScaled::of(std::abs(basis->cross))
            * basis->column.magnitude * basis->row.magnitude).value();
    }

    /**
     * Compose a new raster's pixel-center coordinates with this grid. Its (0,0) maps to oldOrigin,
     * and its column/row steps are old pixel-coordinate displacements. For a crop these are
     * (1,0),(0,1); for a horizontal flip oldOrigin is (width-1,0) and column is (-1,0).
     */
    [[nodiscard]] std::optional<GraphicsPlanarGrid> reindexed(const Point& oldOrigin, const Point& oldColumn,
                                                             const Point& oldRow) const noexcept
    {
        if (!graphics_frame_detail::finitePlanarPoint(oldColumn) || !graphics_frame_detail::finitePlanarPoint(oldRow))
            return std::nullopt;
        const auto o = physicalAt(oldOrigin);
        if (!o) return std::nullopt;
        const auto c = mapped(oldColumn, {});
        const auto r = mapped(oldRow, {});
        if (!c || !r) return std::nullopt;
        const GraphicsPlanarGrid result{*o, *c, *r, lengthUnit};
        return result.isValid() ? std::optional<GraphicsPlanarGrid>(result) : std::nullopt;
    }

private:
    [[nodiscard]] std::optional<Point> mapped(const Point& pixel, const Point& offset) const noexcept
    {
        using graphics_frame_detail::PlanarScaled;
        Point result{};
        for (std::size_t axis = 0; axis != result.size(); ++axis)
        {
            const auto value = graphics_frame_detail::sumPlanarTerms(
                PlanarScaled::of(pixel[0]) * PlanarScaled::of(columnStep[axis]),
                PlanarScaled::of(pixel[1]) * PlanarScaled::of(rowStep[axis]),
                PlanarScaled::of(offset[axis])).value();
            if (!value) return std::nullopt;
            result[axis] = *value;
        }
        return result;
    }
};
