#pragma once

#include <GraphicsEngine/GraphicsFrame.h>
#include "data/detail/GraphicsRangeCoordinateAccess.h"

#include <cmath>
#include <optional>

namespace GraphicsCpu::detail {

struct RangePhysicalPoint { double x, y; };

// Physical XY is independent of the selected field and its validity mask.
[[nodiscard]] inline std::optional<RangePhysicalPoint> rangePhysicalXYAt(
    const RangeFrame& frame, int x, int y, GraphicsLengthUnit outputUnit) noexcept
{
    if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) return std::nullopt;
    const auto index = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width)
        + static_cast<std::size_t>(x);
    const double px = GraphicsRangeGeometry::detail::RangeCoordinateAccess::xAt(
        frame, index, x, outputUnit);
    const double py = GraphicsRangeGeometry::detail::RangeCoordinateAccess::yAt(
        frame, index, y, outputUnit);
    if (!std::isfinite(px) || !std::isfinite(py)) return std::nullopt;
    return RangePhysicalPoint{px, py};
}

[[nodiscard]] inline std::optional<double> rangeValueAt(const RangeFrame& frame,
    RangeFrameChannel field, int x, int y, GraphicsLengthUnit outputUnit) noexcept
{
    if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) return std::nullopt;
    const auto index = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width)
        + static_cast<std::size_t>(x);
    switch (field) {
    case RangeFrameChannel::Range:
        if (frame.rangeSampleIsValid(index)) {
            const double value = GraphicsRangeGeometry::detail::RangeCoordinateAccess::zAt(
                frame, index, outputUnit);
            if (std::isfinite(value)) return value;
        }
        break;
    case RangeFrameChannel::Intensity:
        if (frame.intensitySampleIsValid(index)) return static_cast<double>(frame.intensity[index]);
        break;
    case RangeFrameChannel::Confidence:
        if (frame.confidenceSampleIsValid(index)) return static_cast<double>(frame.confidence[index]);
        break;
    }
    return std::nullopt;
}

} // namespace GraphicsCpu::detail
