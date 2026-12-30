#pragma once

#include <cmath>
#include <map>
#include <string>
#include <utility>

/**
 * @brief Numeric domain used by a Rainbow manual range.
 *
 * Height/Z uses the canonical physical millimetre contract. Scalar, Intensity,
 * and Confidence retain the native numeric units supplied by the producer. All
 * named scalar fields share the manual range of Scalar.
 */
enum class RainbowRangeKey
{
    Height = 0,
    // Source compatibility alias. There is no independent Range domain.
    Range = Height,
    Scalar = 2,
    Intensity = 3,
    Confidence = 4
};

struct RainbowRange
{
    /** Supported manual display-bound envelope; ordering is preserved for reversed ramps. */
    static constexpr double kMinimumBound = -1.0e12;
    static constexpr double kMaximumBound = 1.0e12;
    double minimum = 0.0;
    double maximum = 1.0;
};

/** @brief Validates one manual bound without imposing an ordering on the ramp. */
[[nodiscard]] inline bool graphicsRainbowBoundIsValid(double value) noexcept
{
    return std::isfinite(value) && value >= RainbowRange::kMinimumBound && value <= RainbowRange::kMaximumBound;
}

/** @brief Validates manual display bounds without normalizing their order. */
[[nodiscard]] inline bool graphicsRainbowRangeIsValid(const RainbowRange& range) noexcept
{
    return graphicsRainbowBoundIsValid(range.minimum) && graphicsRainbowBoundIsValid(range.maximum);
}

/**
 * @brief The first observed range of each quantity, for `ScalarRangeMode::FirstFrame`.
 * @details A frame that lacks the selected quantity shows another one. That one gets
 *          its own entry and leaves the others as they are. Each named scalar field has
 *          its own entry; the name is empty for the other quantities.
 */
using PinnedRainbowRanges = std::map<std::pair<RainbowRangeKey, std::string>, RainbowRange>;

struct RainbowRangeSet
{
    RainbowRange height;
    RainbowRange scalar;
    RainbowRange intensity;
    RainbowRange confidence;

    [[nodiscard]] RainbowRange& at(const RainbowRangeKey key) noexcept
    {
        switch (key)
        {
        case RainbowRangeKey::Height: return height;
        case RainbowRangeKey::Scalar: return scalar;
        case RainbowRangeKey::Intensity: return intensity;
        case RainbowRangeKey::Confidence: return confidence;
        }

        return scalar;
    }

    [[nodiscard]] const RainbowRange& at(const RainbowRangeKey key) const noexcept
    {
        switch (key)
        {
        case RainbowRangeKey::Height: return height;
        case RainbowRangeKey::Scalar: return scalar;
        case RainbowRangeKey::Intensity: return intensity;
        case RainbowRangeKey::Confidence: return confidence;
        }

        return scalar;
    }
};

[[nodiscard]] inline bool operator==(const RainbowRange& left,
                                     const RainbowRange& right) noexcept
{
    return left.minimum == right.minimum && left.maximum == right.maximum;
}

[[nodiscard]] inline bool operator!=(const RainbowRange& left,
                                     const RainbowRange& right) noexcept
{
    return !(left == right);
}

[[nodiscard]] inline bool operator==(const RainbowRangeSet& left,
                                     const RainbowRangeSet& right) noexcept
{
    return left.height == right.height
        && left.scalar == right.scalar
        && left.intensity == right.intensity
        && left.confidence == right.confidence;
}

[[nodiscard]] inline bool operator!=(const RainbowRangeSet& left,
                                     const RainbowRangeSet& right) noexcept
{
    return !(left == right);
}
