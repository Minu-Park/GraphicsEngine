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
};

[[nodiscard]] std::optional<RangeProjectionAxes> rangeProjectionAxes(
    const RangeFrame& frame, const RectangleRoi& roi, GraphicsLengthUnit outputUnit) noexcept
{
    if (!frame.hasPhysicalXY()) return std::nullopt;

    const auto [centerX, centerY] = detail::rectangleCenter(roi, frame.width, frame.height);
    const auto rounded = [](double value, int extent) {
        return static_cast<int>(std::clamp(std::round(value), 0.0, static_cast<double>(extent - 1)));
    };
    const auto at = [&](double x, double y) {
        return detail::rangePhysicalXYAt(frame, rounded(x, frame.width), rounded(y, frame.height), outputUnit);
    };
    const auto center = at(centerX, centerY);
    if (!center) return std::nullopt;

    const auto direction = [&](detail::RangePhysicalPoint pixel) {
        const double forwardX = centerX + pixel.x;
        const double forwardY = centerY + pixel.y;
        // At a grid boundary a forward step can clamp to the center. Use
        // the opposite neighbor then reverse its delta to keep the ROI direction.
        const bool clampedToCenter = rounded(forwardX, frame.width) == rounded(centerX, frame.width)
            && rounded(forwardY, frame.height) == rounded(centerY, frame.height);
        const auto neighbor = clampedToCenter ? at(centerX - pixel.x, centerY - pixel.y) : at(forwardX, forwardY);
        const double sign = clampedToCenter ? -1.0 : 1.0;
        const auto axis = neighbor
            ? detail::RangePhysicalPoint{sign * (neighbor->x - center->x), sign * (neighbor->y - center->y)}
            : pixel;
        const double length = std::hypot(axis.x, axis.y);
        if (!std::isfinite(length) || length <= 1.0e-12) return pixel;
        return detail::RangePhysicalPoint{axis.x / length, axis.y / length};
    };

    constexpr double pi = 3.14159265358979323846;
    const double angle = detail::normalizedRectangleAngle(roi.angleDegrees) * (pi / 180.0);
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    return RangeProjectionAxes{*center, direction({cosine, sine}), direction({-sine, cosine})};
}
} // namespace

std::optional<RectangleProjection> projectRectangle(const RangeFrame& frame,
    RangeFrameChannel field, GraphicsLengthUnit outputUnit, const RectangleRoi& roi)
{
    if (!frame.isValid()) return std::nullopt;
    const auto axes = rangeProjectionAxes(frame, roi, outputUnit);
    return detail::projectRectangleSamples(roi, frame.width, frame.height,
        [&](int x, int y) {
            return detail::rangeValueAt(frame, field, x, y, outputUnit).value_or(detail::missingProjectionValue());
        },
        axes ? std::optional(outputUnit) : std::nullopt,
        [&](int x, int y) -> std::pair<double, double> {
            const auto sample = detail::rangePhysicalXYAt(frame, x, y, outputUnit);
            if (!sample) return {detail::missingProjectionValue(), detail::missingProjectionValue()};
            const auto& [center, horizontal, vertical] = *axes;
            const double dx = sample->x - center.x;
            const double dy = sample->y - center.y;
            return {center.x + dx * horizontal.x + dy * horizontal.y,
                    center.y + dx * vertical.x + dy * vertical.y};
        });
}

} // namespace GraphicsCpu
