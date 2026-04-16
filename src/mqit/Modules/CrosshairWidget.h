#ifndef CROSSHAIRWIDGET_H
#define CROSSHAIRWIDGET_H
#include <QWidget>
#include <QGraphicsItem>
#include <QPointer>

namespace MQIT{
class GraphicsView;
class CrosshairItem : public QGraphicsItem{
public:
    struct Properties{
        QColor color = QColor(245,157,33,200);
        Qt::PenStyle style = Qt::PenStyle::SolidLine;
        int width = 3;
        bool autoWidth = true;
    };
    Properties properties;
    CrosshairItem(GraphicsView* parent);

protected:
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent *event) override{}
    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override{}
    void mousePressEvent(QGraphicsSceneMouseEvent *event) override{}
    void mouseMoveEvent(QGraphicsSceneMouseEvent *event) override{}
    void mouseReleaseEvent(QGraphicsSceneMouseEvent *event) override{}
    QRectF boundingRect() const override;
    QPainterPath shape() const override;

private:
    QRectF bRect;

    QLineF horizontal;
    QLineF vertical;
    QPointer<GraphicsView> view;
};
}
#endif // CROSSHAIRWIDGET_H
