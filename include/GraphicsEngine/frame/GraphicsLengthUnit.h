#pragma once

/** @file GraphicsLengthUnit.h @brief Units of physical coordinates, independent of the resource. */

#include <cstdint>

/** Identifies the native length unit of calibrated physical coordinates. */
enum class GraphicsLengthUnit : std::uint8_t
{
    // Frame records store these values: only append.
    Millimeter,
    Micrometer,
    Nanometer,
    Unspecified
};

[[nodiscard]] constexpr double convertGraphicsLength(
    const double value,
    const GraphicsLengthUnit sourceUnit,
    const GraphicsLengthUnit targetUnit) noexcept
{
    // Unspecified means bare numbers, not an implicit millimeter source or
    // target. No conversion in either direction keeps unitless data and its
    // request metadata (for example a histogram bin width) on the same scale.
    if (sourceUnit == targetUnit
        || sourceUnit == GraphicsLengthUnit::Unspecified
        || targetUnit == GraphicsLengthUnit::Unspecified)
    {
        return value;
    }

    const double millimeters = sourceUnit == GraphicsLengthUnit::Nanometer
        ? value * 0.000001
        : (sourceUnit == GraphicsLengthUnit::Micrometer ? value * 0.001 : value);
    return targetUnit == GraphicsLengthUnit::Nanometer
        ? millimeters * 1000000.0
        : (targetUnit == GraphicsLengthUnit::Micrometer ? millimeters * 1000.0 : millimeters);
}

[[nodiscard]] constexpr const char* graphicsLengthUnitSymbol(const GraphicsLengthUnit unit) noexcept
{
    if (unit == GraphicsLengthUnit::Unspecified) return "";
    return unit == GraphicsLengthUnit::Nanometer
        ? "nm"
        : (unit == GraphicsLengthUnit::Micrometer ? "\xC2\xB5m" : "mm");
}
