#pragma once

/**
 * @file GraphicsFiniteRange.h
 * @brief Finite minimum/maximum scan shared by the 3D color-mapping paths.
 */

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

/**
 * @brief Scans the finite range of a scalar buffer.
 *
 * @param values Scalars; NaN and infinities are ignored.
 * @param minValue Set to the smallest finite value, or left unspecified when none exists.
 * @param maxValue Set to the largest finite value, or left unspecified when none exists.
 * @return True when at least one finite value exists.
 *
 * @details The loop has no data-dependent branch: a non-finite sample is replaced
 *          by the neutral bound, so the compiler can vectorize it and its speed does
 *          not depend on branch-predictor state. Float min/max are exact, so the
 *          result equals a double-precision scan.
 */
[[nodiscard]] inline bool scanFiniteRange(const float* values,
                                          const std::size_t count,
                                          double& minValue,
                                          double& maxValue) noexcept
{
    constexpr float kHighest = std::numeric_limits<float>::max();
    constexpr float kPositiveInfinity = std::numeric_limits<float>::infinity();
    float low = kPositiveInfinity;
    float high = -kPositiveInfinity;
    for (std::size_t index = 0; index < count; ++index)
    {
        const float value = values[index];
        // False for NaN and for both infinities.
        const bool finite = std::fabs(value) <= kHighest;
        low = std::min(low, finite ? value : kPositiveInfinity);
        high = std::max(high, finite ? value : -kPositiveInfinity);
    }
    if (!(low <= high))
    {
        return false;
    }
    minValue = static_cast<double>(low);
    maxValue = static_cast<double>(high);
    return true;
}

/** @brief Vector overload of scanFiniteRange(const float*, std::size_t, double&, double&). */
[[nodiscard]] inline bool scanFiniteRange(const std::vector<float>& values,
                                          double& minValue,
                                          double& maxValue) noexcept
{
    return scanFiniteRange(values.data(), values.size(), minValue, maxValue);
}
