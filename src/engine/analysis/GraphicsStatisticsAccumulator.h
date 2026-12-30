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
        const long double deviation = std::sqrt(variance);
        if (!m_scaled) return static_cast<double>(deviation);
        // A population standard deviation cannot exceed the greatest absolute
        // observation. Rescaling a rounded normalized deviation at DBL_MAX
        // must not introduce an infinity.
        const auto restored = std::scalbn(deviation, m_scaleExponent);
        const auto limit = std::max(std::abs(minimum), std::abs(maximum));
        return static_cast<double>(std::min(restored, static_cast<long double>(limit)));
    }

private:
    bool m_scaled = false;
    int m_scaleExponent = 0;
    long double m_scaledMean = 0.0L;

    /** @brief Applies Welford's update after the observation count is recorded. */
    void addFinite(const double value)
    {
        if (!std::isfinite(value))
        {
            return;
        }

        const bool wasZero = count == 0 || (minimum == 0.0 && maximum == 0.0);
        const double absValue = std::abs(value);
        ++count;
        minimum = std::min(minimum, value);
        maximum = std::max(maximum, value);
        // Ordinary Welford arithmetic stays unchanged. Even on a platform
        // where long double is double, 2^470 leaves room for a squared delta
        // and the full uint64 observation count. Start scaled for tiny data
        // too, where squaring a nonzero deviation could underflow.
        if (m_scaled || absValue > 0x1p470
            || (absValue > 0.0 && absValue < 0x1p-440 && wasZero))
        {
            int exponent = m_scaleExponent;
            if (!m_scaled) {
                std::frexp(absValue, &exponent);
                m_scaledMean = std::scalbn(mean, -exponent);
            } else if (absValue != 0.0) {
                int sampleExponent = 0;
                std::frexp(absValue, &sampleExponent);
                exponent = std::max(exponent, sampleExponent);
                if (exponent != m_scaleExponent) {
                    m_scaledMean = std::scalbn(m_scaledMean, m_scaleExponent - exponent);
                }
            }
            if (!m_scaled || exponent != m_scaleExponent) {
                squaredDeviationSum = std::scalbn(squaredDeviationSum,
                    2 * (m_scaleExponent - exponent));
                m_scaled = true;
                m_scaleExponent = exponent;
            }
            const long double sample = std::scalbn(static_cast<long double>(value), -exponent);
            const long double delta = sample - m_scaledMean;
            m_scaledMean += delta / static_cast<long double>(count);
            squaredDeviationSum += delta * (sample - m_scaledMean);
            mean = std::clamp(std::scalbn(m_scaledMean, exponent),
                static_cast<long double>(minimum), static_cast<long double>(maximum));
            return;
        }
        const long double delta = static_cast<long double>(value) - mean;
        mean += delta / static_cast<long double>(count);
        const long double adjustedDelta = static_cast<long double>(value) - mean;
        squaredDeviationSum += delta * adjustedDelta;
    }
};

} // namespace GraphicsCpu::detail
