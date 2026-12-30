#pragma once

/**
 * @file MeasurementIdentity.h
 * @brief Decides whether results of two measured fields can be compared.
 */

#include <GraphicsEngine/GraphicsFrame.h>

#include <utility>

/** A field of a result with what its descriptor does not say about the samples that were measured. */
struct MeasurementFieldIdentity : MeasurementFieldDescriptor
{
    /** The number type of the stored samples; Unknown for values that no channel stores, such as positions. */
    GraphicsSampleType numberType = GraphicsSampleType::Unknown;
    /** Whether a scale or an offset turns the stored samples into the measured values. */
    bool calibrated = false;

    MeasurementFieldIdentity() = default;
    MeasurementFieldIdentity(MeasurementFieldDescriptor field) : MeasurementFieldDescriptor(std::move(field)) {}
};

/**
 * @brief Returns whether two fields have the same numeric quantity.
 *
 * Calibrated values and values with a unit stay comparable when the samples are stored in another way. Otherwise the
 * values are the stored codes, and their number type and bit count are part of the scale.
 */
[[nodiscard]] inline bool sameMeasurementNumericIdentity(const MeasurementFieldIdentity& left,
                                                         const MeasurementFieldIdentity& right)
{
    if (left.id != right.id || left.displayName != right.displayName
        || left.unitSymbol != right.unitSymbol || left.domain != right.domain
        || left.sampleKind != right.sampleKind)
    {
        return false;
    }
    if (left.domain == MeasurementValueDomain::Calibrated || !left.unitSymbol.empty()) return true;
    if (left.calibrated || right.calibrated) return left.calibrated == right.calibrated;
    return left.bitsPerSample == right.bitsPerSample && left.numberType == right.numberType;
}
