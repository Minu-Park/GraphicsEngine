#pragma once

/**
 * @file AnalysisPanelManager.h
 * @brief Owns the embedded analysis panel and its data/visibility lifecycle.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QObject>
#include <QHash>
#include <QPointer>
#include <QVector>
class QTabWidget;
class QWidget;
class PlotViewWidget;
class StatisticsTableWidget;

class AnalysisPanelManager final : public QObject
{
    Q_OBJECT

public:
    explicit AnalysisPanelManager(QWidget* panelParent, QObject* parent = nullptr);

    [[nodiscard]] QWidget* widget() const noexcept;
    [[nodiscard]] bool isPanelVisible() const noexcept;
    /** @brief Returns whether any analysis result tab is retained. */
    [[nodiscard]] bool hasAnalysis() const noexcept;

    /**
     * @brief Shows an analysis result in a new result tab.
     * @note Statistics results remain in the shared Statistics tab; plot results are never
     *       replaced by a later request with the same mode and region.
     */
    void show(const AnalysisData& data);
    /**
     * @brief Updates the line geometry represented by an existing profile tab.
     * @param target Existing line-profile plot tab being edited.
     * @param data Recomputed profile data for the edited line.
     * @note This explicit edit path updates the selected tab; new analysis requests use show().
     */
    void updateLineProfile(PlotViewWidget* target, const AnalysisData& data);
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    /** @brief Closes all result tabs associated with one source-qualified region. */
    void closeRegion(const AnalysisRegionKey& regionKey);
    void setPanelVisible(bool visible);
    void setVisibilitySuppressed(bool suppressed);
    void closeAll();

signals:
    void lineProfileLineEdited(PlotViewWidget* source, QLine line);
    void activeRegionChanged(AnalysisRegionKey regionKey);
    void visibilityChanged(bool visible);
    void hasAnalysisChanged(bool available);

private:
    /** @brief Returns a non-conflicting result-tab title using a dash-number suffix. */
    [[nodiscard]] QString uniqueTabTitle(const QString& baseTitle) const;
    void addTabCloseButton(int index, QWidget* tab);
    void closeTab(int index);
    void addPlotTab(const AnalysisData& data);
    /** @brief Creates the shared Statistics tab when the first statistics entry arrives. */
    void ensureStatisticsTab();
    /**
     * @brief Appends the entries produced by the Statistics tool with their output time.
     * @param data Statistics result whose channel rows should be retained.
     */
    void appendStatisticsEntry(const AnalysisData& data);
    /** @brief Refreshes the shared Statistics table and keeps a useful active region. */
    void refreshStatisticsWidget(const AnalysisRegionKey& preferredRegionKey);
    /** @brief Discards all retained Statistics entries while keeping the shared tab available. */
    void clearStatisticsEntries();
    /**
     * @brief Removes one retained Statistics row by its output-order index.
     * @param row Zero-based retained row index to remove.
     */
    void removeStatisticsEntryAt(int row);
    /** @brief Removes all shared Statistics entries belonging to one region. */
    void removeStatisticsEntries(const AnalysisRegionKey& regionKey);
    /** @brief Closes the shared Statistics tab after its last entry is removed. */
    void closeStatisticsTab();
    /** @brief Returns shared Statistics entries in their retained output order. */
    [[nodiscard]] QVector<AnalysisData> statisticsEntries() const;
    void applyVisibility();
    void emitActiveRegion();
    void removeRegionTabReference(QWidget* tab);
    [[nodiscard]] static AnalysisTabKey regionTabKey(AnalysisMode mode, const AnalysisRegionKey& regionKey) noexcept;

private:
    QWidget* m_panel = nullptr;
    QTabWidget* m_tabs = nullptr;
    QMultiHash<AnalysisTabKey, QPointer<QWidget>> m_regionTabs;
    QPointer<StatisticsTableWidget> m_statisticsWidget;
    QVector<AnalysisData> m_statisticsEntries;
    bool m_hasAnalysis = false;
    bool m_requestedVisible = false;
    bool m_visibilitySuppressed = false;
};
