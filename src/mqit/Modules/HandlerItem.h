#ifndef HANDLERITEM_H
#define HANDLERITEM_H
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QPainter>
#include <QCursor>
#include "GraphicsItem.h"

namespace MQIT{
class HandlerItem : public QGraphicsRectItem
{
public:
    using PositionChangedCallback = std::function<void(QPointF)>;
    HandlerItem(GraphicsItem *parent);
    void setCallbackPositionChanged(PositionChangedCallback callback);

protected:
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override;
    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent *event) override;
    void hoverMoveEvent(QGraphicsSceneHoverEvent *event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override;
    void mousePressEvent(QGraphicsSceneMouseEvent *event) override;
    void mouseMoveEvent(QGraphicsSceneMouseEvent *event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent *event) override;

private:
    bool hoverIn = false;
    bool pressed = false;
    PositionChangedCallback positionChangedCallback;
};
}
#endif // HANDLERITEM_H
