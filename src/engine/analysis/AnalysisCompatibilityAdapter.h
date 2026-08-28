#pragma once

/**
 * @file AnalysisCompatibilityAdapter.h
 * @brief Bridges legacy AnalysisData calculations into immutable results.
 */

#include "engine/analysis/AnalysisResult.h"
#include "engine/analysis/MeasurementSnapshot.h"

#include <optional>

/**
 * @brief Creates result objects while the native analysis core is migrated.
 *
 * This adapter owns no widgets and does not reinterpret numeric values. It
 * only records legacy output, explicit status, and request-time provenance.
 */
class AnalysisCompatibilityAdapter final
{
public:
    /**
     * @brief Wraps legacy data and assigns an explicit result state.
     * @param data Existing analysis output.
     * @param request Request that produced the output.
     * @param snapshot Immutable source snapshot used for calculation.
     * @param parentResultId Optional result being recalculated from an edit.
     * @return A mutable result ready to publish as const shared data.
     */
    [[nodiscard]] static AnalysisResult fromLegacy(
        AnalysisData data,
        const AnalysisRequest& request,
        const MeasurementSnapshot& snapshot,
        const std::optional<QUuid>& parentResultId = std::nullopt);

    /**
     * @brief Builds an explicit empty-result record instead of dropping output.
     * @param request Request that could not produce samples.
     * @param snapshot Source snapshot, when one was captured.
     * @param diagnostic User-facing reason for the empty result.
     * @return An Empty result with provenance.
     */
    [[nodiscard]] static AnalysisResult empty(
        const AnalysisRequest& request,
        const std::optional<MeasurementSnapshot>& snapshot,
        const QString& diagnostic);

    /**
     * @brief Builds an explicit calculation-error record.
     * @param request Request that failed.
     * @param snapshot Source snapshot, when one was captured.
     * @param errorCode Stable error category.
     * @param diagnostic Diagnostic text suitable for the result panel.
     * @return An Error result with provenance when available.
     */
    [[nodiscard]] static AnalysisResult error(
        const AnalysisRequest& request,
        const std::optional<MeasurementSnapshot>& snapshot,
        AnalysisErrorCode errorCode,
        const QString& diagnostic);

    /**
     * @brief Builds an explicit cancelled-result record.
     * @param request Request that was cancelled.
     * @param snapshot Source snapshot, when one was captured.
     * @param diagnostic User-facing cancellation reason.
     * @return A Cancelled result with provenance when available.
     */
    [[nodiscard]] static AnalysisResult cancelled(
        const AnalysisRequest& request,
        const std::optional<MeasurementSnapshot>& snapshot,
        const QString& diagnostic);

    /**
     * @brief Converts legacy series into a non-authoritative typed dataset.
     * @param data Legacy analysis output.
     * @return Dataset preserving legacy x/y values and explicit histogram limits.
     */
    [[nodiscard]] static std::shared_ptr<const PlotDataset> toPlotDataset(
        const AnalysisData& data);

private:
    [[nodiscard]] static AnalysisResult baseResult(
        const AnalysisRequest& request,
        const std::optional<MeasurementSnapshot>& snapshot);
    /**
     * @brief Populates result sample accounting from statistics or plotted data.
     * @param data Legacy analysis output containing source rows or plot samples.
     * @param counts Result accounting structure to update.
     */
    static void populateSampleCounts(const AnalysisData& data, AnalysisSampleCounts& counts);
};
