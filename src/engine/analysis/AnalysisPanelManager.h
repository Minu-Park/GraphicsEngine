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

    /** @brief Shows or updates the result tab for an analysis result. */
    void show(const AnalysisData& data);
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
    [[nodiscard]] QString uniqueTabTitle(const QString& baseTitle) const;
    void addTabCloseButton(int index, QWidget* tab);
    void closeTab(int index);
    void addPlotTab(const AnalysisData& data);
    /** @brief Creates the shared Statistics tab when the first statistics entry arrives. */
    void ensureStatisticsTab();
    /** @brief Adds or replaces the statistics entry produced by one analysis tool. */
    void upsertStatisticsEntry(const AnalysisData& data);
    /** @brief Refreshes the shared Statistics table and keeps a useful active region. */
    void refreshStatisticsWidget(const AnalysisRegionKey& preferredRegionKey);
    /** @brief Removes all shared Statistics entries belonging to one region. */
    void removeStatisticsEntries(const AnalysisRegionKey& regionKey);
    /** @brief Closes the shared Statistics tab after its last entry is removed. */
    void closeStatisticsTab();
    /** @brief Returns shared Statistics entries in deterministic display order. */
    [[nodiscard]] QVector<AnalysisData> statisticsEntries() const;
    void applyVisibility();
    void emitActiveRegion();
    void removeRegionTabReference(QWidget* tab);
    [[nodiscard]] static AnalysisTabKey regionTabKey(AnalysisMode mode, const AnalysisRegionKey& regionKey) noexcept;

private:
    QWidget* m_panel = nullptr;
    QTabWidget* m_tabs = nullptr;
    QHash<AnalysisTabKey, QPointer<QWidget>> m_regionTabs;
    QPointer<StatisticsTableWidget> m_statisticsWidget;
    QHash<AnalysisTabKey, AnalysisData> m_statisticsEntries;
    bool m_hasAnalysis = false;
    bool m_requestedVisible = false;
    bool m_visibilitySuppressed = false;
};
