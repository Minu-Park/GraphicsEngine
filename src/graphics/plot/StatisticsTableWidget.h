#pragma once

#include "GraphicsEnginePresentationExport.h"

/**
 * @file StatisticsTableWidget.h
 * @brief Displays scalar Measure results in a table widget.
 *
 * Lightweight native Qt table view for count/min/max/mean/stddev values
 * calculated by AnalysisCalculator.
 */

#include "graphics/data/GraphicsLengthDisplayUnit.h"
#include "engine/analysis/AnalysisTypes.h"

#include <QWidget>

class QTableWidget;
class QCheckBox;
class QAction;
class QEvent;

class GRAPHICSENGINEPRESENTATION_EXPORT StatisticsTableWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit StatisticsTableWidget(QWidget* parent = nullptr);

    /**
     * @brief Replaces the single-entry view with one analysis result.
     * @param data Analysis result whose statistics should be displayed.
     */
    void setAnalysisDataset(const AnalysisDataset& data);
    /**
     * @brief Replaces the shared table contents with entries from all analysis tools.
     * @param entries Measurement-bearing analysis results to display.
     * @param activeRegionKey Region that should remain the active analysis target.
     */
    void setEntries(const QVector<AnalysisDataset>& entries,
                    const AnalysisRegionKey& activeRegionKey = {});
    /** @brief Enables the opt-in Live column without changing default table layouts. */
    void setLiveControlsVisible(bool visible);
    /** @brief Sets one output-order row's Live state without emitting a user request. */
    void setLiveModeState(int row, bool live, bool available = true);
    /** @brief Returns one output-order row's current Live state. */
    [[nodiscard]] bool liveModeState(int row) const;
    /**
     * @brief Clears the locally retained Measure entries.
     *
     * Emits clearRequested so an owning panel can discard its source entries
     * as well.
     */
    void clearEntries();
    /**
     * @brief Removes one retained table row.
     * @param row Zero-based row index to remove.
     *
     * Emits entryRemoved after the local table state is updated so an owning
     * panel can remove the matching retained result.
     */
    void removeEntryAt(int row);
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    /** @brief Returns the source-qualified region identity of the active table entry. */
    [[nodiscard]] AnalysisRegionKey analysisRegionKey() const;

protected:
    /**
     * @brief Intercepts viewport context-menu events before Qt's default handling.
     * @param watched Object receiving the event.
     * @param event Event to inspect.
     * @return True when the Measure context menu consumed the event.
     */
    bool eventFilter(QObject* watched, QEvent* event) override;

signals:
    /** @brief Requests that the owner discard all retained Measure results. */
    void clearRequested();
    /**
     * @brief Reports the retained row removed from the local table.
     * @param row Zero-based output-order row that was removed.
     */
    void entryRemoved(int row);
    /** Requests that the owner change one flattened Measure output row's update mode. */
    void liveModeRequested(int row, bool live);

private:
    /** @brief Selects an existing region after entry replacement or removal. */
    void ensureActiveRegion();
    void rebuildDisplayedData();
    /** @brief Returns the checkbox hosted by one optional Live cell. */
    [[nodiscard]] QCheckBox* liveToggleAt(int row) const;
    /** @brief Enables or disables the table's context-menu row-clear action. */
    void updateClearActionState();
    /**
     * @brief Shows row-scoped Delete and table-scoped Clear actions.
     * @param position Viewport position at which the context menu was requested.
     * @param globalPosition Screen position at which the context menu should open.
     */
    void showContextMenu(const QPoint& position, const QPoint& globalPosition);

    QTableWidget* m_table = nullptr;
    QAction* m_clearAction = nullptr;
    QAction* m_deleteAction = nullptr;
    QVector<AnalysisDataset> m_sourceEntries;
    QVector<AnalysisDataset> m_displayEntries;
    AnalysisRegionKey m_activeRegionKey;
    GraphicsLengthDisplayUnit m_lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
    int m_defaultRowHeight = 0;
    bool m_liveControlsVisible = false;
    QVector<bool> m_liveStates;
    QVector<bool> m_liveAvailable;
};
