#include "HandlerItem.h"
#include "Modules/GraphicsView.h"

MQIT::HandlerItem::HandlerItem(GraphicsItem *parent) : QGraphicsRectItem(parent){
    setFlag(GraphicsItem::ItemIsMovable, true);
    setFlag(GraphicsItem::ItemSendsGeometryChanges, true);
    setFlag(GraphicsItem::ItemIsSelectable, true);
    setAcceptHoverEvents(true);

}

void MQIT::HandlerItem::setCallbackPositionChanged(PositionChangedCallback callback){
    positionChangedCallback = std::move(callback);
}

void MQIT::HandlerItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget){
    QColor color = hoverIn ? QColor(249, 157, 51):QColor(20, 72, 126);
    GraphicsView *view = dynamic_cast<GraphicsScene*>(this->parentItem()->scene())->getView();
    auto scale = 3 * (1.0 / view->getScale());
    if(scale < 0.5) scale = 0.5;
    setRect(-scale,-scale,scale*2,scale*2);
    painter->setRenderHint(QPainter::Antialiasing);
    if(hoverIn && pressed){
        // QList<QLine> lines;
        QVector<QLine> lines;
        lines << QLineF(rect().topLeft(), rect().center()).toLine() << QLineF(rect().topRight(), rect().center()).toLine()
              << QLineF(rect().bottomLeft(), rect().center()).toLine() << QLineF(rect().bottomRight(), rect().center()).toLine();
        painter->setPen(QPen(QColor(220, 221, 222), 3 * (1.0 / view->getScale())));
        painter->drawLines(lines);
        painter->setPen(QPen(color, 2 * (1.0 / view->getScale())));
        painter->drawLines(lines);
    }else{
        painter->setPen(QPen(QColor(220, 221, 222), 3 * (1.0 / view->getScale())));
        painter->setBrush(QBrush(QColor(220, 221, 222)));
        painter->drawRect(rect());
        painter->setPen(QPen(color, 1 * (1.0 / view->getScale())));
        painter->setBrush(color);
        painter->drawRect(rect());
    }
}

QVariant MQIT::HandlerItem::itemChange(GraphicsItemChange change, const QVariant &value){
    // qDebug() << "Handler:" << change << value;
    // if(change == ItemPositionHasChanged){
    //     QPointF newPos = value.toPointF();
    //     QRectF sceneRect = scene()->sceneRect();
    //     qreal clampedX = qMax(sceneRect.left(), qMin(newPos.x(), sceneRect.right()-1));
    //     qreal clampedY = qMax(sceneRect.top(), qMin(newPos.y(), sceneRect.bottom()-1));
    //     QPointF clampedPos(clampedX, clampedY);
    //     qDebug() << clampedPos << scenePos();

    //     if(positionChangedCallback){
    //         positionChangedCallback(clampedPos);
    //         return clampedPos;
    //     }
    // }
    return QGraphicsRectItem::itemChange(change, value);
}


void MQIT::HandlerItem::hoverEnterEvent(QGraphicsSceneHoverEvent *event){
    hoverIn = true;
    setCursor(Qt::CursorShape::ArrowCursor);
    update();
    QGraphicsRectItem::hoverEnterEvent(event);
}

void MQIT::HandlerItem::hoverMoveEvent(QGraphicsSceneHoverEvent *event)
{
    QGraphicsRectItem::hoverMoveEvent(event);
}

void MQIT::HandlerItem::hoverLeaveEvent(QGraphicsSceneHoverEvent *event){
    hoverIn = false;
    setCursor(Qt::CursorShape::ArrowCursor);
    update();
    QGraphicsRectItem::hoverLeaveEvent(event);
}

void MQIT::HandlerItem::mousePressEvent(QGraphicsSceneMouseEvent *event){
    pressed = true;
    QGraphicsRectItem::mousePressEvent(event);
}

void MQIT::HandlerItem::mouseMoveEvent(QGraphicsSceneMouseEvent *event)
{
    auto sceneRect = scene()->sceneRect();
    auto newEvent = event;

    if(event->scenePos().x() < 0) newEvent->setScenePos(QPointF(0, event->scenePos().y()));
    if(event->scenePos().y() < 0) newEvent->setScenePos(QPointF(event->scenePos().x(), 0));
    if(event->scenePos().x() >= sceneRect.width()) newEvent->setScenePos(QPointF(sceneRect.width() - 1, event->scenePos().y()));
    if(event->scenePos().y() >= sceneRect.height()) newEvent->setScenePos(QPointF(event->scenePos().x(), sceneRect.height() - 1));

    QGraphicsRectItem::mouseMoveEvent(newEvent);
    if(positionChangedCallback){
        positionChangedCallback(newEvent->scenePos());
    }
}

void MQIT::HandlerItem::mouseReleaseEvent(QGraphicsSceneMouseEvent *event){
    pressed = false;
    QGraphicsRectItem::mouseReleaseEvent(event);
}
