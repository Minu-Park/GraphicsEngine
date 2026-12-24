#pragma once

/**
 * @file GraphicsLengthDisplayUnit.h
 * @brief Length unit that a view shows, which can differ from the unit of the frame.
 */

#include <GraphicsEngine/GraphicsFrame.h>

#include <cstdint>

/** Selects the unit used for numeric measurement presentation. */
enum class GraphicsLengthDisplayUnit : std::uint8_t
{
    Automatic,
    Millimeter,
    Micrometer,
    Nanometer
};

[[nodiscard]] constexpr GraphicsLengthUnit resolveGraphicsLengthUnit(
    const GraphicsLengthDisplayUnit displayUnit,
    const GraphicsLengthUnit sourceUnit) noexcept
{
    // An unspecified source carries no unit at all. Keep it unitless so every
    // presentation path shows bare numbers instead of re-labelling them as mm
    // or rescaling them into the selected display unit.
    if (sourceUnit == GraphicsLengthUnit::Unspecified) return GraphicsLengthUnit::Unspecified;

    switch (displayUnit)
    {
    case GraphicsLengthDisplayUnit::Automatic:
        break;
    case GraphicsLengthDisplayUnit::Millimeter:
        return GraphicsLengthUnit::Millimeter;
    case GraphicsLengthDisplayUnit::Micrometer:
        return GraphicsLengthUnit::Micrometer;
    case GraphicsLengthDisplayUnit::Nanometer:
        return GraphicsLengthUnit::Nanometer;
    }

    return sourceUnit;
}
