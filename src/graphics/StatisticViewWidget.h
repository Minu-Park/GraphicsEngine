#pragma once

/**
 * @file StatisticViewWidget.h
 * @brief Displays GraphData statistics in a table widget.
 *
 * Lightweight native Qt table view for count/min/max/mean/stddev values
 * calculated by GraphDataBuilder.
 */

#include "engine/graph/GraphTypes.h"

#include <QWidget>

class QTableWidget;

class StatisticViewWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit StatisticViewWidget(QWidget* parent = nullptr);

    void setGraphData(const GraphData& data);

private:
    QTableWidget* m_table = nullptr;
};
