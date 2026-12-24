#pragma once

/**
 * @file MeasurementIdentity.h
 * @brief Decides whether results of two measured fields can be compared.
 */

#include <GraphicsEngine/GraphicsFrame.h>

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
