#include "LineProfileItem.h"
#include "Modules/GraphicsView.h"
#include <algorithm>

MQIT::LineProfileItemDialog::LineProfileItemDialog(GraphicsView *parent, GraphicsItem *item){
    setWindowTitle(item->getName());
    auto lineItem = reinterpret_cast<LineProfileItem*>(item);
    QHBoxLayout *hBoxDialog = new QHBoxLayout;
    QVBoxLayout *vBoxTitle = new QVBoxLayout;
    QVBoxLayout *vBoxX = new QVBoxLayout;
    QVBoxLayout *vBoxY = new QVBoxLayout;

    vBoxTitle->addWidget(new QLabel());
    vBoxTitle->addWidget(new QLabel("1st Pos:"));
    vBoxTitle->addWidget(new QLabel("2nd Pos:"));
    QSpinBox* spinBoxP1X = new QSpinBox;
    QSpinBox* spinBoxP1Y = new QSpinBox;
    QSpinBox* spinBoxP2X = new QSpinBox;
    QSpinBox* spinBoxP2Y = new QSpinBox;
    spinBoxP1X->setRange(0, 99999);
    spinBoxP1Y->setRange(0, 99999);
    spinBoxP2X->setRange(0, 99999);
    spinBoxP2Y->setRange(0, 99999);
    connect(spinBoxP1X, &QSpinBox::editingFinished, this, [=]{
        lineItem->setLine(QLineF(QPointF((double)spinBoxP1X->value(), (double)spinBoxP1Y->value()), QPointF((double)spinBoxP2X->value(), (double)spinBoxP2Y->value())));
        // lineItem->setLine(QLineF(QPoint(spinBoxP1X->value(), spinBoxP1Y->value()).toPointF(), QPoint(spinBoxP2X->value(), spinBoxP2Y->value()).toPointF()));
        lineItem->setImage(parent->getCurrentImage(), lineItem->getLine(), true);
        parent->viewport()->update();
    });
    connect(spinBoxP1Y, &QSpinBox::editingFinished, this, [=]{
        lineItem->setLine(QLineF(QPointF((double)spinBoxP1X->value(), (double)spinBoxP1Y->value()), QPointF((double)spinBoxP2X->value(), (double)spinBoxP2Y->value())));
        lineItem->setImage(parent->getCurrentImage(), lineItem->getLine(), true);
        parent->viewport()->update();
    });
    connect(spinBoxP2X, &QSpinBox::editingFinished, this, [=]{
        lineItem->setLine(QLineF(QPointF((double)spinBoxP1X->value(), (double)spinBoxP1Y->value()), QPointF((double)spinBoxP2X->value(), (double)spinBoxP2Y->value())));
        lineItem->setImage(parent->getCurrentImage(), lineItem->getLine(), true);
        parent->viewport()->update();
    });
    connect(spinBoxP2Y, &QSpinBox::editingFinished, this, [=]{
        lineItem->setLine(QLineF(QPointF((double)spinBoxP1X->value(), (double)spinBoxP1Y->value()), QPointF((double)spinBoxP2X->value(), (double)spinBoxP2Y->value())));
        lineItem->setImage(parent->getCurrentImage(), lineItem->getLine(), true);
        parent->viewport()->update();
    });
    vBoxX->addWidget(new QLabel("X"));
    vBoxX->addWidget(spinBoxP1X);
    vBoxX->addWidget(spinBoxP2X);
    vBoxY->addWidget(new QLabel("Y"));
    vBoxY->addWidget(spinBoxP1Y);
    vBoxY->addWidget(spinBoxP2Y);
    hBoxDialog->addLayout(vBoxTitle);
    hBoxDialog->addLayout(vBoxX);
    hBoxDialog->addLayout(vBoxY);
    layout->addLayout(hBoxDialog);

    QAction *actionRemove = new QAction("Delete", this);
    actionRemove->setIcon(QIcon(":/Resources/Icons/icons8-delete-48.png"));
    connect(actionRemove, &QAction::triggered, this, [=]{
        delete item;
    });
    QAction *actionEditPosition = new QAction("Edit", this);
    actionEditPosition->setIcon(QIcon(":/Resources/Icons/icons8-edit-48.png"));
    connect(actionEditPosition, &QAction::triggered, this, [=]{
        spinBoxP1X->setValue((int)lineItem->getLine().p1().x());
        spinBoxP1Y->setValue((int)lineItem->getLine().p1().y());
        spinBoxP2X->setValue((int)lineItem->getLine().p2().x());
        spinBoxP2Y->setValue((int)lineItem->getLine().p2().y());
        this->exec();
    });
    QAction *actionShowStatistics = new QAction("Statistics", this);
    actionShowStatistics->setIcon(QIcon(":/Resources/Icons/icons8-statistics-48.png"));

    connect(actionShowStatistics, &QAction::triggered, this, [=]{
        reinterpret_cast<LineProfileItem*>(item)->getWidget()->show();
    });
    addActions(QList<QAction*>() << actionEditPosition << actionShowStatistics << actionRemove);
}

MQIT::LineProfileItem::LineProfileItem(GraphicsView *parent){
    this->parent = parent;
    setDialog(new LineProfileItemDialog(parent, this));
    widget = new LineProfileWidget(parent, this);
    parent->addGraphicsItem(this);
    setFlag(QGraphicsItem::ItemIsMovable, true);
    setFlag(QGraphicsItem::ItemSendsGeometryChanges, true);

    firstPeak = new HandlerItem(this);
    firstPeak->setCallbackPositionChanged([=](QPointF newPos){
        if(newPos.isNull()) return;
        setFirstPosition(newPos);
        setImage(parent->getCurrentImage(), currentLine);
    });

    lastPeak = new HandlerItem(this);
    lastPeak->setCallbackPositionChanged([=](QPointF newPos){
        if(newPos.isNull()) return;
        setLastPosition(newPos);
        setImage(parent->getCurrentImage(), currentLine);
    });
}

MQIT::LineProfileItem::~LineProfileItem(){
    delete widget;
}

void MQIT::LineProfileItem::setLine(QLineF setLine){
    currentLine = setLine;
    firstPeak->setPos(currentLine.p1());
    lastPeak->setPos(currentLine.p2());
    prepareGeometryChange();
}

void MQIT::LineProfileItem::setFirstPosition(QPointF p1){
    currentLine.setP1(p1);
    firstPeak->setPos(p1);
    prepareGeometryChange();
}

void MQIT::LineProfileItem::setLastPosition(QPointF p2){
    currentLine.setP2(p2);
    lastPeak->setPos(p2);
    prepareGeometryChange();

}

void MQIT::LineProfileItem::setImage(const QImage &image, QLineF line, bool force){
    pendingImage = image;
    pendingLine = line;

    auto flush = [this](){
        widget->setImage(pendingImage, pendingLine);
        profileUpdateTimer.restart();
    };

    if(force || !profileUpdateTimer.isValid() || profileUpdateTimer.elapsed() >= profileUpdateIntervalMs){
        profileUpdateScheduled = false;
        flush();
        return;
    }

    if(profileUpdateScheduled) return;

    profileUpdateScheduled = true;
    const int waitMs = (std::max)(0, profileUpdateIntervalMs - (int)profileUpdateTimer.elapsed());
    QTimer::singleShot(waitMs, widget, [this](){
        profileUpdateScheduled = false;
        widget->setImage(pendingImage, pendingLine);
        profileUpdateTimer.restart();
    });
}

QLineF MQIT::LineProfileItem::getLine(){
    return currentLine;
}

void MQIT::LineProfileItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget){
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);

    // Change color when hovered
    QColor mainColor = (hoverIn || isSelected()) ? QColor(249, 157, 51):QColor(20, 72, 126);

    painter->setPen(QPen(QColor(220, 221, 222), 3 * (1.0 / parent->getScale())));
    painter->drawLine(currentLine.p1(), currentLine.p2());

    painter->setPen(QPen(mainColor, 2 * (1.0 / parent->getScale())));
    painter->drawLine(currentLine.p1(), currentLine.p2());

    painter->restore();
}

QVariant MQIT::LineProfileItem::itemChange(GraphicsItemChange change, const QVariant &value) {
    if (change == ItemPositionHasChanged && scene()) {
        QPointF delta = value.toPointF() - pos();
        QLineF updatedLine = currentLine.translated(delta);
        setLine(updatedLine);
        setPos(0, 0);

        setImage(parent->getCurrentImage(), currentLine);
    }
    return QGraphicsItem::itemChange(change, value);
}

void MQIT::LineProfileItem::hoverEnterEvent(QGraphicsSceneHoverEvent *event){
    QGraphicsItem::hoverEnterEvent(event);
    QString info = QString("Distance: %1\nP1[%2,%3] - P2[%4,%5]").arg(QString::number(currentLine.length()),
                                                                      QString::number(currentLine.p1().x()),
                                                                      QString::number(currentLine.p1().y()),
                                                                      QString::number(currentLine.p2().x()),
                                                                      QString::number(currentLine.p2().y()));
    QToolTip::showText(parent->mapToGlobal(parent->mapFromScene(event->scenePos())), info, parent);
    hoverIn = true;
    update();
}

void MQIT::LineProfileItem::hoverMoveEvent(QGraphicsSceneHoverEvent *event)
{
    QGraphicsItem::hoverMoveEvent(event);
}

void MQIT::LineProfileItem::hoverLeaveEvent(QGraphicsSceneHoverEvent *event){
    QGraphicsItem::hoverLeaveEvent(event);
    hoverIn = false;
    update();
}

void MQIT::LineProfileItem::mousePressEvent(QGraphicsSceneMouseEvent *event){
    QGraphicsItem::mousePressEvent(event);
}

void MQIT::LineProfileItem::mouseMoveEvent(QGraphicsSceneMouseEvent *event){

    QPointF delta = event->scenePos() - event->lastScenePos();
    QLineF updatedLine = currentLine.translated(delta);
    setLine(updatedLine);

    event->accept();
    QGraphicsItem::mouseMoveEvent(event);
}

void MQIT::LineProfileItem::mouseReleaseEvent(QGraphicsSceneMouseEvent *event){
    QGraphicsItem::mouseReleaseEvent(event);
}

QPainterPath MQIT::LineProfileItem::shape() const{
    QPainterPath path;
    path.moveTo(currentLine.p1());
    path.lineTo(currentLine.p2());

    QPainterPathStroker stroker;
    stroker.setWidth(10);
    return stroker.createStroke(path);
}


MQIT::LineProfileWidget::LineProfileWidget(GraphicsView *view, LineProfileItem *item) : parent(view),
    profileItem(item), graph(new Graph(this)), tableWidget(new QTableWidget(this))
{
    if(parent) setWindowIcon(parent->windowIcon());
    setStyleSheet(R"(
        background:white;
        color:black;
    )");
    setWindowTitle(item->getName());
    setWindowIcon(reinterpret_cast<QWidget*>(view)->parentWidget()->windowIcon());
    setWindowFlags(Qt::Tool);

    setLayout(&layout);
    layout.addWidget(graph);
    layout.addWidget(tableWidget);
    graph->setMinimumSize(300, 100);
    graph->resize(600, 230);
    graph->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    tableWidget->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);

}
