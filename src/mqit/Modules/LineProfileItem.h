#ifndef LINEPROFILEITEM_H
#define LINEPROFILEITEM_H
#include "Modules/GraphicsItem.h"
#include "Modules/Graph.h"
#include "Modules/ImageTools.h"
#include "Modules/HandlerItem.h"

#include <QPainter>
#include <QToolTip>
#include <QPainterPath>
#include <QTableWidget>
#include <QHeaderView>
#include <QKeyEvent>
#include <QGraphicsSceneMouseEvent>
#include <QElapsedTimer>
#include <QTimer>

namespace MQIT{
class LineProfileItemDialog : public GraphicsItemDialog{
    Q_OBJECT
public:
    LineProfileItemDialog(GraphicsView *parent, GraphicsItem *item);
};
class LineProfileWidget;
/// Exception Handling is required when the line is on the out of the image.
class LineProfileItem : public GraphicsItem{
public:
    LineProfileItem(GraphicsView* parent);
    ~LineProfileItem();
    QString getName() const override{
        return "Line Profile";
    }
    void setLine(QLineF setLine);
    void setFirstPosition(QPointF p1);
    void setLastPosition(QPointF p2);
    void setImage(const QImage& image, QLineF line, bool force=false);
    QLineF getLine();
    LineProfileWidget *getWidget(){ return widget;}


private:
    QLineF currentLine;
    bool hoverIn = false;
    LineProfileWidget *widget;
    HandlerItem *firstPeak;
    HandlerItem *lastPeak;
    QImage pendingImage;
    QLineF pendingLine;
    QElapsedTimer profileUpdateTimer;
    bool profileUpdateScheduled = false;
    int profileUpdateIntervalMs = 120;


protected:
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override;
    QRectF boundingRect() const override{
        return QRectF(currentLine.p1(), currentLine.p2()).normalized();
    }
    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent *event) override;
    void hoverMoveEvent(QGraphicsSceneHoverEvent *event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override;
    void mousePressEvent(QGraphicsSceneMouseEvent *event) override;
    void mouseMoveEvent(QGraphicsSceneMouseEvent *event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent *event) override;
    QPainterPath shape() const override;
};

class LineProfileWidget : public QWidget{
    Q_OBJECT
public:
    LineProfileWidget(GraphicsView *view, LineProfileItem *item);
    ~LineProfileWidget(){}
    void setImage(const QImage& image, QLineF line){
        graph->clear();

        tableWidget->clear();
        tableWidget->setRowCount(3);
        tableWidget->setColumnCount(2);
        tableWidget->setHorizontalHeaderLabels(QStringList() << "Property" << "Value");
        tableWidget->setItem(0, 0, new QTableWidgetItem("Distance"));
        tableWidget->setItem(0, 1, new QTableWidgetItem(QString::number(line.length())));
        tableWidget->setItem(1, 0, new QTableWidgetItem("Point 1:"));
        tableWidget->setItem(1, 1, new QTableWidgetItem("[" +QString::number((int)line.p1().x()) + ", " + QString::number((int)line.p1().y())+"]"));
        tableWidget->setItem(2, 0, new QTableWidgetItem("Point 2:"));
        tableWidget->setItem(2, 1, new QTableWidgetItem("[" +QString::number((int)line.p2().x()) + ", " + QString::number((int)line.p2().y())+"]"));
        tableWidget->setEditTriggers(QAbstractItemView::NoEditTriggers);
        tableWidget->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        tableWidget->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);

        auto profile = getLineProfileData(image, line);
        graph->setGraphInformation("Euclidean Distance",0,(int)line.length(), "Pixel Value", 0,255);
        for(int i=0; i<profile.size(); ++i)
            graph->addPath(profile[i]);
        graph->update();
    }

private:
    Graph *graph= nullptr;
    GraphicsView *parent=nullptr;

    QHBoxLayout layout;
    QTableWidget *tableWidget;
    LineProfileItem *profileItem;

protected:
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Escape) {
            hide();
        }else{
            QWidget::keyPressEvent(event);
        }
    }
};
}
#endif // LINEPROFILEITEM_H
