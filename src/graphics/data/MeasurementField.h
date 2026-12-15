#pragma once

/**
 * @file MeasurementField.h
 * @brief Defines source-neutral semantic metadata for measurable fields.
 */

#include <cstdint>
#include <string>

/**
 * @brief Identifies the numeric domain represented by a measurement field.
 *
 * Native values retain the producer's source domain, decoded values are
 * produced by decoding a source representation, calibrated values include a
 * declared physical conversion, and derived values are calculated from one or
 * more source fields. Displayed values are presentation-only and must not be
 * used as a metrology source. The domain is metadata, not a unit.
 */
enum class MeasurementValueDomain : std::uint8_t
{
    Native,
    Decoded,
    Calibrated,
    Derived,
    Displayed
};

/**
 * @brief Identifies what one measurement sample represents.
 */
enum class MeasurementSampleKind : std::uint8_t
{
    Pixel,
    GridSample,
    Point,
    Scalar
};

/**
 * @brief Carries the producer-defined meaning of one measurable field.
 *
 * `displayName` is the user-facing semantic name supplied by the source
 * adapter. `unitSymbol` is empty when the source has no declared unit; an
 * empty unit must never be replaced by a guessed SI unit. `bitsPerSample` is
 * optional representation metadata and does not change the numeric values.
 */
struct MeasurementFieldDescriptor
{
    std::string id;
    std::string displayName;
    std::string unitSymbol;
    MeasurementValueDomain domain = MeasurementValueDomain::Native;
    MeasurementSampleKind sampleKind = MeasurementSampleKind::GridSample;
    std::uint8_t bitsPerSample = 0;

    /**
     * @brief Returns whether the descriptor has a usable semantic name.
     * @return True when a non-empty display name is available.
     */
    [[nodiscard]] bool isValid() const noexcept
    {
        return !displayName.empty();
    }
};

/**
 * @brief Returns whether two descriptors identify the same numeric quantity.
 *
 * Compare semantic identity separately from representation: a calibrated or
 * unit-declared field retains its numeric identity when only precision changes.
 * Otherwise the declared bit depth is part of the code scale.
 */
[[nodiscard]] inline bool sameMeasurementNumericIdentity(const MeasurementFieldDescriptor& left,
                                                         const MeasurementFieldDescriptor& right)
{
    if (left.id != right.id || left.displayName != right.displayName
        || left.unitSymbol != right.unitSymbol || left.domain != right.domain
        || left.sampleKind != right.sampleKind)
    {
        return false;
    }
    const bool convertedValue = left.domain == MeasurementValueDomain::Calibrated
        || !left.unitSymbol.empty();
    return convertedValue || left.bitsPerSample == right.bitsPerSample;
}
