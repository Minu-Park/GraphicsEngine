#pragma once

/**
 * @file HistogramBinPlanner.h
 * @brief One bin planner for every Histogram source.
 *
 * Image channels and RangeFrame fields share the domain choice, mode
 * selection, edge and center formulas, and bin lookup. Where the two sources
 * intentionally differ (minimum bin count, constant-data detection, and how a
 * Width request covers the observed maximum), HistogramBinRules names the
 * rule instead of keeping a second implementation.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <cstdint>

/** @brief Where the bin domain comes from. */
enum class HistogramDomainRule : std::uint8_t
{
    /** The field's declared domain (an integer image channel of at most 16 bits). */
    Declared,
    /** The declared [0, 1] domain unless a finite sample lies outside it (float image channel, D6). */
    DeclaredUnlessObservedOutside,
    /** The observed integer codes; one bin per code when at most 65,536 codes (wide integer channel). */
    ObservedCodes,
    /** The observed finite values of a continuous field (RangeFrame). */
    ObservedValues
};

/** @brief Source-specific rules that the planner keeps distinct on purpose. */
enum class HistogramBinRules : std::uint8_t
{
    /**
     * Image channels: at least one bin; constant data is detected before the
     * mode is chosen (exact comparison); a Width request clamps the maximum
     * into the last bin; a sample is skipped only when it is not finite.
     */
    ImageChannel,
    /**
     * RangeFrame fields: at least two bins; nearly constant data (fuzzy
     * comparison) gets a centered window in count modes only; a Width
     * request adds a bin until the observed maximum is covered; a sample is
     * skipped when its bin quotient is not finite.
     * Constant Width data also gets a window when the requested step cannot
     * be represented at its offset.
     */
    RangeField
};

/** @brief Inputs of one histogram plan. */
struct HistogramBinPlanInput
{
    HistogramBinRules rules = HistogramBinRules::ImageChannel;
    HistogramDomainRule domain = HistogramDomainRule::Declared;
    /** Declared field domain; read by the Declared* rules. */
    double declaredMinimum = 0.0;
    double declaredMaximum = 0.0;
    /** Smallest and largest finite sample; read whenever the rule can use observed values. */
    double observedMinimum = 0.0;
    double observedMaximum = 0.0;
    /** Integral codes occupy [code, code + 1), so count and width plans span one more unit. */
    bool integralCodes = false;
    /** One bin per code for a bounded integer domain (2^bits), or 0. */
    int denseExactBinCount = 0;
    HistogramBinMode mode = HistogramBinMode::Automatic;
    int requestedBins = 256;
    /** Width request in the sample unit (already converted by the caller). */
    double requestedWidth = 0.0;
};

/** @brief A resolved histogram layout: edges are `minimum + b * width` for b in [0, bins]. */
struct HistogramBinPlan
{
    /** False when no finite, non-empty layout exists; the source then has no histogram series. */
    bool valid = false;
    HistogramBinRules rules = HistogramBinRules::ImageChannel;
    int bins = 0;
    double minimum = 0.0;
    double width = 0.0;
    /** Each bin is one source code. */
    bool discreteUnitBins = false;
    /** The edges span observed values instead of the declared domain. */
    bool observedDomain = false;

    /** @brief Returns bin edge @p bin, 0 <= bin <= bins. */
    [[nodiscard]] double edge(const int bin) const noexcept
    {
        return minimum + static_cast<double>(bin) * width;
    }

    /** @brief Returns the center of bin @p bin. */
    [[nodiscard]] double center(const int bin) const noexcept
    {
        return edge(bin) + width * 0.5;
    }

    /**
     * @brief Returns the bin that counts @p value, or -1 when the value is skipped.
     * @note Values outside the domain are clamped into the first or last bin.
     */
    [[nodiscard]] int binIndex(double value) const noexcept;
};

/** @brief Plans the bins of one histogram series. */
[[nodiscard]] HistogramBinPlan planHistogramBins(const HistogramBinPlanInput& input) noexcept;

/**
 * @brief Sizes @p series for @p plan: edges, centers, zeroed counts, and bin flags.
 * @note hasIntegralSourceValues stays with the caller, which knows the source codes.
 */
void initializeHistogramSeries(const HistogramBinPlan& plan, AnalysisSeries& series);

/**
 * @brief Gives a constant observed value a finite histogram window.
 *
 * @details A constant field is still a valid measurement, so its one occupied
 *          bin stays visible instead of producing an empty plot. The window is
 *          centered on @p value where representable.
 * @return False when no finite, non-empty window exists.
 */
[[nodiscard]] bool centeredConstantWindow(double value, double& minimum, double& maximum) noexcept;
