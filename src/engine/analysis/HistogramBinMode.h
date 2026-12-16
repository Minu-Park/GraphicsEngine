#pragma once

#include <cstdint>

/**
 * @brief Selects how Histogram bins are constructed from the source values.
 *
 * Automatic selects one source-code bin for representable integer image fields
 * and keeps the requested count for continuous fields. Exact is an explicit
 * one-source-code request, Width uses histogramBinWidth, and FixedCount keeps
 * the legacy fixed-bin-count behavior.
 */
enum class HistogramBinMode : std::uint8_t
{
    Automatic,
    Exact,
    Width,
    FixedCount
};
