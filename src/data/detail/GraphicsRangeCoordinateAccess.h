#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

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

    // Relative XY for an affine grid, without subtracting rounded absolute
    // world coordinates. The caller supplies the row/column displacement.
    [[nodiscard]] static std::array<double, 2> affineXYDelta(
        const RangeFrame& frame, double columns, double rows, GraphicsLengthUnit outputUnit) noexcept
    {
        return {convertGraphicsLength(columns * frame.xScale + rows * frame.xRowStep,
                                      frame.lengthUnit, outputUnit),
                convertGraphicsLength(columns * frame.yColumnStep + rows * frame.yScale,
                                      frame.lengthUnit, outputUnit)};
    }

    [[nodiscard]] static double xAt(const RangeFrame& frame, const std::size_t sample,
                                    const int x, const GraphicsLengthUnit outputUnit)
    {
        return frame.precisePhysicalXAt(sample, x, outputUnit);
    }

    [[nodiscard]] static double yAt(const RangeFrame& frame, const std::size_t sample,
                                    const int y, const GraphicsLengthUnit outputUnit)
    {
        return frame.precisePhysicalYAt(sample, y, outputUnit);
    }

    [[nodiscard]] static double zAt(const RangeFrame& frame, const std::size_t sample,
                                    const GraphicsLengthUnit outputUnit)
    {
        return frame.precisePhysicalZAt(sample, outputUnit);
    }
};
}
