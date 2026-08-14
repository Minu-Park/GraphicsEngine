#include "StatisticsTableWidget.h"

#include <QAbstractItemView>
#include <QHeaderView>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
/**
 * @brief Formats the source-qualified region label shown in the shared table.
 * @param data Analysis result owning the displayed region.
 * @return Full-image or shape-prefixed region label, optionally qualified by source.
 */
[[nodiscard]] QString regionLabel(const AnalysisData& data)
{
    QString label;
    if (data.region.id == 0)
    {
        label = QStringLiteral("Full Image");
    }
    else
    {
        const QChar prefix = data.region.shape == AnalysisRegionShape::Line
            ? QLatin1Char('L')
            : QLatin1Char('R');
        label = QStringLiteral("%1%2")
            .arg(prefix)
            .arg(static_cast<qulonglong>(data.region.id));
    }

    const QString sourceId = data.region.sourceId.trimmed();
    if (!sourceId.isEmpty() && sourceId != QStringLiteral("__default__"))
    {
        return QStringLiteral("%1 / %2").arg(sourceId, label);
    }
    return label;
}

/**
 * @brief Returns the user-facing analysis tool name for a table row.
 * @param mode Analysis mode that produced the row.
 * @return Short tool label suitable for the shared Statistics table.
 */
[[nodiscard]] QString analysisModeLabel(const AnalysisMode mode)
{
    switch (mode)
    {
    case AnalysisMode::LineProfile:
        return QStringLiteral("Line Profile");
    case AnalysisMode::Histogram:
        return QStringLiteral("Histogram");
    case AnalysisMode::ProjectionProfile:
        return QStringLiteral("Projection");
    case AnalysisMode::Statistics:
        return QStringLiteral("Statistics");
    }
    return QStringLiteral("Analysis");
}
}

StatisticsTableWidget::StatisticsTableWidget(QWidget* parent)
    : QWidget(parent)
    , m_table(new QTableWidget(this))
{
    m_table->setObjectName(QStringLiteral("AnalysisStatisticsTable"));
    auto* layout = new QVBoxLayout(this);
    layout->setObjectName(QStringLiteral("AnalysisStatisticsTableLayout"));
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_table);

    m_table->setColumnCount(8);
    m_table->setHorizontalHeaderLabels({
        tr("Region"),
        tr("Tool"),
        tr("Channel"),
        tr("Count"),
        tr("Min"),
        tr("Max"),
        tr("Average"),
        tr("Standard Deviation")
    });
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
}

void StatisticsTableWidget::setAnalysisData(const AnalysisData& data)
{
    setEntries({data}, data.region.key());
}

void StatisticsTableWidget::setEntries(const QVector<AnalysisData>& entries,
                                       const AnalysisRegionKey& activeRegionKey)
{
    m_sourceEntries = entries;
    m_activeRegionKey = activeRegionKey;
    if (m_sourceEntries.isEmpty())
    {
        m_activeRegionKey = {};
    }
    else
    {
        const auto activeEntry = std::find_if(
            m_sourceEntries.cbegin(),
            m_sourceEntries.cend(),
            [this](const AnalysisData& data)
            {
                return data.region.key() == m_activeRegionKey;
            });
        if (activeEntry == m_sourceEntries.cend())
        {
            m_activeRegionKey = m_sourceEntries.front().region.key();
        }
    }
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

AnalysisRegionKey StatisticsTableWidget::analysisRegionKey() const
{
    return m_activeRegionKey;
}

void StatisticsTableWidget::rebuildDisplayedData()
{
    m_displayEntries = m_sourceEntries;
    for (AnalysisData& data : m_displayEntries)
    {
        if (data.statisticsUnit.has_value())
        {
            const GraphicsLengthUnit targetUnit = resolveGraphicsLengthUnit(
                m_lengthDisplayUnit,
                *data.statisticsUnit);
            if (targetUnit != *data.statisticsUnit)
            {
                for (AnalysisStatistics& stats : data.statistics)
                {
                    stats.minimum = convertGraphicsLength(stats.minimum, *data.statisticsUnit, targetUnit);
                    stats.maximum = convertGraphicsLength(stats.maximum, *data.statisticsUnit, targetUnit);
                    stats.mean = convertGraphicsLength(stats.mean, *data.statisticsUnit, targetUnit);
                    stats.stddev = convertGraphicsLength(stats.stddev, *data.statisticsUnit, targetUnit);
                }
            }
            data.statisticsUnit = targetUnit;
        }
    }

    m_table->setRowCount(0);
    int row = 0;
    for (const AnalysisData& data : m_displayEntries)
    {
        for (const AnalysisStatistics& stats : data.statistics)
        {
            const QString name = data.statisticsUnit.has_value()
                ? QStringLiteral("%1 (%2)")
                      .arg(stats.name,
                           QString::fromUtf8(graphicsLengthUnitSymbol(*data.statisticsUnit)))
                : stats.name;
            const QStringList values = {
                regionLabel(data),
                analysisModeLabel(data.mode),
                name,
                QString::number(stats.count),
                QString::number(stats.minimum, 'g', 8),
                QString::number(stats.maximum, 'g', 8),
                QString::number(stats.mean, 'g', 8),
                QString::number(stats.stddev, 'g', 8)
            };

            m_table->insertRow(row);
            for (int column = 0; column < values.size(); ++column)
            {
                m_table->setItem(row, column, new QTableWidgetItem(values[column]));
            }
            ++row;
        }
    }

    auto* const header = m_table->horizontalHeader();
    header->setStretchLastSection(false);
    m_table->resizeColumnsToContents();
    header->setSectionResizeMode(m_table->columnCount() - 1, QHeaderView::Stretch);
}
