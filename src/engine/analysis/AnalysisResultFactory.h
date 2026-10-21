#pragma once

/**
 * @file AnalysisResultFactory.h
 * @brief Publishes canonical analysis datasets with immutable provenance.
 */

#include "engine/analysis/AnalysisResult.h"
#include "engine/analysis/MeasurementSnapshot.h"

#include <optional>

/**
 * @brief Creates immutable result records from canonical series and measurement rows.
 *
 * This factory owns no widgets and does not reinterpret numeric values. It
 * records output, explicit status, and request-time provenance.
 */
class AnalysisResultFactory final
{
public:
    /**
     * @brief Publishes one dataset and assigns an explicit result state.
     * @param data Existing analysis output.
     * @param request Request that produced the output.
     * @param snapshot Immutable source snapshot used for calculation.
     * @param parentResultId Optional result being recalculated from an edit.
     * @return A mutable result ready to publish as const shared data.
     */
    [[nodiscard]] static AnalysisResult fromDataset(
        AnalysisDataset data,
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


private:
    [[nodiscard]] static AnalysisResult baseResult(
        const AnalysisRequest& request,
        const std::optional<MeasurementSnapshot>& snapshot);
    /**
     * @brief Copies source observation accounting or aggregates authoritative metric counts.
     * @param data Canonical output carrying source counts or reduced metric rows.
     * @param counts Result accounting structure to update.
     */
    static void populateSampleCounts(const AnalysisDataset& data, AnalysisSampleCounts& counts);
};
