#include "data/GraphicsCpuProjection.h"
#include "engine/GraphicsImageScalar.h"
#include "data/detail/GraphicsProjectionSampling.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace GraphicsCpu {

std::optional<RectangleProjection> projectRectangle(const GraphicsImageReader& image, const RectangleRoi& roi)
{
    if (!graphicsImageHasScalar(image.info) || !image.isValid()) return std::nullopt;
    std::optional<RectangleProjection> result;
    image.visitScalar([&](const auto& values) {
        result = detail::projectRectangleSamples(roi, image.width, image.height, values);
    });
    return result;
}

namespace {
using Vector = GraphicsRangeXY;

struct RangeProjectionAxes
{
    Vector center, horizontal, vertical;
    int column, row;
};

[[nodiscard]] std::optional<Vector> normalized(const Vector& vector, const double minimumLength) noexcept
{
    const double length = std::hypot(vector.x, vector.y);
    if (!std::isfinite(length) || length <= minimumLength) return std::nullopt;
    return Vector{vector.x / length, vector.y / length};
}

[[nodiscard]] std::optional<RangeProjectionAxes> rangeProjectionAxes(
    const GraphicsRangeReader& range, const RectangleRoi& roi, GraphicsLengthUnit outputUnit) noexcept
{
    const auto [centerX, centerY] = detail::rectangleCenter(roi, range.width(), range.height());
    const auto rounded = [](double value, int extent) {
        return static_cast<int>(std::clamp(std::round(value), 0.0, static_cast<double>(extent - 1)));
    };
    const int cx = rounded(centerX, range.width());
    const int cy = rounded(centerY, range.height());
    const auto center = range.physicalXY(cx, cy, outputUnit);
    if (!center) return std::nullopt;

    const auto displacement = [&](int dx, int dy) -> std::optional<Vector> {
        if (const auto next = range.physicalXY(cx + dx, cy + dy, outputUnit))
            return Vector{next.x - center.x, next.y - center.y};
        if (const auto previous = range.physicalXY(cx - dx, cy - dy, outputUnit))
            return Vector{center.x - previous.x, center.y - previous.y};
        return std::nullopt;
    };
    const auto direction = [&](const Vector& pixel) {
        // An even grid has a physical direction for every angle. Rounding the angle to a step between samples would
        // change the axis, although the bins use the actual angle.
        if (range.hasEvenXY())
            if (const auto axis = normalized(range.stepXY(pixel.x, pixel.y, range.lengthUnit()), 0.0)) return *axis;
        const int dx = static_cast<int>(std::round(pixel.x));
        const int dy = static_cast<int>(std::round(pixel.y));
        auto directed = displacement(dx, dy);
        // At a corner neither full diagonal may exist. Compose the same
        // directed grid step from its independently supported components.
        if (!directed && dx != 0 && dy != 0) {
            const auto du = displacement(dx, 0);
            const auto dv = displacement(0, dy);
            if (du && dv) directed = Vector{du->x + dv->x, du->y + dv->y};
        }
        return normalized(directed.value_or(pixel), 1.0e-12).value_or(pixel);
    };

    constexpr double pi = 3.14159265358979323846;
    const double angle = detail::normalizedRectangleAngle(roi.angleDegrees) * (pi / 180.0);
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    return RangeProjectionAxes{center, direction({cosine, sine}), direction({-sine, cosine}), cx, cy};
}
} // namespace

std::optional<RectangleProjection> projectRectangle(const GraphicsRangeReader& range,
    const RangeFrameChannel& field, GraphicsLengthUnit outputUnit, const RectangleRoi& roi)
{
    if (!range) return std::nullopt;
    const auto axes = rangeProjectionAxes(range, roi, outputUnit);
    const bool even = range.hasEvenXY();
    std::optional<RectangleProjection> result;
    range.visit(field, outputUnit, [&](const auto& values) {
        result = detail::projectRectangleSamples(roi, range.width(), range.height(), values,
            axes ? std::optional(outputUnit) : std::nullopt,
            [&](int x, int y) -> Vector {
                // The bins normalize positions to a relative axis, so they get the distance from the center. Adding
                // the absolute origin only to subtract it again would lose precision.
                const auto& [center, horizontal, vertical, column, row] = *axes;
                Vector delta;
                if (even) delta = range.stepXY(x - column, y - row, outputUnit);
                else {
                    const auto position = range.physicalXY(x, y, outputUnit); // NaN if it is missing.
                    delta = {position.x - center.x, position.y - center.y};
                }
                return {delta.x * horizontal.x + delta.y * horizontal.y, delta.x * vertical.x + delta.y * vertical.y};
            });
    });
    return result;
}

} // namespace GraphicsCpu
