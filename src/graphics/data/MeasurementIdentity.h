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

/** Describes a field of a frame. What the producer left open comes from the samples. */
[[nodiscard]] inline MeasurementFieldIdentity measurementFieldIdentity(const GraphicsFrame& frame, const GraphicsField& field,
                                                                       MeasurementFieldDescriptor descriptor)
{
    MeasurementFieldIdentity identity(std::move(descriptor));
    identity.calibrated = field.scale != 1.0 || field.offset != 0.0;
    if (identity.calibrated && !identity.isValid()) identity.domain = MeasurementValueDomain::Calibrated;
    const GraphicsChannel stored = frame.read(field.samples).channel();
    identity.numberType = stored.type;
    if (identity.bitsPerSample == 0U) identity.bitsPerSample = stored.bits;
    return identity;
}

/** Describes lengths that are shown in millimeters, or as they are if their unit is not known. */
[[nodiscard]] inline MeasurementFieldIdentity shownLengthIdentity(const GraphicsLengthUnit unit)
{
    MeasurementFieldIdentity identity;
    identity.domain = MeasurementValueDomain::Calibrated;
    if (unit != GraphicsLengthUnit::Unspecified)
        identity.unitSymbol = graphicsLengthUnitSymbol(GraphicsLengthUnit::Millimeter);
    return identity;
}

/**
 * @brief Returns whether the numbers of two fields mean the same, whatever the fields are called.
 *
 * Calibrated values and values with a unit stay comparable when the samples are stored in another way. Otherwise the
 * values are the stored codes, and their number type and bit count are part of the scale.
 */
[[nodiscard]] inline bool sameMeasurementScale(const MeasurementFieldIdentity& left, const MeasurementFieldIdentity& right) noexcept
{
    if (left.unitSymbol != right.unitSymbol || left.domain != right.domain) return false;
    if (left.domain == MeasurementValueDomain::Calibrated || !left.unitSymbol.empty()) return true;
    if (left.calibrated || right.calibrated) return left.calibrated == right.calibrated;
    return left.bitsPerSample == right.bitsPerSample && left.numberType == right.numberType;
}

/** @brief Returns whether two fields have the same numeric quantity: the same names and the same scale. */
[[nodiscard]] inline bool sameMeasurementNumericIdentity(const MeasurementFieldIdentity& left,
                                                         const MeasurementFieldIdentity& right)
{
    return left.id == right.id && left.displayName == right.displayName && left.sampleKind == right.sampleKind
        && sameMeasurementScale(left, right);
}
