#pragma once

/**
 * @file GraphicsNumber.h
 * @brief A stored number without rounding, whatever type the samples have.
 */

#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>

/**
 * @brief Any integer of up to 64 bits, or any `double`.
 *
 * Made from an ordinary number: `field.invalidValue = -32768;`. Two numbers are equal if their values are, so the
 * integer 1 equals 1.0 and no two integers are mixed up. NaN equals nothing.
 */
class GraphicsNumber final
{
public:
    constexpr GraphicsNumber() noexcept = default;

    template <typename T, std::enable_if_t<std::is_arithmetic_v<T> && !std::is_same_v<T, bool> && sizeof(T) <= 8U, int> = 0>
    constexpr GraphicsNumber(const T value) noexcept
    {
        if constexpr (std::is_floating_point_v<T>) setReal(static_cast<double>(value));
        else if constexpr (std::is_signed_v<T>) setSigned(value);
        else m_integer = value;
    }

    /** The value as T, an integer type or double. Nothing if T does not hold exactly this value. */
    template <typename T>
    [[nodiscard]] constexpr std::optional<T> as() const noexcept
    {
        static_assert((std::is_integral_v<T> && !std::is_same_v<T, bool>) || std::is_same_v<T, double>,
                      "T is an integer type or double");
        if constexpr (std::is_same_v<T, double>)
        {
            const double value = toDouble();
            // An integer that was rounded has become another integer.
            return m_kind == Kind::Real || GraphicsNumber(value) == *this ? std::optional<double>(value) : std::nullopt;
        }
        else
        {
            if (m_kind == Kind::Real) return std::nullopt;
            if (m_kind == Kind::Negative)
            {
                if constexpr (std::is_signed_v<T>)
                    if (signedInteger() >= static_cast<std::int64_t>((std::numeric_limits<T>::min)()))
                        return static_cast<T>(signedInteger());
                return std::nullopt;
            }
            if (m_integer > static_cast<std::uint64_t>((std::numeric_limits<T>::max)())) return std::nullopt;
            return static_cast<T>(m_integer);
        }
    }

    /** The nearest `double`. It is the value itself, except for some integers of more than 53 bits. */
    [[nodiscard]] constexpr double toDouble() const noexcept
    {
        return m_kind == Kind::Real     ? m_real
            : m_kind == Kind::Negative  ? static_cast<double>(signedInteger())
                                        : static_cast<double>(m_integer);
    }

    [[nodiscard]] friend constexpr bool operator==(const GraphicsNumber& left, const GraphicsNumber& right) noexcept
    {
        return left.m_kind == right.m_kind && left.m_integer == right.m_integer && left.m_real == right.m_real;
    }
    [[nodiscard]] friend constexpr bool operator!=(const GraphicsNumber& left, const GraphicsNumber& right) noexcept
    {
        return !(left == right);
    }

private:
    /** Every value has one kind, so that equal values are stored alike. */
    enum class Kind : std::uint8_t
    {
        /** An integer from zero to 2^64 - 1. */
        Positive,
        /** An integer from -2^63 to -1, as two's complement. */
        Negative,
        /** Any other number. */
        Real
    };

    constexpr void setSigned(const std::int64_t value) noexcept
    {
        m_kind = value < 0 ? Kind::Negative : Kind::Positive;
        m_integer = static_cast<std::uint64_t>(value);
    }

    constexpr void setReal(const double value) noexcept
    {
        constexpr double kTwoTo63 = 9223372036854775808.0;
        if (value >= 0.0 && value < 2.0 * kTwoTo63)
        {
            const auto integer = static_cast<std::uint64_t>(value);
            if (static_cast<double>(integer) == value)
            {
                m_integer = integer;
                return;
            }
        }
        else if (value < 0.0 && value >= -kTwoTo63)
        {
            const auto integer = static_cast<std::int64_t>(value);
            if (static_cast<double>(integer) == value) return setSigned(integer);
        }
        m_kind = Kind::Real;
        m_real = value;
    }

    [[nodiscard]] constexpr std::int64_t signedInteger() const noexcept { return static_cast<std::int64_t>(m_integer); }

    double m_real = 0.0;
    std::uint64_t m_integer = 0U;
    Kind m_kind = Kind::Positive;
};
