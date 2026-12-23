#pragma once

#include "graphics/data/GraphicsData.h"

#include <array>
#include <cstddef>

namespace GraphicsRangeGeometry::detail
{
/**
 * Calibrated sample coordinates in millimetres without the Float32 rounding of
 * the public accessors. Pixel-grid X/Y are the column and row.
 */
struct RangeCoordinateAccess
{
    static std::array<double, 3> at(const RangeFrame& frame, const std::size_t sample)
    {
        constexpr auto unit = GraphicsLengthUnit::Millimeter;
        const auto columns = static_cast<std::size_t>(frame.width);
        const auto x = static_cast<int>(sample % columns), y = static_cast<int>(sample / columns);
        return {frame.usesPixelGridXY() ? double(x) : frame.precisePhysicalXAt(sample, x, unit),
                frame.usesPixelGridXY() ? double(y) : frame.precisePhysicalYAt(sample, y, unit),
                frame.precisePhysicalZAt(sample, unit)};
    }
};
}
