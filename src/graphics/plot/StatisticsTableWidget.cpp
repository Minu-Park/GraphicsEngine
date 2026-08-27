#include "StatisticsTableWidget.h"

#include <QAbstractItemView>
#include <QAction>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QEvent>
#include <QHeaderView>
#include <QMenu>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
constexpr int kStandardDeviationColumn = 7;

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
 * @brief Formats the time at which a retained result entered the table.
 * @param data Analysis result containing the presentation time.
 * @return Local date and time with millisecond precision, or an empty string when unavailable.
 */
[[nodiscard]] QString resultTimeLabel(const AnalysisData& data)
{
    if (!data.resultTime.isValid())
    {
        return {};
    }
    return data.resultTime.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
}
}

StatisticsTableWidget::StatisticsTableWidget(QWidget* parent)
    : QWidget(parent)
    , m_table(new QTableWidget(this))
{
    m_table->setObjectName(QStringLiteral("AnalysisStatisticsTable"));
    m_table->setProperty("interactionMode", QStringLiteral("row"));
    m_table->setMouseTracking(true);
    m_table->viewport()->setMouseTracking(true);
    m_table->viewport()->setContextMenuPolicy(Qt::CustomContextMenu);
    m_table->installEventFilter(this);
    m_table->viewport()->installEventFilter(this);

    connect(m_table,
            &QTableWidget::cellPressed,
            this,
            [this](const int row, const int column)
            {
                if (row < 0)
                {
                    return;
                }
                m_table->setCurrentCell(row, column);
                m_table->selectRow(row);
            });

    m_clearAction = new QAction(tr("Clear Measure Rows"), m_table);
    m_clearAction->setObjectName(QStringLiteral("AnalysisStatisticsClearAction"));

    m_deleteAction = new QAction(tr("Delete Measure Row"), m_table);
    m_deleteAction->setObjectName(QStringLiteral("AnalysisStatisticsDeleteAction"));

    auto* layout = new QVBoxLayout(this);
    layout->setObjectName(QStringLiteral("AnalysisStatisticsTableLayout"));
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_table);

    m_table->setColumnCount(9);
    m_table->setHorizontalHeaderLabels({
        tr("Target"),
        tr("Field"),
        tr("Unit"),
        tr("Valid / Total samples"),
        tr("Min"),
        tr("Max"),
        tr("Mean"),
        tr("StdDev (population)"),
        tr("Time")
    });
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_table->verticalHeader()->setDefaultSectionSize(QFontMetrics(m_table->font()).height() + 8);
    m_table->setWordWrap(false);
    m_table->setTextElideMode(Qt::ElideRight);
    m_table->setShowGrid(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
}

void StatisticsTableWidget::setAnalysisData(const AnalysisData& data)
{
    setEntries({data}, data.region.key());
}

void StatisticsTableWidget::setEntries(const QVector<AnalysisData>& entries,
                                       const AnalysisRegionKey& activeRegionKey)
{
    const QDateTime fallbackResultTime = QDateTime::currentDateTime();
    QVector<AnalysisData> rowEntries;
    for (const AnalysisData& entry : entries)
    {
        AnalysisData baseEntry = entry;
        if (!baseEntry.resultTime.isValid())
        {
            baseEntry.resultTime = fallbackResultTime;
        }

        for (const AnalysisStatistics& statistic : entry.statistics)
        {
            AnalysisData rowEntry = baseEntry;
            rowEntry.statistics.clear();
            rowEntry.statistics.push_back(statistic);
            rowEntries.push_back(rowEntry);
        }
    }
    m_sourceEntries = rowEntries;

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

void StatisticsTableWidget::clearEntries()
{
    m_sourceEntries.clear();
    m_displayEntries.clear();
    m_activeRegionKey = {};
    rebuildDisplayedData();
    emit clearRequested();
}

void StatisticsTableWidget::removeEntryAt(const int row)
{
    if (row < 0 || row >= static_cast<int>(m_sourceEntries.size()))
    {
        return;
    }

    m_sourceEntries.removeAt(row);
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
    emit entryRemoved(row);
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
                    if (stats.count > 0U)
                    {
                        stats.minimum = convertGraphicsLength(stats.minimum, *data.statisticsUnit, targetUnit);
                        stats.maximum = convertGraphicsLength(stats.maximum, *data.statisticsUnit, targetUnit);
                        stats.mean = convertGraphicsLength(stats.mean, *data.statisticsUnit, targetUnit);
                        stats.stddev = convertGraphicsLength(stats.stddev, *data.statisticsUnit, targetUnit);
                    }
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
            const QString fieldName = stats.field.isValid()
                ? QString::fromStdString(stats.field.displayName)
                : stats.name;
            const QString unit = data.statisticsUnit.has_value()
                ? QString::fromUtf8(graphicsLengthUnitSymbol(*data.statisticsUnit))
                : (!stats.field.unitSymbol.empty()
                       ? QString::fromStdString(stats.field.unitSymbol)
                       : QStringLiteral("—"));
            const std::uint64_t total = stats.total == 0U ? stats.count : stats.total;
            const QString validTotal = QStringLiteral("%1 / %2")
                .arg(QString::number(static_cast<qulonglong>(stats.count)),
                     QString::number(static_cast<qulonglong>(total)));
            const auto valueOrNotAvailable = [&stats](const double value)
            {
                return stats.count > 0U
                    ? QString::number(value, 'g', 8)
                    : QStringLiteral("n/a");
            };
            const QStringList values = {
                regionLabel(data),
                fieldName,
                unit,
                validTotal,
                valueOrNotAvailable(stats.minimum),
                valueOrNotAvailable(stats.maximum),
                valueOrNotAvailable(stats.mean),
                valueOrNotAvailable(stats.stddev),
                resultTimeLabel(data)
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
    header->setSectionResizeMode(kStandardDeviationColumn, QHeaderView::Stretch);
    updateClearActionState();
}

void StatisticsTableWidget::updateClearActionState()
{
    if (m_clearAction != nullptr)
    {
        m_clearAction->setEnabled(m_table->rowCount() > 0);
    }
    if (m_deleteAction != nullptr)
    {
        m_deleteAction->setEnabled(false);
    }
}

bool StatisticsTableWidget::eventFilter(QObject* watched, QEvent* event)
{
    if ((watched == m_table || watched == m_table->viewport())
        && event != nullptr
        && event->type() == QEvent::ContextMenu)
    {
        const auto* const contextEvent = static_cast<const QContextMenuEvent*>(event);
        const QPoint globalPosition = contextEvent->globalPos();
        const QPoint viewportPosition = m_table->viewport()->mapFromGlobal(globalPosition);
        showContextMenu(viewportPosition, globalPosition);
        return true;
    }

    return QWidget::eventFilter(watched, event);
}

void StatisticsTableWidget::showContextMenu(const QPoint& position, const QPoint& globalPosition)
{
    const int contextRow = m_table->rowAt(position.y());
    if (contextRow >= 0)
    {
        const int contextColumn = m_table->columnAt(position.x());
        m_table->setCurrentCell(contextRow, contextColumn >= 0 ? contextColumn : 0);
        m_table->selectRow(contextRow);
    }
    else
    {
        m_table->clearSelection();
        m_table->setCurrentCell(-1, -1);
    }

    m_deleteAction->setEnabled(contextRow >= 0);
    m_clearAction->setEnabled(m_table->rowCount() > 0);

    QMenu menu(m_table);
    menu.addAction(m_deleteAction);
    menu.addAction(m_clearAction);
    const QAction* const selectedAction = menu.exec(globalPosition);
    if (selectedAction == m_deleteAction)
    {
        removeEntryAt(contextRow);
    }
    else if (selectedAction == m_clearAction)
    {
        clearEntries();
    }

    updateClearActionState();
}
