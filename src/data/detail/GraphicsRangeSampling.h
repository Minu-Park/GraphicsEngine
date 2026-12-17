#pragma once

#include "data/GraphicsCpuProcessing.h"

#include <cmath>
#include <optional>

namespace GraphicsCpu::detail {

[[nodiscard]] inline std::optional<double> rangeValueAt(const RangeFrame& frame,
    RangeField field, int x, int y, GraphicsLengthUnit outputUnit) noexcept
{
    if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) return std::nullopt;
    const auto index = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width)
        + static_cast<std::size_t>(x);
    switch (field) {
    case RangeField::Range:
        if (frame.rangeSampleIsValid(index)) {
            const float value = frame.physicalZAt(index, outputUnit);
            if (std::isfinite(value)) return static_cast<double>(value);
        }
        break;
    case RangeField::Intensity:
        if (frame.intensitySampleIsValid(index)) return static_cast<double>(frame.intensity[index]);
        break;
    case RangeField::Confidence:
        if (frame.confidenceSampleIsValid(index)) return static_cast<double>(frame.confidence[index]);
        break;
    }
    return std::nullopt;
}

} // namespace GraphicsCpu::detail
