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

private:
    QTableWidget* m_table = nullptr;
};
