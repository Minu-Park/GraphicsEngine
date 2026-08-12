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

    void setAnalysisData(const AnalysisData& data);
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);

private:
    void rebuildDisplayedData();

    QTableWidget* m_table = nullptr;
    AnalysisData m_sourceData;
    AnalysisData m_data;
    GraphicsLengthDisplayUnit m_lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
};
