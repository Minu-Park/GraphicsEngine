#include "CrosshairWidget.h"
#include "Modules/GraphicsView.h"
#include <algorithm>

MQIT::CrosshairItem::CrosshairItem(GraphicsView *parent){
    view = parent;
    setZValue(10);
    parent->update();
}

void MQIT::CrosshairItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget)
{
    if(!view) return;
    QRectF sceneRect = view->sceneRect();
    if(sceneRect.isEmpty()) return;

    painter->setRenderHint(QPainter::Antialiasing, true);

    const qreal scale = view->getScale();
    QPen pen(properties.style);
    if(properties.autoWidth) pen.setWidthF((std::max)(1.0, properties.width * (1.0 / scale)));
    else pen.setWidthF((std::max)(1.0, (double)properties.width));
    pen.setColor(properties.color);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter->setPen(pen);

    const QPointF center(sceneRect.center().x(), sceneRect.center().y());
    const qreal lineHalfWidth = pen.widthF() * 0.5;
    const qreal centerGap = (std::max)(lineHalfWidth * 3.5, 3.2 / scale);

    horizontal = QLineF(sceneRect.left() + lineHalfWidth, center.y(),
                        sceneRect.right() - lineHalfWidth, center.y());
    vertical = QLineF(center.x(), sceneRect.top() + lineHalfWidth,
                      center.x(), sceneRect.bottom() - lineHalfWidth);

    // Draw split segments to avoid alpha stacking at the center intersection.
    const QLineF leftSeg(horizontal.p1(), QPointF(center.x() - centerGap, center.y()));
    const QLineF rightSeg(QPointF(center.x() + centerGap, center.y()), horizontal.p2());
    const QLineF topSeg(vertical.p1(), QPointF(center.x(), center.y() - centerGap));
    const QLineF bottomSeg(QPointF(center.x(), center.y() + centerGap), vertical.p2());
    if (leftSeg.length() > 0) painter->drawLine(leftSeg);
    if (rightSeg.length() > 0) painter->drawLine(rightSeg);
    if (topSeg.length() > 0) painter->drawLine(topSeg);
    if (bottomSeg.length() > 0) painter->drawLine(bottomSeg);

    QColor centerColor = properties.color;
    centerColor.setAlpha((std::min)(255, properties.color.alpha() + 25));
    painter->setPen(Qt::NoPen);
    painter->setBrush(centerColor);
    // Diameter ~= 1.7 * line width (requested range: 1.5x ~ 2.0x).
    const qreal centerRadius = (std::max)(lineHalfWidth * 1.7, 1.0 / scale);
    painter->drawEllipse(center, centerRadius, centerRadius);
}

QRectF MQIT::CrosshairItem::boundingRect() const
{
    if(!view) return QRectF();
    return view->sceneRect();
}

QPainterPath MQIT::CrosshairItem::shape() const
{
    return QPainterPath();
}
