#pragma once

/**
 * @file GraphDialogManager.h
 * @brief Owns graph/statistics dialog creation, reuse, and close policy.
 *
 * Keeps window ownership out of GraphicsEngine and forwards only LineProfile
 * coordinate edit signals back to the engine.
 */

#include "engine/graph/GraphTypes.h"

#include <QObject>
#include <QPointer>

#include <vector>

class QDialog;
class QWidget;
class GraphViewWidget;

class GraphDialogManager final : public QObject
{
    Q_OBJECT

public:
    explicit GraphDialogManager(QWidget* dialogParent, QObject* parent = nullptr);

    void show(const GraphData& data);
    void closeAll();

signals:
    void lineProfileLineEdited(QLine line);

private:
    void showGraphData(const GraphData& data);
    void showLineProfileData(const GraphData& data);
    void showStatisticsData(const GraphData& data);

private:
    QWidget* m_dialogParent = nullptr;
    QPointer<QDialog> m_lineProfileDialog;
    QPointer<GraphViewWidget> m_lineProfileGraph;
    std::vector<QPointer<QDialog>> m_graphDialogs;
    std::vector<QPointer<QDialog>> m_statisticDialogs;
};
