#pragma once

/**
 * @file AnalysisPanelManager.h
 * @brief Owns the embedded analysis panel and its data/visibility lifecycle.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QObject>
#include <QPointer>

class QTabWidget;
class QToolButton;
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
    void setPanelVisible(bool visible);
    void setVisibilitySuppressed(bool suppressed);
    void closeAll();

signals:
    void lineProfileLineEdited(QLine line);
    void visibilityChanged(bool visible);
    void hasAnalysisChanged(bool available);

private:
    [[nodiscard]] QString uniqueTabTitle(const QString& baseTitle) const;
    void addPlotTab(const AnalysisData& data);
    void addStatisticsTab(const AnalysisData& data);
    void applyVisibility();
    void resetActivePlotView();

private:
    QWidget* m_panel = nullptr;
    QTabWidget* m_tabs = nullptr;
    QToolButton* m_fitButton = nullptr;
    QPointer<PlotViewWidget> m_lineProfileUpdateTarget;
    bool m_hasAnalysis = false;
    bool m_requestedVisible = false;
    bool m_visibilitySuppressed = false;
};
