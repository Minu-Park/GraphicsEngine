#pragma once

/**
 * @file AnalysisDialogManager.h
 * @brief Owns analysis plot/statistics dialog creation, reuse, and close policy.
 *
 * Keeps window ownership out of GraphicsEngine and forwards only LineProfile
 * coordinate edit signals back to the engine.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QObject>
#include <QPointer>

#include <vector>

class QDialog;
class QWidget;
class PlotViewWidget;

class AnalysisDialogManager final : public QObject
{
    Q_OBJECT

public:
    explicit AnalysisDialogManager(QWidget* dialogParent, QObject* parent = nullptr);

    void show(const AnalysisData& data);
    void closeAll();

signals:
    void lineProfileLineEdited(QLine line);

private:
    void showPlotData(const AnalysisData& data);
    void showLineProfileData(const AnalysisData& data);
    void showStatisticsData(const AnalysisData& data);

private:
    QWidget* m_dialogParent = nullptr;
    QPointer<QDialog> m_lineProfileDialog;
    QPointer<PlotViewWidget> m_lineProfilePlot;
    std::vector<QPointer<QDialog>> m_plotDialogs;
    std::vector<QPointer<QDialog>> m_statisticsDialogs;
};
