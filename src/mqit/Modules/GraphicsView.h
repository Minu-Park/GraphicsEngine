#ifndef GRAPHICSVIEW_H
#define GRAPHICSVIEW_H

#include <QGraphicsSceneEvent>
#include <QGraphicsRectItem>
#include <QDoubleSpinBox>
#include <QDebug>
#include <QObject>
#include <QGraphicsView>
#include <QVBoxLayout>
#include <QPushButton>
#include <QLabel>
#include <QScrollBar>
#include <QMouseEvent>
#include <QMutex>
#include <QMenu>
#include <QAction>
#include <QFileDialog>
#include <QMessageBox>
#include <QWheelEvent>
#include <QElapsedTimer>

#include "Modules/GraphicsScene.h"
#include "Modules/HistogramWidget.h"
#include "Modules/CrosshairWidget.h"
#include "Modules/LineProfileItem.h"
#include "Modules/GraphicsSetting.h"

namespace MQIT{
enum ViewMode{
    SelectionMode,
    DrawingMode,
    StandardMode
};
class GraphicsWidget;
class GraphicsView : public QGraphicsView {
    Q_OBJECT
public:
    GraphicsView(QWidget *parent);
    ~GraphicsView() override;

    QAction *getActionCrosshair() const { return actionCrosshair; }
    QAction *getActionSetting() const { return actionSetting; }
    QAction *getActionZoomIn() const { return actionZoomIn; }
    QAction *getActionZoomOut() const { return actionZoomOut; }
    QAction *getActionFit() const { return actionFit; }

    void setRatio(float ratio);
    void setScale(float zoomPercent);
    qreal getScale();
    void resetScale();
    bool isFit() const { return actionFit->isChecked(); }

    void setLogo(bool on){ logo = on; }
    void setLogoImage(const QImage& image){ logoImage = image;}
    void setViewMode(ViewMode mode);
    void setImage(const QImage &image, int shifted=0);
    const QImage& getCurrentImage(){ return currentImage;}
    QRectF getCurrentViewportNormalized() const;
    void setCurrentViewportCenterNormalized(const QPointF &center);

    void addGraphicsItem(QGraphicsItem *item);
    void removeGraphicsItem(QGraphicsItem *item);
    bool isItemExisting(QGraphicsItem *item);

    void setLineProfileMode(bool on);
    void setHistogramMode(bool on);
    void setCrosshairEnable(bool on);
    void setGraphicsItemsVisible(bool on);
    void clear();
    void reset();
    void showContextMenu(QGraphicsItem *item, const QPoint &pos);
    void setContextMenuEnable(bool on);

    CrosshairItem *getCrosshairItem() const { return crosshairItem; }

signals:
    void currentPos(QPointF point);
    void histogramWidgetClosed();

public slots:
    void setFit(bool on);
    void flushPendingFrame();

private:
    friend GraphicsWidget;
    GraphicsSetting *setting = nullptr;
    QAction *actionSetting = nullptr;
    QAction *actionFit = nullptr;
    QAction *actionZoomIn = nullptr;
    QAction *actionZoomOut = nullptr;
    QAction *actionOriginal = nullptr;
    QAction *actionCrosshair = nullptr;
    QDoubleSpinBox *doubleSpinBoxRatio = nullptr;

    GraphicsScene *scene;
    QImage logoImage;
    QImage currentImage;
    QImage pendingImage;
    QMutex mutex;
    bool fitMode = false;
    bool graphicsItemVisible = true;
    bool lineProfileMode = false;
    bool mousePressed = false;
    QPointF pressedPos;
    QPoint lastMouseViewportPos;
    bool logo = true;
    bool contextMenuEnable = true;
    float scaleUpFactor = 1.2;
    float scaleDownFactor = 0.8;
    bool frameFlushScheduled = false;
    int pendingShift = 0;
    QElapsedTimer histogramTimer;

    HistogramWidget *histogramWidget=nullptr;
    LineProfileItem *lineProfile=nullptr;
    CrosshairItem *crosshairItem = nullptr;

    QTransform currentScale = QTransform(1,0,0,1,0,0);
    ViewMode currentMode = ViewMode::StandardMode;


protected:
    void resizeEvent(QResizeEvent *) override;
    void drawBackground(QPainter *painter, const QRectF &rect) override;
    void drawForeground(QPainter *painter, const QRectF &rect) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    // bool viewportEvent(QEvent *event) override;
};
}

#endif // GRAPHICSVIEW_H
