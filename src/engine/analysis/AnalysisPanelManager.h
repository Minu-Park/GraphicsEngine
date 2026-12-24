#pragma once

#include "GraphicsEngineExport.h"

/**
 * @file AnalysisPanelManager.h
 * @brief Owns the embedded analysis panel and its data/visibility lifecycle.
 */

#include "graphics/data/GraphicsLengthDisplayUnit.h"
#include "engine/analysis/AnalysisResult.h"

#include <QObject>
#include <QHash>
#include <QPointer>
#include <QVector>

#include <functional>
#include <memory>

class QTabWidget;
class QWidget;
class PlotViewWidget;
class StatisticsTableWidget;

class GRAPHICSENGINE_EXPORT AnalysisPanelManager final : public QObject
{
    Q_OBJECT

public:
    explicit AnalysisPanelManager(QWidget* panelParent, QObject* parent = nullptr);

    [[nodiscard]] QWidget* widget() const noexcept;
    /** @brief Returns whether any analysis result tab is retained. */
    [[nodiscard]] bool hasAnalysis() const noexcept;
    /**
     * @brief Sets how a page ID is shown to the user in Measure rows.
     * @param resolver Returns the display name of the page, or an empty string for the implicit source.
     *        Without a resolver Measure rows show the region's source ID.
     */
    void setSourceLabelResolver(std::function<QString(const QString&)> resolver);

    /**
     * @brief Shows an analysis result in a result tab.
     * @note Measure results remain in the shared Measure tab; plot results are never
     *       replaced by a later independent request with the same mode and region.
     *       A Histogram recalculation explicitly linked to a visible parent result
     *       refreshes that parent's plot view while retaining both immutable records.
     *       Plots and Measure rows consume the same canonical dataset contract.
     */
    void show(const AnalysisDataset& data);
    /**
     * @brief Shows a published immutable result, including Empty/Error states.
     * @param result Result record whose payload or diagnostic is presented.
     * @note Non-ready results create a visible status tab instead of being dropped.
     */
    void show(const AnalysisResultPtr& result);
    /**
     * @brief Publishes a recalculated line profile without mutating an old tab.
     * @param target Existing line-profile plot tab being edited.
     * @param data Recomputed profile data for the edited line.
     * @note The old result remains immutable and the recalculation is presented
     *       as a new result tab.
     */
    void updateLineProfile(PlotViewWidget* target, const AnalysisDataset& data);
    /** @brief Finds the exact live plot representing a result; closed/replaced tabs return null. */
    [[nodiscard]] PlotViewWidget* plotForResult(const QUuid& resultId) const;
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    /**
     * @brief Closes visible result views associated with one source-qualified region.
     * @note This is a view operation; the immutable result store is not modified.
     */
    void closeRegion(const AnalysisRegionKey& regionKey);
    void setPanelVisible(bool visible);
    void setVisibilitySuppressed(bool suppressed);
    /**
     * @brief Closes visible result views and clears the panel's Measure rows.
     * @note The owning result store must be cleared separately for a full Results action.
     */
    void closeAll();
    /** @brief Closes only plots/status tabs/Measure rows belonging to an exact result, retaining measurements. */
    bool closeResultViews(const QUuid& resultId);
    /** @brief Returns whether any plot tab, status tab, or Measure row currently presents the result. */
    [[nodiscard]] bool hasResultView(const QUuid& resultId) const;
    /** @brief Returns the ordered, deduplicated result IDs currently presented by this panel. */
    [[nodiscard]] QVector<QUuid> presentedResultIds() const;
    /**
     * @brief Closes every presented view whose owning result belongs to one source.
     * @param sourceId Source ID recorded for the presented results; an empty ID denotes the untagged/default source.
     * @return The result IDs that were presented for the source, in presentation order.
     * @note This is a view operation like closeResultViews(); the immutable result store is not modified.
     */
    QVector<QUuid> closeResultsForSource(const QString& sourceId);
    /**
     * @brief Presents each non-null result once, skipping results already presented here.
     * @param results Immutable results to project into this panel without copying their payloads.
     */
    void presentResults(const QVector<AnalysisResultPtr>& results);
    /** @brief Enables the optional per-output-row controls on the shared Measure table. */
    void setStatisticsLiveControlsVisible(bool visible);
    /** @brief Updates one Measure output row's state without emitting a user action. */
    void setStatisticsLiveModeState(int row, bool live, bool available = true);
    /** @brief Returns the stable owner token for a retained Measure row, or null. */
    [[nodiscard]] QUuid statisticsEntryIdAt(int row) const;
    /** @brief Updates a row only when its owner token, source-qualified region and field match. */
    [[nodiscard]] bool updateStatisticsEntryAt(int row, const QUuid& entryId, const AnalysisDataset& data);

signals:
    /** @brief Observes the immutable result and native view after panel presentation. */
    void resultPresented(AnalysisResultPtr result, QWidget* view);
    void lineProfileLineEdited(PlotViewWidget* source, QLine line);
    /** Requests a Histogram rebuild from the original source snapshot. */
    void histogramBinSettingsRequested(PlotViewWidget* plot, const QUuid& resultId, AnalysisRequest request);
    /** Requests a mode change for one native plot view. */
    void plotLiveModeRequested(PlotViewWidget* plot, bool live);
    /** Requests a mode change for one flattened Measure output row. */
    void statisticsLiveModeRequested(int row, bool live);
    /** Reports newly appended Measure rows and their immutable source record. */
    void statisticsResultAppended(int firstRow, AnalysisResultPtr result);
    /** @brief Publishes the complete surviving owner-to-row map once after a removal batch or clear. */
    void statisticsRowsReindexed(const QHash<QUuid, int>& rows);
    void activeRegionChanged(AnalysisRegionKey regionKey);
    void visibilityChanged(bool visible);
    void hasAnalysisChanged(bool available);

private:
    /** @brief Returns a non-conflicting result-tab title using a dash-number suffix. */
    [[nodiscard]] QString uniqueTabTitle(const QString& baseTitle) const;
    void addTabCloseButton(int index, QWidget* tab);
    void closeTab(int index);
    void addPlotTab(const AnalysisDataset& data,
                    const QUuid& resultId = QUuid(),
                    const AnalysisRequest& request = {},
                    const QString& sourceId = {});
    /** @brief Creates the shared Measure tab when the first scalar result arrives. */
    void ensureStatisticsTab();
    /**
     * @brief Appends the entries produced by Measure with their output time.
     * @param data Measurement result whose channel rows should be retained.
     */
    void appendStatisticsEntry(const AnalysisDataset& data, const QUuid& resultId, const QString& sourceId = {});
    /** @brief Refreshes the shared Measure table and keeps a useful active region. */
    void refreshStatisticsWidget(const AnalysisRegionKey& preferredRegionKey);
    /** @brief Discards all retained Measure entries while keeping the shared tab available. */
    void clearStatisticsEntries();
    /**
     * @brief Removes one retained Measure row by its output-order index.
     * @param row Zero-based retained row index to remove.
     */
    void removeStatisticsEntryAt(int row);
    /** @brief Normalizes original row indexes, removes them in one batch, then publishes one map. */
    void removeStatisticsRows(QVector<int> rows, bool closeEmptyTab = true);
    void publishStatisticsRows();
    /** @brief Removes all shared Measure entries belonging to one region. */
    void removeStatisticsEntries(const AnalysisRegionKey& regionKey);
    /** @brief Closes the shared Measure tab after its last entry is removed. */
    void closeStatisticsTab();
    /** @brief Returns shared Measure entries in their retained output order. */
    [[nodiscard]] QVector<AnalysisDataset> statisticsEntries() const;
    void applyVisibility();
    void emitActiveRegion();
    void removeRegionTabReference(QWidget* tab);
    /**
     * @brief Shows one ready result, refreshing a linked Histogram view in place when applicable.
     * @param data Canonical analysis dataset to present.
     * @param resultId Immutable result identity represented by the view.
     * @param request Request metadata used by the plot controls.
     * @param parentResultId Optional visible result that this result recalculates.
     */
    void showReadyData(const AnalysisDataset& data,
                       const QUuid& resultId,
                       const AnalysisRequest& request,
                       const std::optional<QUuid>& parentResultId,
                       const QString& sourceId = {});
    void addStatusTab(const AnalysisResult& result);
    /** @brief Returns the effective source ID recorded for a presented result. */
    [[nodiscard]] static QString effectiveSourceId(const AnalysisResult& result);
    /** @brief Returns every source ID recorded for a presented view or Measure row of a result. */
    [[nodiscard]] QVector<QString> sourceIdsForResult(const QUuid& resultId) const;
    /** @brief Returns whether any recorded source ID of a result matches the canonical source ID. */
    [[nodiscard]] bool resultMatchesSource(const QUuid& resultId, const QString& sourceId) const;
    /** @brief Resolves an existing result view for idempotent presentation. */
    [[nodiscard]] QWidget* tabForResult(const QUuid& resultId) const;
    [[nodiscard]] static AnalysisTabKey regionTabKey(AnalysisMode mode, const AnalysisRegionKey& regionKey) noexcept;

private:
    QWidget* m_panel = nullptr;
    QTabWidget* m_tabs = nullptr;
    QMultiHash<AnalysisTabKey, QPointer<QWidget>> m_regionTabs;
    QPointer<StatisticsTableWidget> m_statisticsWidget;
    struct MeasureEntry { AnalysisDataset data; QUuid resultId; QUuid entryId = QUuid::createUuid(); QString sourceId; };
    QVector<MeasureEntry> m_statisticsEntries;
    QHash<QUuid, QString> m_resultSourceIds;
    std::function<QString(const QString&)> m_sourceLabelResolver;
    bool m_hasAnalysis = false;
    bool m_requestedVisible = false;
    bool m_visibilitySuppressed = false;
};
