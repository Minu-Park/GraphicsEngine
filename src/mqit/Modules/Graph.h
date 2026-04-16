#ifndef GRAPH_H
#define GRAPH_H
#include <QWidget>
#include <QObject>
#include <QImage>
#include <QPainterPath>
#include <QMouseEvent>
#include <QHeaderView>
#include <QDebug>
#include <QPainter>
#include <QToolTip>

namespace MQIT{
struct GraphInformation{
    QString xAxisName = "X";
    int xAxisMin =0;
    int xAxisMax =-1;
    QString yAxisName = "Y";
    int yAxisMin = 0;
    int yAxisMax =-1;
};

class Graph : public QWidget {
    Q_OBJECT

public:
    Graph(QWidget *parent = nullptr);
    void setGraphInformation(GraphInformation info);
    void setGraphInformation(QString xAxisName, int xAxisMin, int xAxisMax, QString yAxisName, int yAxisMin, int yAxisMax);
    void addPath(std::vector<int> path);
    void clear();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;


private:
    GraphInformation info;
    std::vector<std::vector<int>> paths;
    int margin = 35;

    QPoint mousePosition;
};
}

#endif // GRAPH_H
