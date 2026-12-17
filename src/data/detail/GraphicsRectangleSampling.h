#pragma once

#include "data/GraphicsCpuProcessing.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace GraphicsCpu::detail {

[[nodiscard]] inline std::pair<double, double> rectangleCenter(
    const RectangleRoi& roi, int width, int height) noexcept
{
    if (std::isfinite(roi.centerX) && std::isfinite(roi.centerY) && roi.width > 0.0 && roi.height > 0.0)
        return {roi.centerX, roi.centerY};
    return {(static_cast<double>(width) - 1.0) / 2.0, (static_cast<double>(height) - 1.0) / 2.0};
}

[[nodiscard]] inline double rectangleExtent(double extent, int fallback) noexcept
{
    return std::isfinite(extent) && extent > 0.0 ? extent : static_cast<double>(fallback);
}

[[nodiscard]] inline double normalizedRectangleAngle(double degrees) noexcept
{
    if (!std::isfinite(degrees)) return 0.0;
    double angle = std::fmod(degrees + 180.0, 360.0);
    if (angle < 0.0) angle += 360.0;
    return angle - 180.0;
}

[[nodiscard]] inline int rectangleSlots(double extent) noexcept
{
    constexpr int maxSlots = (std::numeric_limits<int>::max)();
    return static_cast<int>(std::clamp(std::ceil(extent), 1.0, static_cast<double>(maxSlots)));
}

[[nodiscard]] inline int rectangleSlot(double local, double halfExtent, int slotCount) noexcept
{
    return static_cast<int>(std::clamp(std::floor(local + halfExtent), 0.0, static_cast<double>(slotCount - 1)));
}

// No intermediate index list or sample buffer. Keep the existing row-major
// order and epsilon so both the old adapters and the native reducer observe
// identical pixel centers and Welford accumulation order.
template <typename Callback>
void visitRectangleSamples(const RectangleRoi& roi, int width, int height, Callback&& callback)
{
    if (width <= 0 || height <= 0) return;
    const auto [centerX, centerY] = rectangleCenter(roi, width, height);
    const double rectangleWidth = rectangleExtent(roi.width, width);
    const double rectangleHeight = rectangleExtent(roi.height, height);
    constexpr double pi = 3.14159265358979323846;
    const double angle = normalizedRectangleAngle(roi.angleDegrees) * (pi / 180.0);
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    const double halfWidth = rectangleWidth / 2.0;
    const double halfHeight = rectangleHeight / 2.0;
    const int columnCount = rectangleSlots(rectangleWidth);
    const int rowCount = rectangleSlots(rectangleHeight);
    constexpr double tolerance = 1.0e-9;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const double deltaX = static_cast<double>(x) - centerX;
            const double deltaY = static_cast<double>(y) - centerY;
            const double localX = deltaX * cosine + deltaY * sine;
            const double localY = -deltaX * sine + deltaY * cosine;
            if (!(std::abs(localX) <= halfWidth + tolerance && std::abs(localY) <= halfHeight + tolerance))
                continue;
            callback(x, y, rectangleSlot(localX, halfWidth, columnCount),
                           rectangleSlot(localY, halfHeight, rowCount));
        }
    }
}

} // namespace GraphicsCpu::detail
