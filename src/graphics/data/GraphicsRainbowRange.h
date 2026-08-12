#pragma once

/**
 * @brief Numeric domain used by a Rainbow manual range.
 *
 * Height/Z uses the canonical physical millimetre contract. Scalar, Intensity,
 * and Confidence retain the native numeric units supplied by the producer.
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
    double minimum = 0.0;
    double maximum = 1.0;
};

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
