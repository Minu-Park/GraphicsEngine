#pragma once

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
