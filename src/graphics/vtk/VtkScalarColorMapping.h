#pragma once

/**
 * @file VtkScalarColorMapping.h
 * @brief Scalar color-mapping rules shared by the Surface3D and PointCloud3D paths.
 *
 * Both render paths map scalars through a Rainbow lookup table. Keeping the
 * table, the range scan, and the Fixed/FirstFrame/per-frame range policy here
 * stops the two paths from diverging again (GE-34).
 */

#include "graphics/data/GraphicsFiniteRange.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <vtkDataArray.h>
#include <vtkLookupTable.h>
#include <vtkPolyDataMapper.h>
#include <vtkType.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

/**
 * @brief Fills @p table with the 256-entry Rainbow ramp.
 * @note Invalid samples reach the mapper as NaN, so the NaN color is the
 *       invalid-data color that Range2D uses, not VTK's default dark red.
 */
inline void fillRainbowLookupTable(vtkLookupTable& table)
{
    table.SetNumberOfTableValues(256);
    for (int index = 0; index < 256; ++index)
    {
        const auto color = sampleRainbow(static_cast<double>(index) / 255.0);
        table.SetTableValue(index, color[0], color[1], color[2], 1.0);
    }
    table.SetNanColor(kInvalidDataColor[0], kInvalidDataColor[1], kInvalidDataColor[2], 1.0);
    table.Build();
}

/**
 * @brief Returns a lookup-table maximum that keeps the range non-empty.
 * @return @p maxValue, or `minValue + 1` for an empty or inverted range.
 */
[[nodiscard]] inline double scalarRangeMax(const double minValue, const double maxValue) noexcept
{
    return (maxValue > minValue) ? maxValue : (minValue + 1.0);
}

/**
 * @brief Scans the finite range of a one-component external scalar array.
 * @return False for null, multi-component, empty, or all-non-finite arrays.
 * @note vtkDataArray::GetRange() skips NaN but keeps infinities and returns an
 *       inverted range for empty input, which would corrupt the lookup table.
 */
[[nodiscard]] inline bool scanFiniteRange(vtkDataArray* values,
                                          double& minValue,
                                          double& maxValue) noexcept
{
    if (values == nullptr || values->GetNumberOfComponents() != 1)
    {
        return false;
    }

    bool foundValue = false;
    minValue = std::numeric_limits<double>::max();
    maxValue = std::numeric_limits<double>::lowest();
    for (vtkIdType index = 0; index < values->GetNumberOfTuples(); ++index)
    {
        const double value = values->GetComponent(index, 0);
        if (!std::isfinite(value))
        {
            continue;
        }
        minValue = std::min(minValue, value);
        maxValue = std::max(maxValue, value);
        foundValue = true;
    }
    return foundValue;
}

/**
 * @brief Chooses the lookup-table range for one color update.
 *
 * @param mode Scalar range policy of the render options.
 * @param fixedRange Manual range used in Fixed mode.
 * @param hasValues Whether @p observedMin and @p observedMax hold a finite range.
 * @param observedMin Smallest finite mapped scalar.
 * @param observedMax Largest finite mapped scalar.
 * @param pinned FirstFrame pin: set when the first range is applied; the
 *        caller resets it when the stream or the policy changes.
 * @return The range to apply, or no value to keep the current table range.
 */
[[nodiscard]] inline std::optional<std::pair<double, double>> resolveScalarRange(
    const ScalarRangeMode mode,
    const RainbowRange& fixedRange,
    const bool hasValues,
    const double observedMin,
    const double observedMax,
    bool& pinned) noexcept
{
    if (mode == ScalarRangeMode::Fixed)
    {
        return std::pair<double, double>(fixedRange.minimum,
                                         scalarRangeMax(fixedRange.minimum, fixedRange.maximum));
    }
    if (!hasValues || (mode == ScalarRangeMode::FirstFrame && pinned))
    {
        return std::nullopt;
    }
    if (mode == ScalarRangeMode::FirstFrame)
    {
        pinned = true;
    }
    return std::pair<double, double>(observedMin, scalarRangeMax(observedMin, observedMax));
}

/**
 * @brief Applies the shared mapper/LUT policy without resetting the caller's pin.
 * @note The caller owns array binding, stream lifetime and FirstFrame resets.
 */
inline void applyScalarColorMapping(vtkPolyDataMapper& mapper,
                                    vtkLookupTable& table,
                                    const ScalarRangeMode mode,
                                    const RainbowRange& fixedRange,
                                    const bool hasValues,
                                    const double minValue,
                                    const double maxValue,
                                    bool& pinned)
{
    mapper.SetLookupTable(&table);
    mapper.UseLookupTableScalarRangeOn();
    mapper.SetColorModeToMapScalars();
    mapper.ScalarVisibilityOn();
    if (const auto range = resolveScalarRange(mode, fixedRange, hasValues,
                                              minValue, maxValue, pinned))
    {
        table.SetRange(range->first, range->second);
        mapper.SetScalarRange(range->first, range->second);
    }
}
