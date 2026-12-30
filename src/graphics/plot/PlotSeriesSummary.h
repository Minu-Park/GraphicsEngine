#pragma once

/**
 * @file PlotSeriesSummary.h
 * @brief Value reductions over one plotted AnalysisSeries.
 *
 * PlotViewWidget draws, annotates, and compares series through these
 * functions, and caches their results per data revision instead of
 * recomputing them on every paint.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QVector>

#include <cstdint>
#include <optional>

namespace PlotSeriesSummary
{
/** @brief Finite plotted points of one series inside an X interval. */
struct RangeSummary
{
    /** Finite, non-zero-weight points in the interval. */
    std::uint64_t pointCount = 0;
    /** Source observations behind those points (their weights). */
    std::uint64_t sampleCount = 0;
    /** Source locations behind every point in the interval, valid or not. */
    std::uint64_t totalSampleCount = 0;
    /** Compensated weighted sum, or NaN when it cannot be represented. */
    long double sum = 0.0L;
    /** The finite mean remains available even if its unnormalized sum cannot fit. */
    std::optional<double> weightedMean;

    /** @brief Returns the arithmetic or source-weighted mean of the selected values. */
    [[nodiscard]] std::optional<double> mean() const
    {
        return weightedMean;
    }
};

/** @brief Returns whether integral histogram counts are the authoritative ordinates. */
[[nodiscard]] bool hasAuthoritativeHistogramCounts(const AnalysisSeries& series);

/** @brief Returns the number of addressable plot values in a series. */
[[nodiscard]] int valueCount(const AnalysisSeries& series);

/**
 * @brief Returns whether a series carries one authoritative bin edge more than it has values.
 * @note Exact Histogram lookup, interval labels, bin editing and bar drawing all require this.
 */
[[nodiscard]] bool hasExactBinEdges(const AnalysisSeries& series);

/**
 * @brief Returns a plot ordinate, preferring authoritative integral histogram counts.
 * @return NaN for an index outside the series.
 */
[[nodiscard]] double ordinate(const AnalysisSeries& series, int index);

/** @brief Returns the running mean of the finite values, or no value when none is finite. */
[[nodiscard]] std::optional<double> finiteMean(const QVector<double>& values);

/**
 * @brief Summarizes finite plotted points whose X values fall in a range.
 *
 * @details Exact histogram bins use half-open bin intervals; a zero-width pick
 *          on the last edge selects the last bin. Other series include both
 *          bounds.
 * @param series Series to sample.
 * @param minX Lower X bound.
 * @param maxX Upper X bound.
 */
[[nodiscard]] RangeSummary summarizeRange(const AnalysisSeries& series, double minX, double maxX);
}
