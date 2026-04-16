#include "GraphicsView.h"
#include <qlineedit.h>
#include "GraphicsWidget.h"
#include <QMetaObject>
#include <QPalette>

MQIT::GraphicsView::GraphicsView(QWidget *parent)
    : QGraphicsView(parent), scene(new GraphicsScene(this))
{
    setMouseTracking(true);
    setFrameShape(Shape::NoFrame);
    setWindowIcon(parent->windowIcon());
    setWindowTitle(parent->windowTitle());
    setInteractive(true);
    setScene(scene);
    setViewMode(ViewMode::StandardMode);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setViewportUpdateMode(QGraphicsView::SmartViewportUpdate);
    setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    setResizeAnchor(QGraphicsView::AnchorViewCenter);
    setRenderHint(QPainter::Antialiasing, false);
    setRenderHint(QPainter::SmoothPixmapTransform, false);

    QPalette palette = this->palette();
    palette.setColor(QPalette::Base, Qt::white);
    palette.setColor(QPalette::Window, Qt::white);
    setPalette(palette);
    setAutoFillBackground(true);
    viewport()->setPalette(palette);
    viewport()->setAutoFillBackground(true);
    setBackgroundBrush(Qt::white);

    // Action Control
    crosshairItem = new CrosshairItem(this);
    actionCrosshair = new QAction(QIcon(":/Resources/Icons/icons8-crosshair-48.png"), "Crosshair", this);
    actionCrosshair->setCheckable(true);
    connect(actionCrosshair, &QAction::toggled, this, [=](bool on){
        if(on){
            if(scene->sceneRect().isEmpty()){
                return;
            }
            if(!isItemExisting(crosshairItem)){
                addGraphicsItem(crosshairItem);
            }
        }else{
            if(isItemExisting(crosshairItem))
                removeGraphicsItem(crosshairItem);
        }
    });

    actionSetting = new QAction(QIcon(":/Resources/Icons/icons8-photo-editor-48.png"), "Settings", this);
    connect(actionSetting, &QAction::triggered, this, [=]{
        setting->exec();
    });

    actionZoomIn = new QAction(QIcon(":/Resources/Icons/icons8-zoom-in-48.png"), "Zoom In", this);
    connect(actionZoomIn, &QAction::triggered, this, [=](){
        setScale(scaleUpFactor);
    });
    actionZoomOut = new QAction(QIcon(":/Resources/Icons/icons8-zoom-out-48.png"), "Zoom Out", this);
    connect(actionZoomOut, &QAction::triggered, this, [=](){
        setScale(scaleDownFactor);
    });
    actionOriginal = new QAction(QIcon(":/Resources/Icons/icons8-one-to-one-48.png"), "Original Size", this);
    connect(actionOriginal, &QAction::triggered, this, [=](){
        setRatio(1.0);
    });
    QIcon fitIcon(QPixmap(":/Resources/Icons/icons8-expand-48.png"));
    fitIcon.addPixmap(QPixmap(":/Resources/Icons/icons8-collapse-48.png"), QIcon::Normal, QIcon::On);
    actionFit = new QAction(QIcon(fitIcon), "Fit", this);
    actionFit->setCheckable(true);
    actionFit->setChecked(false);
    connect(actionFit, &QAction::toggled, this, [=](bool on){
        if(on){
            currentScale = this->transform();
            resizeEvent(nullptr);
            setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        }else{
            setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
            setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
            setTransform(currentScale);
        }

        doubleSpinBoxRatio->setValue(this->transform().m11() * 100);
        actionFit->setChecked(on);
        actionZoomIn->setEnabled(!on);
        actionZoomOut->setEnabled(!on);
        actionOriginal->setEnabled(!on);
        doubleSpinBoxRatio->setEnabled(!on);
    });
    doubleSpinBoxRatio = new QDoubleSpinBox(this);

#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
    doubleSpinBoxRatio->setFixedSize(80, 27);
#else
    doubleSpinBoxRatio->setFixedSize(70, 27);
#endif
    doubleSpinBoxRatio->setReadOnly(false);
    doubleSpinBoxRatio->setObjectName("ScaleItem");
    doubleSpinBoxRatio->setFocusPolicy(Qt::ClickFocus);
    doubleSpinBoxRatio->setFrame(true);
    doubleSpinBoxRatio->setRange(1, 9999.9);
    doubleSpinBoxRatio->setValue(100);
    doubleSpinBoxRatio->setSuffix(" %");
    doubleSpinBoxRatio->setDecimals(1);
    doubleSpinBoxRatio->setSingleStep(10);
    doubleSpinBoxRatio->setAlignment(Qt::AlignRight);
    doubleSpinBoxRatio->setToolTip("Scale");
    connect(doubleSpinBoxRatio, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [=](double val){
        setRatio(val/100);
    });

    setOptimizationFlag(QGraphicsView::DontAdjustForAntialiasing, true);
    setOptimizationFlag(QGraphicsView::DontSavePainterState, true);

    setting = new GraphicsSetting(this, parent);
    histogramTimer.start();
}

MQIT::GraphicsView::~GraphicsView(){
    if(histogramWidget) delete histogramWidget;
}

void MQIT::GraphicsView::setRatio(float ratio){
    QTransform matrix = QTransform(ratio, 0, 0, ratio, 0, 0);
    setTransform(matrix);
    doubleSpinBoxRatio->blockSignals(true);
    doubleSpinBoxRatio->setValue(this->transform().m11() * 100);
    doubleSpinBoxRatio->blockSignals(false);
}

void MQIT::GraphicsView::setScale(float zoomPercent){ // 1 = 100%, 1.5 = 150%, 0.5 = 50%
    QTransform matrix = this->transform();
    matrix.scale(zoomPercent, zoomPercent);
    setTransform(matrix);
    doubleSpinBoxRatio->blockSignals(true);
    doubleSpinBoxRatio->setValue(this->transform().m11() * 100);
    doubleSpinBoxRatio->blockSignals(false);
}

qreal MQIT::GraphicsView::getScale()
{
    return this->transform().m11();
}

QRectF MQIT::GraphicsView::getCurrentViewportNormalized() const
{
    const QRectF sr = scene->sceneRect();
    if (sr.isEmpty()) {
        return QRectF(0.0, 0.0, 1.0, 1.0);
    }

    const QRectF viewScene = mapToScene(viewport()->rect()).boundingRect();
    QRectF visible = viewScene.intersected(sr);
    if (visible.isEmpty()) {
        visible = sr;
    }

    const qreal nx = (visible.left() - sr.left()) / sr.width();
    const qreal ny = (visible.top() - sr.top()) / sr.height();
    const qreal nw = visible.width() / sr.width();
    const qreal nh = visible.height() / sr.height();

    return QRectF(
        qBound<qreal>(0.0, nx, 1.0),
        qBound<qreal>(0.0, ny, 1.0),
        qBound<qreal>(0.0, nw, 1.0),
        qBound<qreal>(0.0, nh, 1.0));
}

void MQIT::GraphicsView::setCurrentViewportCenterNormalized(const QPointF &center)
{
    if (actionFit->isChecked()) return;

    const QRectF sr = scene->sceneRect();
    if (sr.isEmpty()) return;

    const qreal cx = qBound<qreal>(0.0, center.x(), 1.0);
    const qreal cy = qBound<qreal>(0.0, center.y(), 1.0);

    const QPointF sceneCenter(
        sr.left() + cx * sr.width(),
        sr.top() + cy * sr.height());

    centerOn(sceneCenter);
}

void MQIT::GraphicsView::resetScale(){
    resetTransform();
    currentScale = this->transform();
    doubleSpinBoxRatio->blockSignals(true);
    doubleSpinBoxRatio->setValue(this->transform().m11() * 100);
    doubleSpinBoxRatio->blockSignals(false);
}

void MQIT::GraphicsView::setViewMode(ViewMode mode)
{
    switch(mode){
    case SelectionMode:{
        setDragMode(DragMode::RubberBandDrag);
        setRubberBandSelectionMode(Qt::ItemSelectionMode::ContainsItemBoundingRect);
        viewport()->setCursor(Qt::CursorShape::ArrowCursor);
    }break;
    case DrawingMode:{
        setDragMode(DragMode::NoDrag);
        viewport()->setCursor(Qt::CursorShape::CrossCursor);
    }break;
    case StandardMode:{
        setDragMode(DragMode::NoDrag);
        viewport()->setCursor(Qt::CrossCursor);
        // setDragMode(DragMode::ScrollHandDrag);
    }break;
    }
    currentMode = mode;
}

void MQIT::GraphicsView::setImage(const QImage &image, int shifted){
    {
        QMutexLocker locker(&mutex);
        currentImage = image;
        pendingImage = image;
        pendingShift = shifted;
        if(frameFlushScheduled) return;
        frameFlushScheduled = true;
    }
    QMetaObject::invokeMethod(this, &GraphicsView::flushPendingFrame, Qt::QueuedConnection);
}

void MQIT::GraphicsView::flushPendingFrame()
{
    QImage image;
    int shifted = 0;
    {
        QMutexLocker locker(&mutex);
        image = pendingImage;
        shifted = pendingShift;
        frameFlushScheduled = false;
    }

    if(shifted==0){
        scene->setImage(image);
    }else{
        scene->setImage(shiftImage(image, shifted));
    }
    scene->setSceneRect(scene->getPixmapItem()->boundingRect());
    if(!scene->sceneRect().isEmpty() && actionCrosshair->isChecked()){
        if(!isItemExisting(crosshairItem)){
            addGraphicsItem(crosshairItem);
        }
    }

    if(histogramWidget && histogramWidget->isVisible() && histogramTimer.elapsed() >= 120){
        histogramWidget->setImage(currentImage);
        histogramTimer.restart();
    }
    for (QGraphicsItem *item : scene->items()) {
        auto *profileItem = dynamic_cast<LineProfileItem*>(item);
        if (!profileItem) continue;
        profileItem->setImage(currentImage, profileItem->getLine());
    }
    if(actionFit->isChecked()) resizeEvent(nullptr);
}

void MQIT::GraphicsView::addGraphicsItem(QGraphicsItem *item){
    QMutexLocker locker(&mutex);
    item->setVisible(graphicsItemVisible);
    if(scene){
        scene->addItem(item);
    }
}

void MQIT::GraphicsView::removeGraphicsItem(QGraphicsItem *item){
    if(scene){
        scene->removeItem(item);
    }
}

bool MQIT::GraphicsView::isItemExisting(QGraphicsItem *item)
{
    auto items =scene->items();
    for(int i=0; i<items.size(); ++i){
        if(item == items.at(i)) return true;
    }
    return false;
}

void MQIT::GraphicsView::setGraphicsItemsVisible(bool on){
    for(int i=0; i<scene->items().size(); ++i){
        if(scene->getPixmapItem() != scene->items().at(i)) scene->items().at(i)->setVisible(on);
    }
    graphicsItemVisible = on;
}

void MQIT::GraphicsView::showContextMenu(QGraphicsItem *item, const QPoint &pos){
    QMenu menu("Menu", this);


    if(item == nullptr){ // this case is for Graphics View
        menu.addAction(static_cast<GraphicsWidget*>(parentWidget())->actionToolBar);
        menu.addAction(static_cast<GraphicsWidget*>(parentWidget())->actionStatusBar);
        menu.addSeparator();

        menu.addAction(actionFit);
        menu.addAction(actionOriginal);
        menu.addAction(actionZoomIn);
        menu.addAction(actionZoomOut);
        menu.addSeparator();

        QAction *actionHistogram = new QAction("Histogram", this);
        actionHistogram->setIcon(QIcon(":/Resources/Icons/icons8-histogram-48.png"));
        menu.addAction(actionHistogram);
        connect(actionHistogram, &QAction::triggered, this, [this]{
            setHistogramMode(true);
        });

        QAction *actionLineProfile = new QAction("Line Profile", this);
        actionLineProfile->setIcon(QIcon(":/Resources/Icons/icons8-measure-48.png"));
        menu.addAction(actionLineProfile);
        connect(actionLineProfile, &QAction::triggered, this, [this]{
            setLineProfileMode(true);
        });
    }else{
        auto currentItem = dynamic_cast<GraphicsItem*>(item);
        if(!currentItem) return;


        QAction *itemName = new QAction(this);
        itemName->setEnabled(false);
        menu.addAction(itemName);
        menu.addSeparator();
        itemName->setIconText(currentItem->getName());
        auto actions = currentItem->getActions();
        if(!actions.isEmpty()) {
            menu.addActions(actions);
        }
    }
    menu.addSeparator();

    QAction actionClear("Clear all", this);
    actionClear.setIcon(QIcon(":/Resources/Icons/icons8-clear-48.png"));
    connect(&actionClear, &QAction::triggered, this, [this]{
        for(auto &item : this->scene->items()){
            if(item == crosshairItem) continue;
            if(item == this->scene->getPixmapItem()) continue;
            delete item;
        }
    });
    viewport()->update();
    menu.addAction(&actionClear);    
    menu.exec(mapToGlobal(pos));
}

void MQIT::GraphicsView::setContextMenuEnable(bool on)
{
    contextMenuEnable = on;
}

void MQIT::GraphicsView::setLineProfileMode(bool on){
    lineProfileMode = on;
    if(!on){
        setViewMode(ViewMode::StandardMode);
    }else{
        setViewMode(ViewMode::DrawingMode);
    }
}

void MQIT::GraphicsView::setHistogramMode(bool on)
{
    if(on){
        if(!histogramWidget){
            histogramWidget = new HistogramWidget(this);
            connect(histogramWidget, &HistogramWidget::closed, this,[this](){
                setHistogramMode(false);
            });
        }
        if(!getCurrentImage().isNull()) histogramWidget->setImage(getCurrentImage());

        histogramWidget->show();
    }else{
        histogramWidget->hide();
        if(histogramWidget) histogramWidget->deleteLater();
        histogramWidget = nullptr;
    }
}

void MQIT::GraphicsView::setCrosshairEnable(bool on)
{
    actionCrosshair->setChecked(on);
}

void MQIT::GraphicsView::clear(){ // All clear on Graphics View
    QMutexLocker locker(&mutex);
    try{
        for(auto &item : scene->items()){
            if(item != scene->getPixmapItem()){
                if(item == crosshairItem) continue;
                scene->removeItem(item);
                delete item;
            }else{
                scene->setImage(QImage());
            }
        }
    }catch(std::exception &e){
        qDebug() << "clear:" << e.what();
    }catch(...){
        qDebug() << "clear:" << "Unknowned error occurred.";
    }
}

void MQIT::GraphicsView::reset(){
    scene->setSceneRect(0,0,0,0);
    clear();
    if(isItemExisting(crosshairItem)){
        removeGraphicsItem(crosshairItem);
    }
    setLogo(true);
}

void MQIT::GraphicsView::setFit(bool on){
    actionFit->setChecked(on);
}

void MQIT::GraphicsView::resizeEvent(QResizeEvent *){

    if (actionFit->isChecked()) {
        const QRectF sr = scene->sceneRect();
        if (!sr.isEmpty() && viewport()) {
            QRectF vr = viewport()->rect();

            if (vr.width() > 0 && vr.height() > 0) {
                const qreal sx = vr.width()  / sr.width();
                const qreal sy = vr.height() / sr.height();
                qreal s = qMin(sx, sy);
                // Avoid 1px underfill caused by floating-point rounding near exact fit.
                if (sx <= sy) {
                    s = vr.width() / sr.width();
                } else {
                    s = vr.height() / sr.height();
                }

                const qreal scaledW = sr.width()  * s;
                const qreal scaledH = sr.height() * s;
                const qreal dx = vr.left() + (vr.width()  - scaledW) * 0.5;
                const qreal dy = vr.top()  + (vr.height() - scaledH) * 0.5;

                QTransform m;
                m.translate(dx, dy);
                m.scale(s, s);
                m.translate(-sr.left(), -sr.top());
                setTransform(m);
            }
        }
        doubleSpinBoxRatio->setValue(transform().m11() * 100);
    }

    updateSceneRect(this->viewport()->rect());
}

void MQIT::GraphicsView::drawBackground(QPainter *painter, const QRectF &rect){
    QGraphicsView::drawBackground(painter, rect);

    if(logo){
        QTransform originalTransform = painter->transform();
        painter->resetTransform();

        QPointF center = originalTransform.map(rect.center());
        int x = center.x() - (logoImage.width() / 2.0);
        int y = center.y() - (logoImage.height() / 2.0);

        x -= this->horizontalScrollBar()->value();
        y -= this->verticalScrollBar()->value();

        painter->drawPixmap(x, y, QPixmap::fromImage(logoImage));
        painter->setTransform(originalTransform);
    }
}

void MQIT::GraphicsView::drawForeground(QPainter *painter, const QRectF &rect)
{
    QGraphicsView::drawForeground(painter, rect);
}

void MQIT::GraphicsView::mousePressEvent(QMouseEvent *event){
    auto item = itemAt(event->pos());
    if(currentMode == StandardMode &&
        event->button() == Qt::LeftButton &&
        !actionFit->isChecked() &&
        (!item || !item->isSelected())){
        auto pos = mapToScene(event->pos());
        pressedPos = pos;
        lastMouseViewportPos = event->pos();
        mousePressed = true;
        setInteractive(false);
        viewport()->setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }

    // Selection Mode, Draw Mode, Standard Mode.. is enough?
    QGraphicsView::mousePressEvent(event);
    auto pos = mapToScene(event->pos());
    if((pos.x() <0 || pos.x() >= scene->sceneRect().width()) ||
        (pos.y() <0 || pos.y() >= scene->sceneRect().height())) return;

    switch(currentMode){
    case SelectionMode:{} break;
    case DrawingMode:{
        if(item){
            if(item->isSelected()){
                // When item is selected, It may don't do anything in this, Just letting this item goes their way to do something when itself is selected.
            }else{
                // If is not selected anything, that means need to do something like drawing or so.
                if(lineProfileMode && event->button() == Qt::LeftButton){
                    pressedPos = pos;
                    mousePressed = true;
                    lineProfile = new LineProfileItem(this);
                    lineProfile->setFirstPosition(pos);
                    lineProfile->setLastPosition(pos);
                }
            }
        }
    } break;
    case StandardMode:{}break;
    }

    if(event->button() == Qt::RightButton){
        if(contextMenuEnable){
            if(item && item->zValue() != -1){
                item->setSelected(true);
                showContextMenu(item, event->pos());
            }else{
                showContextMenu(nullptr, event->pos());
            }
        }
    }
    viewport()->update();
}

void MQIT::GraphicsView::mouseMoveEvent(QMouseEvent *event){
    if(currentMode == StandardMode &&
        mousePressed &&
        !actionFit->isChecked()){
        const QPoint dVp = event->pos() - lastMouseViewportPos;
        if(!dVp.isNull()){
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() - dVp.x());
            verticalScrollBar()->setValue(verticalScrollBar()->value() - dVp.y());
            lastMouseViewportPos = event->pos();
        }
        emit currentPos(mapToScene(event->pos()));
        viewport()->update();
        event->accept();
        return;
    }

    QGraphicsView::mouseMoveEvent(event);
    auto pos = mapToScene(event->pos());

    if((pos.toPoint().x() <0 || pos.toPoint().x() >= scene->sceneRect().width()) ||
        (pos.toPoint().y() <0 || pos.toPoint().y() >= scene->sceneRect().height())) return;

    auto item = itemAt(event->pos());
    switch(currentMode){
    case SelectionMode:{} break;
    case DrawingMode:{
        if(item){
            if(item->isSelected());
            else{
                if(lineProfileMode && mousePressed){
                    lineProfile->setLastPosition(pos);
                }
            }
        }
    } break;
    case StandardMode:{} break;
    }

    emit currentPos(pos);
    viewport()->update();
}

void MQIT::GraphicsView::mouseReleaseEvent(QMouseEvent *event){
    if(currentMode == StandardMode &&
        mousePressed &&
        event->button() == Qt::LeftButton){
        mousePressed = false;
        setInteractive(true);
        viewport()->setCursor(Qt::CrossCursor);
        event->accept();
        return;
    }

    QGraphicsView::mouseReleaseEvent(event);
    auto pos = mapToScene(event->pos());
    if((pos.x() <0 || pos.x() >= scene->sceneRect().width()) ||
        (pos.y() <0 || pos.y() >= scene->sceneRect().height())) return;

    auto item = itemAt(event->pos());
    mousePressed = false;

    switch(currentMode){
    case SelectionMode:{} break;
    case DrawingMode:{
        if(item){
            if(item->isSelected());
            else{
                if(event->button() == Qt::LeftButton){
                    if(pressedPos == pos){
                        if(lineProfile){
                            delete lineProfile;
                            lineProfile = nullptr;
                        }

                        return;
                    }
                    if(lineProfileMode && pressedPos != pos && lineProfile != nullptr){

                        lineProfile->setImage(getCurrentImage(), lineProfile->getLine(), true);
                        // lineProfile->getWidget()->move(mapToGlobal(event->pos().toPointF()).toPoint() + QPoint(5,5));
                        lineProfile->getWidget()->show();
                        setLineProfileMode(false);
                    }
                }
            }
        }
    } break;
    case StandardMode:{
        setInteractive(true);
        viewport()->setCursor(Qt::CrossCursor);
    } break;
    }
    viewport()->update();
}

void MQIT::GraphicsView::keyPressEvent(QKeyEvent *event)
{
    if(event->key() == Qt::Key_Escape){
        if(lineProfileMode){
            lineProfileMode = false;
            setViewMode(ViewMode::StandardMode);
        }
    }
}

void MQIT::GraphicsView::wheelEvent(QWheelEvent *event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
    const bool ctrlPressed = (event->modifiers() & Qt::ControlModifier);
    const QPoint angleDelta = event->angleDelta();
#else
    const bool ctrlPressed = (event->modifiers() & Qt::ControlModifier);
    const QPoint angleDelta = event->angleDelta();
#endif

    if (!ctrlPressed) {
        QGraphicsView::wheelEvent(event);
        return;
    }

    if (actionFit && actionFit->isChecked()) {
        event->accept();
        return;
    }

    const int deltaY = angleDelta.y();
    if (deltaY == 0) {
        event->accept();
        return;
    }
    const float factor = (deltaY > 0) ? scaleUpFactor : scaleDownFactor;

    const auto oldAnchor = transformationAnchor();
    setTransformationAnchor(QGraphicsView::AnchorUnderMouse);

    setScale(factor);
    setTransformationAnchor(oldAnchor);

    event->accept();

}
