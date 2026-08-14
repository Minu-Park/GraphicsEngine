#pragma once

/**
 * @file StatisticsTableWidget.h
 * @brief Displays AnalysisData statistics in a table widget.
 *
 * Lightweight native Qt table view for count/min/max/mean/stddev values
 * calculated by AnalysisDataBuilder.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QWidget>

class QTableWidget;

class StatisticsTableWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit StatisticsTableWidget(QWidget* parent = nullptr);

    /**
     * @brief Replaces the single-entry view with one analysis result.
     * @param data Analysis result whose statistics should be displayed.
     */
    void setAnalysisData(const AnalysisData& data);
    /**
     * @brief Replaces the shared table contents with entries from all analysis tools.
     * @param entries Statistics-bearing analysis results to display.
     * @param activeRegionKey Region that should remain the active analysis target.
     */
    void setEntries(const QVector<AnalysisData>& entries,
                    const AnalysisRegionKey& activeRegionKey = {});
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    /** @brief Returns the source-qualified region identity of the active table entry. */
    [[nodiscard]] AnalysisRegionKey analysisRegionKey() const;

private:
    void rebuildDisplayedData();

    QTableWidget* m_table = nullptr;
    QVector<AnalysisData> m_sourceEntries;
    QVector<AnalysisData> m_displayEntries;
    AnalysisRegionKey m_activeRegionKey;
    GraphicsLengthDisplayUnit m_lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
};
