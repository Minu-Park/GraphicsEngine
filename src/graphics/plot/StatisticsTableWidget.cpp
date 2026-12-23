#include "StatisticsTableWidget.h"

#include <QAbstractItemView>
#include <QAction>
#include <QContextMenuEvent>
#include <QCheckBox>
#include <QDateTime>
#include <QEvent>
#include <QFontMetrics>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QMenu>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace
{
constexpr int kStandardDeviationColumn = 7;

/** @brief Formats an exact integral 32-bit statistic without rounding away its digits. */
[[nodiscard]] QString formatStatisticValue(const double value)
{
    if (std::isfinite(value) && std::floor(value) == value
        && std::abs(value) <= 9007199254740992.0)
    {
        return QString::number(static_cast<qlonglong>(value));
    }
    return QString::number(value, 'g', 8);
}

/**
 * @brief Formats the source-qualified region label shown in the shared table.
 * @param data Analysis result owning the displayed region.
 * @param compactSource Use the final source path component for visible labels.
 * @return Full-image or shape-prefixed region label, optionally qualified by source.
 */
[[nodiscard]] QString regionLabel(const AnalysisDataset& data, const bool compactSource = true)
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

    // A viewer's region source ID is an opaque page ID: its owner supplies the name to show instead.
    QString sourceId = (data.sourceLabel.has_value() ? *data.sourceLabel : data.region.sourceId).trimmed();
    if (compactSource) {
        // Normalize both path separators so saved source identities render on every platform.
        const QString normalized = QString(sourceId).replace(QLatin1Char('\\'), QLatin1Char('/'));
        const QString name = normalized.section(QLatin1Char('/'), -1).trimmed();
        if (!name.isEmpty()) sourceId = name;
    }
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
[[nodiscard]] QString resultTimeLabel(const AnalysisDataset& data)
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
    layout->setProperty("layoutRole", "tabbed-inset");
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
    m_table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_defaultRowHeight = QFontMetrics(m_table->font()).height() + 8;
    m_table->verticalHeader()->setDefaultSectionSize(m_defaultRowHeight);
    m_table->setWordWrap(false);
    m_table->setTextElideMode(Qt::ElideRight);
    rebuildDisplayedData();
    m_table->setShowGrid(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
}

void StatisticsTableWidget::setAnalysisDataset(const AnalysisDataset& analysisData)
{
    setEntries({analysisData}, analysisData.region.key());
}

void StatisticsTableWidget::setEntries(const QVector<AnalysisDataset>& entries,
                                       const AnalysisRegionKey& activeRegionKey)
{
    const QDateTime fallbackResultTime = QDateTime::currentDateTime();
    QVector<AnalysisDataset> rowEntries;
    for (const AnalysisDataset& entry : entries)
    {
        rowEntries += measurementRows(entry, fallbackResultTime);
    }
    m_sourceEntries = rowEntries;

    m_activeRegionKey = activeRegionKey;
    ensureActiveRegion();
    rebuildDisplayedData();
}

/** @brief Keeps selection on an existing region, or clears it for an empty table. */
void StatisticsTableWidget::ensureActiveRegion()
{
    if (m_sourceEntries.isEmpty())
    {
        m_activeRegionKey = {};
    }
    else
    {
        const auto activeEntry = std::find_if(
            m_sourceEntries.cbegin(),
            m_sourceEntries.cend(),
            [this](const AnalysisDataset& analysisData)
            {
                return analysisData.region.key() == m_activeRegionKey;
            });
        if (activeEntry == m_sourceEntries.cend())
        {
            m_activeRegionKey = m_sourceEntries.front().region.key();
        }
    }
}

void StatisticsTableWidget::clearEntries()
{
    m_sourceEntries.clear();
    m_displayEntries.clear();
    m_liveStates.clear();
    m_liveAvailable.clear();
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
    if (row < m_liveStates.size()) m_liveStates.removeAt(row);
    if (row < m_liveAvailable.size()) m_liveAvailable.removeAt(row);
    ensureActiveRegion();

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

void StatisticsTableWidget::setLiveControlsVisible(const bool visible)
{
    if (m_liveControlsVisible == visible) return;
    m_liveControlsVisible = visible;
    rebuildDisplayedData();
}

void StatisticsTableWidget::setLiveModeState(const int row, const bool live, const bool available)
{
    if (row < 0 || row >= m_liveStates.size()) return;
    m_liveStates[row] = live;
    if (m_liveAvailable.size() <= row) m_liveAvailable.resize(row + 1);
    m_liveAvailable[row] = available;
    if (m_liveControlsVisible)
    {
        if (auto* toggle = liveToggleAt(row))
        {
            const QSignalBlocker blocker(toggle);
            toggle->setEnabled(available);
            toggle->setToolTip(available ? tr("Update this Measure output on each new frame.")
                                         : tr("Live updates are unavailable for this source or ROI."));
            toggle->setChecked(live);
        }
    }
}

QCheckBox* StatisticsTableWidget::liveToggleAt(const int row) const
{
    QWidget* const cell = m_table->cellWidget(row, 0);
    return cell != nullptr ? cell->findChild<QCheckBox*>(QStringLiteral("AnalysisStatisticsLiveToggle")) : nullptr;
}

bool StatisticsTableWidget::liveModeState(const int row) const
{
    return row >= 0 && row < m_liveStates.size() ? m_liveStates[row] : false;
}

void StatisticsTableWidget::rebuildDisplayedData()
{
    m_displayEntries = m_sourceEntries;
    for (AnalysisDataset& analysisData : m_displayEntries)
    {
        if (analysisData.statisticsUnit.has_value())
        {
            const GraphicsLengthUnit targetUnit = resolveGraphicsLengthUnit(
                m_lengthDisplayUnit,
                *analysisData.statisticsUnit);
            if (targetUnit != *analysisData.statisticsUnit)
            {
                for (AnalysisStatistics& stats : analysisData.statistics)
                {
                    if (stats.count > 0U)
                    {
                        stats.minimum = convertGraphicsLength(stats.minimum, *analysisData.statisticsUnit, targetUnit);
                        stats.maximum = convertGraphicsLength(stats.maximum, *analysisData.statisticsUnit, targetUnit);
                        stats.mean = convertGraphicsLength(stats.mean, *analysisData.statisticsUnit, targetUnit);
                        stats.stddev = convertGraphicsLength(stats.stddev, *analysisData.statisticsUnit, targetUnit);
                    }
                }
            }
            analysisData.statisticsUnit = targetUnit;
        }
    }

    const int selectedRow = m_table->currentRow();
    const int previousRowCount = m_table->rowCount();
    const QSignalBlocker blocker(m_table);
    const int columnOffset = m_liveControlsVisible ? 1 : 0;
    const int desiredRows = m_displayEntries.size();
    const bool schemaChanged = m_table->columnCount() != 9 + columnOffset;
    const bool structureChanged = previousRowCount != desiredRows || schemaChanged;
    if (schemaChanged) m_table->clearContents();
    if (m_liveStates.size() < desiredRows)
    {
        const int oldSize = m_liveStates.size();
        m_liveStates.resize(desiredRows);
        for (int index = oldSize; index < desiredRows; ++index) m_liveStates[index] = false;
    }
    else if (m_liveStates.size() > desiredRows)
        m_liveStates.resize(desiredRows);
    if (m_liveAvailable.size() < desiredRows)
    {
        const int oldSize = m_liveAvailable.size();
        m_liveAvailable.resize(desiredRows);
        for (int index = oldSize; index < desiredRows; ++index) m_liveAvailable[index] = true;
    }
    else if (m_liveAvailable.size() > desiredRows) m_liveAvailable.resize(desiredRows);
    m_table->setColumnCount(9 + columnOffset);
    if (m_liveControlsVisible)
    {
        m_table->setHorizontalHeaderLabels({tr("Live"), tr("Target"), tr("Field"), tr("Unit"),
            tr("Valid / Total samples"), tr("Min"), tr("Max"), tr("Mean"),
            tr("StdDev (population)"), tr("Time")});
    }
    else
    {
        m_table->setHorizontalHeaderLabels({tr("Target"), tr("Field"), tr("Unit"),
            tr("Valid / Total samples"), tr("Min"), tr("Max"), tr("Mean"),
            tr("StdDev (population)"), tr("Time")});
    }
    for (int column = 0; column < m_table->columnCount(); ++column)
    {
        const int valueColumn = column - columnOffset;
        const bool numeric = valueColumn >= 3 && valueColumn <= 7;
        m_table->horizontalHeaderItem(column)->setTextAlignment(
            (m_liveControlsVisible && column == 0 ? Qt::AlignHCenter
                : numeric ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    }
    m_table->setRowCount(desiredRows);
    int row = 0;
    for (const AnalysisDataset& analysisData : m_displayEntries)
    {
        for (const AnalysisStatistics& stats : analysisData.statistics)
        {
            const QString fieldName = stats.field.isValid()
                ? QString::fromStdString(stats.field.displayName)
                : stats.name;
            const QString unit = analysisData.statisticsUnit.has_value()
                ? QString::fromUtf8(graphicsLengthUnitSymbol(*analysisData.statisticsUnit))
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
                    ? formatStatisticValue(value)
                    : QStringLiteral("n/a");
            };
            const QStringList values = {
                regionLabel(analysisData),
                fieldName,
                unit,
                validTotal,
                valueOrNotAvailable(stats.minimum),
                valueOrNotAvailable(stats.maximum),
                valueOrNotAvailable(stats.mean),
                valueOrNotAvailable(stats.stddev),
                resultTimeLabel(analysisData)
            };

            if (m_liveControlsVisible)
            {
                auto* toggle = liveToggleAt(row);
                if (toggle == nullptr)
                {
                    auto* cell = new QWidget(m_table);
                    auto* cellLayout = new QHBoxLayout(cell);
                    cellLayout->setContentsMargins(0, 0, 0, 0);
                    cellLayout->addStretch(1);
                    toggle = new QCheckBox(cell);
                    toggle->setObjectName(QStringLiteral("AnalysisStatisticsLiveToggle"));
                    // Measure the themed indicator before the header sizes this cell.
                    // Otherwise a later polish can widen the switch beyond its column.
                    toggle->ensurePolished();
                    cellLayout->addWidget(toggle, 0, Qt::AlignCenter);
                    cellLayout->addStretch(1);
                    cell->setMinimumSize(cell->minimumSizeHint());
                    m_table->setCellWidget(row, 0, cell);
                    connect(toggle, &QCheckBox::clicked, this, [this, cell](const bool live)
                    {
                        for (int outputRow = 0; outputRow < m_table->rowCount(); ++outputRow)
                            if (m_table->cellWidget(outputRow, 0) == cell)
                            {
                                m_table->setCurrentCell(outputRow, 0);
                                m_table->selectRow(outputRow);
                                if (outputRow < m_liveStates.size()) m_liveStates[outputRow] = live;
                                emit liveModeRequested(outputRow, live);
                                return;
                            }
                    });
                }
                const QSignalBlocker toggleBlocker(toggle);
                toggle->setChecked(m_liveStates.value(row));
                toggle->setEnabled(m_liveAvailable.value(row, true));
                toggle->setToolTip(m_liveAvailable.value(row, true)
                    ? tr("Update this Measure output on each new frame.")
                    : tr("Live updates are unavailable for this source or ROI."));
                toggle->setAccessibleName(tr("Live update for %1 %2").arg(regionLabel(analysisData, false), fieldName));
            }
            for (int column = 0; column < values.size(); ++column)
            {
                auto* item = m_table->item(row, column + columnOffset);
                if (item == nullptr)
                {
                    item = new QTableWidgetItem;
                    m_table->setItem(row, column + columnOffset, item);
                }
                if (item->text() != values[column]) item->setText(values[column]);
                if (column == 0) item->setToolTip(regionLabel(analysisData, false));
                const bool numeric = column >= 3 && column <= 7;
                item->setTextAlignment((numeric ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
            }
            ++row;
        }
    }

    auto* const header = m_table->horizontalHeader();
    header->setStretchLastSection(false);
    if (desiredRows > 0)
    {
        // Polish the table before measuring columns so any installed theme or
        // item delegate contributes its real padding and emphasis metrics.
        m_table->ensurePolished();
    }
    if (!m_liveControlsVisible || structureChanged) m_table->resizeColumnsToContents();
    if (m_liveControlsVisible)
    {
        header->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        const int checkboxHeight = liveToggleAt(0) != nullptr ? liveToggleAt(0)->sizeHint().height() + 4 : 22;
        const int liveRowHeight = std::max({22, m_defaultRowHeight, checkboxHeight});
        m_table->verticalHeader()->setDefaultSectionSize(liveRowHeight);

        // Keep sample-count, statistics, and time columns readable as a Live source moves
        // from short values (for example 40) to wider values (198.03571). Grow only when
        // the current header, delegate hint, or displayed cells need more room; resizing all
        // columns to contents on every frame would add layout churn and make
        // the table jump while values change.
        const QFontMetrics headerMetrics(header->font());
        const QFontMetrics cellMetrics(m_table->font());
        for (int column = columnOffset + 3; column <= columnOffset + 8; ++column)
        {
            header->setSectionResizeMode(column, QHeaderView::Interactive);
            const QString headerText = m_table->horizontalHeaderItem(column) != nullptr
                ? m_table->horizontalHeaderItem(column)->text() : QString{};
            int requiredWidth = headerMetrics.horizontalAdvance(headerText) + 24;
            for (int currentRow = 0; currentRow < desiredRows; ++currentRow)
            {
                const QTableWidgetItem* const item = m_table->item(currentRow, column);
                if (item != nullptr)
                {
                    const QModelIndex modelIndex = m_table->model()->index(currentRow, column);
                    const int delegateWidth = m_table->sizeHintForIndex(modelIndex).width()
                        + (m_table->showGrid() ? 1 : 0);
                    requiredWidth = std::max(
                        requiredWidth,
                        std::max(cellMetrics.horizontalAdvance(item->text()) + 20, delegateWidth));
                }
            }
            if (m_table->columnWidth(column) < requiredWidth)
            {
                m_table->setColumnWidth(column, requiredWidth);
            }
        }

        // Keep the time column at its measured width as well. Narrow panes can
        // scroll horizontally instead of collapsing the last visible header.
    }
    else
    {
        m_table->verticalHeader()->setDefaultSectionSize(m_defaultRowHeight);
        header->setSectionResizeMode(kStandardDeviationColumn, QHeaderView::Stretch);
    }
    if (selectedRow >= 0 && selectedRow < desiredRows)
    {
        m_table->setCurrentCell(selectedRow, std::max(0, m_table->currentColumn()));
        m_table->selectRow(selectedRow);
    }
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
