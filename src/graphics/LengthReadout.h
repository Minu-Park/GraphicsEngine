#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <QString>

#include <algorithm>
#include <cmath>

namespace graphics
{
/** @brief True for a value that a Float32 sample can hold; more digits than it needs are only rounding error. */
[[nodiscard]] inline bool isFloat32Value(const double value)
{
    return std::isfinite(value) && std::abs(value) < 1.e30 && static_cast<double>(static_cast<float>(value)) == value;
}

/**
 * @brief Smallest precision from @p minimum to @p maximum whose text still names this Float32 value.
 *
 * @p format is `f` for decimals or `g` for significant digits. Two different Float32 values never get
 * the same text, unless @p maximum is too small to tell them apart.
 */
[[nodiscard]] inline int float32Precision(const double value, const char format, const int minimum, const int maximum)
{
    int precision = minimum;
    while (precision < maximum
           && static_cast<float>(QString::number(value, format, precision).toDouble()) != static_cast<float>(value))
        ++precision;
    return precision;
}

/**
 * @brief Formats a 3D coordinate held in millimetres in @p unit, without the unit symbol.
 *
 * Micrometres and nanometres have three decimals. Millimetres and unitless numbers have up to six,
 * so 1 nm stays readable, and drop trailing zeros after the third. A value that Float32 represents
 * exactly has only the digits that identify it, because more would only show its rounding error.
 */
[[nodiscard]] inline QString lengthReadoutNumber(const double millimetres, const GraphicsLengthUnit unit)
{
    const double value = convertGraphicsLength(millimetres, GraphicsLengthUnit::Millimeter, unit);
    constexpr int minimumDecimals = 3;
    int decimals = minimumDecimals;
    if (unit != GraphicsLengthUnit::Micrometer && unit != GraphicsLengthUnit::Nanometer
        && std::isfinite(value) && std::abs(value) < 1.e15) {
        decimals = 6;
        if (isFloat32Value(value)) decimals = float32Precision(value, 'f', minimumDecimals, decimals);
    }
    auto text = QString::number(value, 'f', decimals);
    for (; decimals > minimumDecimals && text.endsWith(QLatin1Char('0')); --decimals) text.chop(1);
    return text;
}
}
