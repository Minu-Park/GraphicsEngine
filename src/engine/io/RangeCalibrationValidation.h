#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <cmath>
#include <limits>

/** @brief Shared calibration checks for stored and imported RangeFrame data. */
namespace GraphicsRangeCalibration
{
[[nodiscard]] inline bool isValid(const RangeFrame& frame) noexcept
{
    const auto finite = [](const double value) { return std::isfinite(value); };
    if (!finite(frame.xScale) || !finite(frame.yScale) || !finite(frame.zScale)
        || !finite(frame.xOffset) || !finite(frame.yOffset) || !finite(frame.zOffset))
    {
        return false;
    }
    const bool usesXYScale = frame.xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical
        && frame.xValues.empty() && frame.yValues.empty();
    if (usesXYScale)
    {
        const double minimum = (std::numeric_limits<double>::min)();
        if (!(std::fabs(frame.xScale) >= minimum) || !(std::fabs(frame.yScale) >= minimum))
        {
            return false;
        }
    }
    return true;
}
} // namespace GraphicsRangeCalibration
