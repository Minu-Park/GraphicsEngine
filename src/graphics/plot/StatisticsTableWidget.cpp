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
    m_sourceData = data;
    rebuildDisplayedData();
}

void StatisticsTableWidget::setLengthDisplayUnit(const GraphicsLengthDisplayUnit unit)
{
    if (m_lengthDisplayUnit == unit)
    {
        return;
    }

    m_lengthDisplayUnit = unit;
    rebuildDisplayedData();
}

void StatisticsTableWidget::rebuildDisplayedData()
{
    m_data = m_sourceData;
    m_data.statisticsUnit = m_sourceData.statisticsUnit;
    if (m_sourceData.statisticsUnit.has_value())
    {
        const GraphicsLengthUnit targetUnit = resolveGraphicsLengthUnit(
            m_lengthDisplayUnit,
            *m_sourceData.statisticsUnit);
        if (targetUnit != *m_sourceData.statisticsUnit)
        {
            for (AnalysisStatistics& stats : m_data.statistics)
            {
                stats.minimum = convertGraphicsLength(stats.minimum, *m_sourceData.statisticsUnit, targetUnit);
                stats.maximum = convertGraphicsLength(stats.maximum, *m_sourceData.statisticsUnit, targetUnit);
                stats.mean = convertGraphicsLength(stats.mean, *m_sourceData.statisticsUnit, targetUnit);
                stats.stddev = convertGraphicsLength(stats.stddev, *m_sourceData.statisticsUnit, targetUnit);
            }
        }
        m_data.statisticsUnit = targetUnit;
    }

    m_table->setRowCount(m_data.statistics.size());

    for (int row = 0; row < m_data.statistics.size(); ++row)
    {
        const AnalysisStatistics& stats = m_data.statistics[row];
        const QString name = m_data.statisticsUnit.has_value()
            ? QStringLiteral("%1 (%2)")
                  .arg(stats.name,
                       QString::fromUtf8(graphicsLengthUnitSymbol(*m_data.statisticsUnit)))
            : stats.name;
        const QStringList values = {
            name,
            QString::number(stats.count),
            QString::number(stats.minimum, 'g', 8),
            QString::number(stats.maximum, 'g', 8),
            QString::number(stats.mean, 'g', 8),
            QString::number(stats.stddev, 'g', 8)
        };

        for (int column = 0; column < values.size(); ++column)
        {
            m_table->setItem(row, column, new QTableWidgetItem(values[column]));
        }
    }

    m_table->resizeColumnsToContents();
}
