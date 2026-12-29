#pragma once

/**
 * @file VtkSampleReading.h
 * @brief Reads VTK arrays into samples of a resource without changing the numbers.
 */

#include "data/GraphicsResourceAssembly.h"

#include <vtkDataArray.h>
#include <vtkDoubleArray.h>
#include <vtkSmartPointer.h>
#include <vtkType.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <type_traits>
#include <utility>

namespace GraphicsVtkSamples
{
/** @brief Converts a stored sample to an integer channel; a NaN has no integer value and becomes zero. */
template <typename Value>
Value vtkIntegerSample(const double value) noexcept
{
    static_assert(std::is_integral_v<Value> && sizeof(Value) <= 4U, "Every value must be exact as double.");
    if (std::isnan(value)) return Value{};
    return static_cast<Value>(std::clamp(value, static_cast<double>(std::numeric_limits<Value>::lowest()),
                                         static_cast<double>(std::numeric_limits<Value>::max())));
}

/**
 * Adds the first values of each tuple in the type of the array, one for each of `channels`. An integer type that has no
 * samples of its own is read as double.
 */
inline GraphicsFrameError addVtkSamples(
    GraphicsFrameAssembler& builder, GraphicsResourceSamples& samples, vtkDataArray& array,
    const std::initializer_list<GraphicsResourceSamples::Channel> channels)
{
    const auto addAs = [&](auto zero) {
        using Value = decltype(zero);
        const auto tuples = static_cast<std::size_t>(array.GetNumberOfTuples());
        const auto components = static_cast<std::size_t>(array.GetNumberOfComponents());
        if (tuples > (std::numeric_limits<std::size_t>::max)() / channels.size()) return GraphicsFrameError::Capacity;
        auto region = builder.reserve<Value>(tuples * channels.size());
        if (!region) return region.error();
        Value* target = region.value().data();
        const auto* const stored = array.HasStandardMemoryLayout() && array.GetDataTypeSize() == int(sizeof(Value))
            ? static_cast<const Value*>(array.GetVoidPointer(0)) : nullptr;
        for (std::size_t tuple = 0U; tuple < tuples; ++tuple)
            for (std::size_t channel = 0U; channel < channels.size(); ++channel)
                *target++ = stored != nullptr
                    ? stored[tuple * components + channel]
                    : static_cast<Value>(array.GetComponent(static_cast<vtkIdType>(tuple), static_cast<int>(channel)));
        samples.add(builder.seal(std::move(region).value()), channels);
        return GraphicsFrameError::None;
    };
    switch (array.GetDataType())
    {
    case VTK_CHAR: return std::is_signed_v<char> ? addAs(std::int8_t{}) : addAs(std::uint8_t{});
    case VTK_SIGNED_CHAR: return addAs(std::int8_t{});
    case VTK_UNSIGNED_CHAR: return addAs(std::uint8_t{});
    case VTK_SHORT: return addAs(std::int16_t{});
    case VTK_UNSIGNED_SHORT: return addAs(std::uint16_t{});
    case VTK_INT: return addAs(std::int32_t{});
    case VTK_UNSIGNED_INT: return addAs(std::uint32_t{});
    case VTK_FLOAT: return addAs(float{});
    default: break;
    }
    // An array of 64-bit integers has the size of a double, but its bits are no doubles.
    if (array.GetDataType() == VTK_DOUBLE) return addAs(double{});
    auto numbers = vtkSmartPointer<vtkDoubleArray>::New();
    numbers->DeepCopy(&array);
    return addVtkSamples(builder, samples, *numbers, channels);
}
} // namespace GraphicsVtkSamples
