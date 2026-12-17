#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace GraphicsCpu::detail {
struct StatisticsAccumulator
{
    std::uint64_t count = 0;
    std::uint64_t total = 0;
    double minimum = std::numeric_limits<double>::max();
    double maximum = std::numeric_limits<double>::lowest();
    long double mean = 0.0L;
    long double squaredDeviationSum = 0.0L;

    /** @brief Adds one source observation and reduces its finite value. */
    void add(const double value)
    {
        ++total;
        addFinite(value);
    }

    /** @brief Adds an optional source observation without treating invalid data as zero. */
    void add(const std::optional<double>& value)
    {
        ++total;
        if (value.has_value())
        {
            addFinite(*value);
        }
    }

    [[nodiscard]] double standardDeviation() const noexcept
    {
        if (count == 0) return 0.0;
        const long double variance = std::max(
            0.0L, squaredDeviationSum / static_cast<long double>(count));
        return static_cast<double>(std::sqrt(variance));
    }

private:
    /** @brief Applies Welford's update after the observation count is recorded. */
    void addFinite(const double value)
    {
        if (!std::isfinite(value))
        {
            return;
        }

        ++count;
        minimum = std::min(minimum, value);
        maximum = std::max(maximum, value);
        const long double delta = static_cast<long double>(value) - mean;
        mean += delta / static_cast<long double>(count);
        const long double adjustedDelta = static_cast<long double>(value) - mean;
        squaredDeviationSum += delta * adjustedDelta;
    }
};

} // namespace GraphicsCpu::detail
