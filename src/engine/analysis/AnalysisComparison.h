#pragma once

/**
 * @file AnalysisComparison.h
 * @brief Compares canonical statistics of two immutable analysis results.
 *
 * The comparison is a measurement-contract judgment: numeric deltas are
 * produced only when both results describe the same operation, source kind,
 * field, geometry, request and quantity/unit rows. It reads the complete
 * canonical statistics owned by the result dataset, never a paged copy.
 */

#include "engine/analysis/AnalysisResult.h"

#include <QString>
#include <QVector>

#include <cstdint>
#include <optional>

/**
 * @brief Names one reason two results are not numerically comparable.
 *
 * Values are reported in declaration order, at most once each.
 */
enum class AnalysisComparisonMismatch : std::uint8_t
{
    /** @brief AnalysisResult::mode differs. */
    Mode,
    /** @brief AnalysisSourceIdentity::kind differs. */
    SourceKind,
    /** @brief AnalysisSourceIdentity::rangeChannel differs. */
    RangeChannel,
    /** @brief AnalysisSourceIdentity::sourceFormat differs. */
    SourceFormat,
    /** @brief AnalysisResult::algorithmVersion differs. */
    AlgorithmVersion,
    /** @brief Region shape or its shape-specific source-pixel geometry differs. */
    Geometry,
    /** @brief Histogram results differ in bin mode, bin count, or a requested bin width/unit; other modes ignore bin settings. */
    Request,
    /** @brief At least one result is not Ready or has no dataset. */
    State,
    /**
     * @brief Statistics row identities (name, semantic field) or the statistics unit differ, or a result repeats one identity.
     * @details Field identity compares id, display name, unit, value domain and sample kind.
     *          For calibrated or unit-bearing fields, the bit count and number type of the stored samples
     *          do not make results incomparable; for native/decoded code fields they are the code scale
     *          and remain part of the identity. Codes are not comparable with calibrated values.
     */
    QuantityOrUnit
};

/** @brief One statistic before, after and after-minus-before. */
struct AnalysisMetricDelta
{
    double before = 0.0;
    double after = 0.0;
    /** @brief Empty when either input or the difference is not finite. */
    std::optional<double> delta;
};

/** @brief Deltas for one statistics row identity shared by both results. */
struct AnalysisStatisticsDelta
{
    QString name;
    MeasurementFieldDescriptor field;
    std::uint64_t beforeCount = 0;
    std::uint64_t afterCount = 0;
    std::uint64_t beforeTotal = 0;
    std::uint64_t afterTotal = 0;
    AnalysisMetricDelta minimum;
    AnalysisMetricDelta maximum;
    AnalysisMetricDelta mean;
    AnalysisMetricDelta stddev;
};

/**
 * @brief Result of comparing two immutable analysis results.
 *
 * Either mismatches is non-empty and deltas is empty, or mismatches is empty
 * and deltas holds one entry per statistics row in the before result's order.
 * Deltas are association only; they do not establish processing or hardware
 * causality.
 */
struct AnalysisComparison
{
    QVector<AnalysisComparisonMismatch> mismatches;
    QVector<AnalysisStatisticsDelta> deltas;
    /** @brief Shared unit of the compared statistics values, when calibrated. */
    std::optional<GraphicsLengthUnit> statisticsUnit;

    /** @brief Returns whether numeric deltas were produced. */
    [[nodiscard]] bool isComparable() const noexcept { return mismatches.empty(); }
};

/**
 * @brief Compares the canonical statistics of two immutable results.
 * @param before Reference result.
 * @param after Result subtracted against before (after minus before).
 * @return Incomparable verdict with every mismatch, or per-row deltas.
 */
[[nodiscard]] AnalysisComparison compareAnalysisStatistics(const AnalysisResult& before, const AnalysisResult& after);

/** @brief Returns a stable kebab-case identity for a mismatch reason. */
[[nodiscard]] const char* analysisComparisonMismatchName(AnalysisComparisonMismatch mismatch) noexcept;
