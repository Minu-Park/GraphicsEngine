#pragma once

#include "graphics/data/GraphicsData.h"

#include <QString>

#include <algorithm>
#include <cmath>

namespace graphics
{
/**
 * @brief Formats a 3D coordinate held in millimetres in @p unit, without the unit symbol.
 *
 * Micrometres and nanometres have three decimals. Millimetres and unitless numbers have up to six,
 * so 1 nm stays readable, and drop trailing zeros after the third. A value that Float32 represents
 * exactly has at most seven significant digits, because more would only show its rounding error.
 */
[[nodiscard]] inline QString lengthReadoutNumber(const double millimetres, const GraphicsLengthUnit unit)
{
    const double value = convertGraphicsLength(millimetres, GraphicsLengthUnit::Millimeter, unit);
    constexpr int minimumDecimals = 3;
    int decimals = minimumDecimals;
    if (unit != GraphicsLengthUnit::Micrometer && unit != GraphicsLengthUnit::Nanometer
        && std::isfinite(value) && std::abs(value) < 1.e15) {
        decimals = 6;
        if (std::abs(value) >= 10.0 && static_cast<double>(static_cast<float>(value)) == value)
            decimals = std::max(minimumDecimals, 6 - static_cast<int>(std::floor(std::log10(std::abs(value)))));
    }
    auto text = QString::number(value, 'f', decimals);
    for (; decimals > minimumDecimals && text.endsWith(QLatin1Char('0')); --decimals) text.chop(1);
    return text;
}
}
