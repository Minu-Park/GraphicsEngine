#pragma once

/**
 * @file AnalysisResultStore.h
 * @brief Owns published immutable analysis results.
 */

#include "engine/analysis/AnalysisResult.h"

#include <QVector>

/**
 * @brief Small ordered store for result lifetime and explicit deletion.
 *
 * The store owns shared immutable records rather than widget pointers. A
 * future controller can replace the vector with a bounded policy without
 * changing the AnalysisResult contract.
 */
class AnalysisResultStore final
{
public:
    /**
     * @brief Publishes one result and returns its immutable shared record.
     * @param result Result to publish.
     * @return Shared immutable result retained by the store.
     */
    [[nodiscard]] AnalysisResultPtr append(AnalysisResult result);

    /**
     * @brief Removes one result by ID.
     * @param resultId ID to remove.
     * @return true when a result was removed.
     */
    bool remove(const QUuid& resultId);

    /**
     * @brief Removes all results belonging to one source-qualified region.
     * @param regionKey Region identity to remove.
     * @return Number of removed results.
     * @note This is an explicit store operation. ROI lifecycle code must not call it implicitly.
     */
    int removeRegion(const AnalysisRegionKey& regionKey);

    /** @brief Releases every retained result. */
    void clear();

    /** @brief Returns retained results in publication order. */
    [[nodiscard]] QVector<AnalysisResultPtr> results() const;

    /**
     * @brief Checks whether a published result is still retained.
     * @param resultId Result ID to find.
     * @return true when a queued presenter may still display the result.
     */
    [[nodiscard]] bool contains(const QUuid& resultId) const;

    /** @brief Returns the number of retained results. */
    [[nodiscard]] int size() const noexcept;

private:
    QVector<AnalysisResultPtr> m_results;
};
