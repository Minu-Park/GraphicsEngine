#include "data/GraphicsCpuProjection.h"
#include "data/detail/GraphicsNativeScalarSampling.h"
#include "data/detail/GraphicsProjectionSampling.h"
#include "data/detail/GraphicsRangeSampling.h"

namespace GraphicsCpu {

std::optional<RectangleProjection> projectRectangle(const GraphicsImage& image, const RectangleRoi& roi)
{
    if (!graphicsImageHasScalar(image.pixelFormat) || !image.isValid()) return std::nullopt;
    return detail::projectRectangleSamples(roi, image.width, image.height,
        [&image](int x, int y) { return detail::nativeScalarValueAt(image, x, y); });
}

namespace {
struct RangeProjectionAxes
{
    detail::RangePhysicalPoint center, horizontal, vertical;
    int column, row;
};

[[nodiscard]] std::optional<RangeProjectionAxes> rangeProjectionAxes(
    const RangeFrame& frame, const RectangleRoi& roi, GraphicsLengthUnit outputUnit) noexcept
{
    if (!frame.hasPhysicalXY()) return std::nullopt;

    const auto [centerX, centerY] = detail::rectangleCenter(roi, frame.width, frame.height);
    const auto rounded = [](double value, int extent) {
        return static_cast<int>(std::clamp(std::round(value), 0.0, static_cast<double>(extent - 1)));
    };
    const int cx = rounded(centerX, frame.width);
    const int cy = rounded(centerY, frame.height);
    const auto at = [&](int x, int y) {
        if (x < 0 || x >= frame.width || y < 0 || y >= frame.height)
            return std::optional<detail::RangePhysicalPoint>{};
        return detail::rangePhysicalXYAt(frame, x, y, outputUnit);
    };
    const auto center = at(cx, cy);
    if (!center) return std::nullopt;

    const auto displacement = [&](int dx, int dy) -> std::optional<detail::RangePhysicalPoint> {
        if (const auto next = at(cx + dx, cy + dy))
            return detail::RangePhysicalPoint{next->x - center->x, next->y - center->y};
        if (const auto previous = at(cx - dx, cy - dy))
            return detail::RangePhysicalPoint{center->x - previous->x, center->y - previous->y};
        return std::nullopt;
    };
    const auto direction = [&](detail::RangePhysicalPoint pixel) {
        if (frame.hasAffinePhysicalXY()) {
            const auto delta = GraphicsRangeGeometry::detail::RangeCoordinateAccess::affineXYDelta(
                frame, pixel.x, pixel.y, outputUnit);
            const double length = std::hypot(delta[0], delta[1]);
            if (std::isfinite(length) && length > 0.0)
                return detail::RangePhysicalPoint{delta[0] / length, delta[1] / length};
        }
        if (frame.xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical
            && frame.xValues.empty() && frame.yValues.empty()) {
            // A uniform calibration knows the continuous physical grid
            // directions; rounding the ROI angle to an integer step changes
            // the physical axis, even though the bins use the actual angle.
            const detail::RangePhysicalPoint axis{frame.xScale * pixel.x, frame.yScale * pixel.y};
            const double length = std::hypot(axis.x, axis.y);
            if (std::isfinite(length) && length > 0.0)
                return detail::RangePhysicalPoint{axis.x / length, axis.y / length};
        }
        const int dx = static_cast<int>(std::round(pixel.x));
        const int dy = static_cast<int>(std::round(pixel.y));
        auto directed = displacement(dx, dy);
        // At a corner neither full diagonal may exist. Compose the same
        // directed grid step from its independently supported components.
        if (!directed && dx != 0 && dy != 0) {
            const auto du = displacement(dx, 0);
            const auto dv = displacement(0, dy);
            if (du && dv)
                directed = detail::RangePhysicalPoint{du->x + dv->x, du->y + dv->y};
        }
        const auto axis = directed.value_or(pixel);
        const double length = std::hypot(axis.x, axis.y);
        if (!std::isfinite(length) || length <= 1.0e-12) return pixel;
        return detail::RangePhysicalPoint{axis.x / length, axis.y / length};
    };

    constexpr double pi = 3.14159265358979323846;
    const double angle = detail::normalizedRectangleAngle(roi.angleDegrees) * (pi / 180.0);
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    return RangeProjectionAxes{*center, direction({cosine, sine}), direction({-sine, cosine}), cx, cy};
}
} // namespace

std::optional<RectangleProjection> projectRectangle(const RangeFrame& frame,
    RangeFrameChannel field, GraphicsLengthUnit outputUnit, const RectangleRoi& roi)
{
    if (!frame.isValid()) return std::nullopt;
    const auto axes = rangeProjectionAxes(frame, roi, outputUnit);
    const bool affine = frame.hasAffinePhysicalXY();
    return detail::projectRectangleSamples(roi, frame.width, frame.height,
        [&](int x, int y) {
            return detail::rangeValueAt(frame, field, x, y, outputUnit).value_or(detail::missingProjectionValue());
        },
        axes ? std::optional(outputUnit) : std::nullopt,
        [&](int x, int y) -> std::pair<double, double> {
            const auto& [center, horizontal, vertical, column, row] = *axes;
            if (affine) {
                // The bin reducer normalizes to a relative axis. Adding the
                // absolute origin only to subtract it again loses precision.
                const auto delta = GraphicsRangeGeometry::detail::RangeCoordinateAccess::affineXYDelta(
                    frame, x - column, y - row, outputUnit);
                return {delta[0] * horizontal.x + delta[1] * horizontal.y,
                        delta[0] * vertical.x + delta[1] * vertical.y};
            }
            const auto sample = detail::rangePhysicalXYAt(frame, x, y, outputUnit);
            if (!sample) return {detail::missingProjectionValue(), detail::missingProjectionValue()};
            const double dx = sample->x - center.x;
            const double dy = sample->y - center.y;
            return {center.x + dx * horizontal.x + dy * horizontal.y,
                    center.y + dx * vertical.x + dy * vertical.y};
        });
}

} // namespace GraphicsCpu
