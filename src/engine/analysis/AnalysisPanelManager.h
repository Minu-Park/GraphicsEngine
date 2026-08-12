#pragma once

/**
 * @file AnalysisPanelManager.h
 * @brief Owns the embedded analysis panel and its data/visibility lifecycle.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QObject>
#include <QHash>
#include <QPointer>
class QTabWidget;
class QWidget;
class PlotViewWidget;

class AnalysisPanelManager final : public QObject
{
    Q_OBJECT

public:
    explicit AnalysisPanelManager(QWidget* panelParent, QObject* parent = nullptr);

    [[nodiscard]] QWidget* widget() const noexcept;
    [[nodiscard]] bool isPanelVisible() const noexcept;

    void show(const AnalysisData& data);
    void updateLineProfile(PlotViewWidget* target, const AnalysisData& data);
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    void closeRegion(std::uint64_t regionId);
    void setPanelVisible(bool visible);
    void setVisibilitySuppressed(bool suppressed);
    void closeAll();

signals:
    void lineProfileLineEdited(PlotViewWidget* source, QLine line);
    void activeRegionChanged(std::uint64_t regionId);
    void visibilityChanged(bool visible);
    void hasAnalysisChanged(bool available);

private:
    [[nodiscard]] QString uniqueTabTitle(const QString& baseTitle) const;
    void addTabCloseButton(int index, QWidget* tab);
    void closeTab(int index);
    void addPlotTab(const AnalysisData& data);
    void addStatisticsTab(const AnalysisData& data);
    void applyVisibility();
    void emitActiveRegion();
    void removeRegionTabReference(QWidget* tab);
    [[nodiscard]] static std::uint64_t regionTabKey(AnalysisMode mode, std::uint64_t regionId) noexcept;

private:
    QWidget* m_panel = nullptr;
    QTabWidget* m_tabs = nullptr;
    QHash<std::uint64_t, QPointer<PlotViewWidget>> m_regionTabs;
    bool m_hasAnalysis = false;
    bool m_requestedVisible = false;
    bool m_visibilitySuppressed = false;
};
