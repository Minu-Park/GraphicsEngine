#include "StatisticsTableWidget.h"

#include <QAbstractItemView>
#include <QHeaderView>
#include <QTableWidget>
#include <QVBoxLayout>

StatisticsTableWidget::StatisticsTableWidget(QWidget* parent)
    : QWidget(parent)
    , m_table(new QTableWidget(this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_table);

    m_table->setColumnCount(6);
    m_table->setHorizontalHeaderLabels({
        tr("Channel"),
        tr("Count"),
        tr("Min"),
        tr("Max"),
        tr("Mean"),
        tr("StdDev")
    });
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
}

void StatisticsTableWidget::setAnalysisData(const AnalysisData& data)
{
    m_table->setRowCount(data.statistics.size());

    for (int row = 0; row < data.statistics.size(); ++row)
    {
        const AnalysisStatistics& stats = data.statistics[row];
        const QStringList values = {
            stats.name,
            QString::number(stats.count),
            QString::number(stats.minimum, 'f', 3),
            QString::number(stats.maximum, 'f', 3),
            QString::number(stats.mean, 'f', 3),
            QString::number(stats.stddev, 'f', 3)
        };

        for (int column = 0; column < values.size(); ++column)
        {
            m_table->setItem(row, column, new QTableWidgetItem(values[column]));
        }
    }

    m_table->resizeColumnsToContents();
}
