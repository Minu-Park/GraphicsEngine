#include "GraphDialogManager.h"

#include "graphics/GraphViewWidget.h"
#include "graphics/StatisticViewWidget.h"

#include <QDialog>
#include <QVBoxLayout>

#include <algorithm>

GraphDialogManager::GraphDialogManager(QWidget* dialogParent, QObject* parent)
    : QObject(parent)
    , m_dialogParent(dialogParent)
{
}

void GraphDialogManager::show(const GraphData& data)
{
    if (data.mode == GraphMode::StatisticsBar)
    {
        showStatisticsData(data);
    }
    else if (data.mode == GraphMode::LineProfile)
    {
        showLineProfileData(data);
    }
    else
    {
        showGraphData(data);
    }
}

void GraphDialogManager::closeAll()
{
    if (!m_lineProfileDialog.isNull())
    {
        m_lineProfileDialog->close();
    }
    for (const QPointer<QDialog>& dialog : m_graphDialogs)
    {
        if (!dialog.isNull())
        {
            dialog->close();
        }
    }
    m_graphDialogs.clear();
    for (const QPointer<QDialog>& dialog : m_statisticDialogs)
    {
        if (!dialog.isNull())
        {
            dialog->close();
        }
    }
    m_statisticDialogs.clear();
}

void GraphDialogManager::showGraphData(const GraphData& data)
{
    auto* dialog = new QDialog(m_dialogParent);
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setWindowTitle(data.title.isEmpty() ? tr("Graph View") : data.title);

    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(4, 4, 4, 4);
    auto* graph = new GraphViewWidget(dialog);
    graph->setGraphData(data);
    layout->addWidget(graph);

    m_graphDialogs.push_back(dialog);
    connect(dialog, &QObject::destroyed, this, [this, dialog]()
    {
        std::erase_if(m_graphDialogs, [dialog](const QPointer<QDialog>& candidate)
        {
            return candidate.isNull() || candidate == dialog;
        });
    });

    dialog->adjustSize();
    dialog->show();
}

void GraphDialogManager::showLineProfileData(const GraphData& data)
{
    if (m_lineProfileDialog.isNull() || m_lineProfileGraph.isNull())
    {
        auto* dialog = new QDialog(m_dialogParent);
        dialog->setAttribute(Qt::WA_DeleteOnClose, true);
        dialog->setWindowTitle(data.title.isEmpty() ? tr("Line Profile") : data.title);

        auto* layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(4, 4, 4, 4);
        auto* graph = new GraphViewWidget(dialog);
        layout->addWidget(graph);

        connect(graph, &GraphViewWidget::lineProfileLineEdited, this, &GraphDialogManager::lineProfileLineEdited);
        connect(dialog, &QObject::destroyed, this, [this]()
        {
            m_lineProfileDialog = nullptr;
            m_lineProfileGraph = nullptr;
        });

        m_lineProfileDialog = dialog;
        m_lineProfileGraph = graph;
        graph->setGraphData(data);
        dialog->adjustSize();
        dialog->show();
        return;
    }

    m_lineProfileDialog->setWindowTitle(data.title.isEmpty() ? tr("Line Profile") : data.title);
    m_lineProfileGraph->setGraphData(data);
    m_lineProfileDialog->show();
    m_lineProfileDialog->raise();
}

void GraphDialogManager::showStatisticsData(const GraphData& data)
{
    auto* dialog = new QDialog(m_dialogParent);
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setWindowTitle(data.title.isEmpty() ? tr("Statistic View") : data.title);
    dialog->resize(560, 220);

    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(8, 8, 8, 8);
    auto* statistics = new StatisticViewWidget(dialog);
    statistics->setGraphData(data);
    layout->addWidget(statistics);

    m_statisticDialogs.push_back(dialog);
    connect(dialog, &QObject::destroyed, this, [this, dialog]()
    {
        std::erase_if(m_statisticDialogs, [dialog](const QPointer<QDialog>& candidate)
        {
            return candidate.isNull() || candidate == dialog;
        });
    });

    dialog->show();
}
