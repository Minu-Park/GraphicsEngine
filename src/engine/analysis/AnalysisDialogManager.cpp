#include "AnalysisDialogManager.h"

#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QDialog>
#include <QVBoxLayout>

#include <algorithm>

AnalysisDialogManager::AnalysisDialogManager(QWidget* dialogParent, QObject* parent)
    : QObject(parent)
    , m_dialogParent(dialogParent)
{
}

void AnalysisDialogManager::show(const AnalysisData& data)
{
    if (data.mode == AnalysisMode::Statistics)
    {
        showStatisticsData(data);
    }
    else if (data.mode == AnalysisMode::LineProfile)
    {
        showLineProfileData(data);
    }
    else
    {
        showPlotData(data);
    }
}

void AnalysisDialogManager::closeAll()
{
    if (!m_lineProfileDialog.isNull())
    {
        m_lineProfileDialog->close();
    }
    for (const QPointer<QDialog>& dialog : m_plotDialogs)
    {
        if (!dialog.isNull())
        {
            dialog->close();
        }
    }
    m_plotDialogs.clear();
    for (const QPointer<QDialog>& dialog : m_statisticsDialogs)
    {
        if (!dialog.isNull())
        {
            dialog->close();
        }
    }
    m_statisticsDialogs.clear();
}

void AnalysisDialogManager::showPlotData(const AnalysisData& data)
{
    auto* dialog = new QDialog(m_dialogParent);
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setWindowTitle(data.title.isEmpty() ? tr("Plot View") : data.title);

    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(4, 4, 4, 4);
    auto* plot = new PlotViewWidget(dialog);
    plot->setAnalysisData(data);
    layout->addWidget(plot);

    m_plotDialogs.push_back(dialog);
    connect(dialog, &QObject::destroyed, this, [this, dialog]()
    {
        m_plotDialogs.erase(
            std::remove_if(m_plotDialogs.begin(), m_plotDialogs.end(), [dialog](const QPointer<QDialog>& candidate)
            {
                return candidate.isNull() || candidate == dialog;
            }),
            m_plotDialogs.end());
    });

    dialog->adjustSize();
    dialog->show();
}

void AnalysisDialogManager::showLineProfileData(const AnalysisData& data)
{
    if (m_lineProfileDialog.isNull() || m_lineProfilePlot.isNull())
    {
        auto* dialog = new QDialog(m_dialogParent);
        dialog->setAttribute(Qt::WA_DeleteOnClose, true);
        dialog->setWindowTitle(data.title.isEmpty() ? tr("Line Profile") : data.title);

        auto* layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(4, 4, 4, 4);
        auto* plot = new PlotViewWidget(dialog);
        layout->addWidget(plot);

        connect(plot, &PlotViewWidget::lineProfileLineEdited, this, &AnalysisDialogManager::lineProfileLineEdited);
        connect(dialog, &QObject::destroyed, this, [this]()
        {
            m_lineProfileDialog = nullptr;
            m_lineProfilePlot = nullptr;
        });

        m_lineProfileDialog = dialog;
        m_lineProfilePlot = plot;
        plot->setAnalysisData(data);
        dialog->adjustSize();
        dialog->show();
        return;
    }

    m_lineProfileDialog->setWindowTitle(data.title.isEmpty() ? tr("Line Profile") : data.title);
    m_lineProfilePlot->setAnalysisData(data);
    m_lineProfileDialog->show();
    m_lineProfileDialog->raise();
}

void AnalysisDialogManager::showStatisticsData(const AnalysisData& data)
{
    auto* dialog = new QDialog(m_dialogParent);
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setWindowTitle(data.title.isEmpty() ? tr("Statistics") : data.title);
    dialog->resize(560, 220);

    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(8, 8, 8, 8);
    auto* statistics = new StatisticsTableWidget(dialog);
    statistics->setAnalysisData(data);
    layout->addWidget(statistics);

    m_statisticsDialogs.push_back(dialog);
    connect(dialog, &QObject::destroyed, this, [this, dialog]()
    {
        m_statisticsDialogs.erase(
            std::remove_if(m_statisticsDialogs.begin(), m_statisticsDialogs.end(), [dialog](const QPointer<QDialog>& candidate)
            {
                return candidate.isNull() || candidate == dialog;
            }),
            m_statisticsDialogs.end());
    });

    dialog->show();
}
