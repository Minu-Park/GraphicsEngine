#ifndef GRAPHICSWIDGET_H
#define GRAPHICSWIDGET_H
#include <QWidget>
#include <QSpacerItem>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QToolBar>
#include <QFileDialog>
#include <QStatusBar>
#include <QMessageBox>
#include <QImageReader>
#include <QCheckBox>
#include <QColorDialog>
#include <QGroupBox>
#include <QComboBox>
#include <QMutex>
#include <QTimer>
#include <QAction>
#include <QIcon>
#include <QPointF>
#include <QRectF>
#include "Modules/GraphicsView.h"

namespace MQIT{
class GraphicsWidget : public QWidget{
    Q_OBJECT
public:
    explicit GraphicsWidget(QWidget *parent = nullptr);
    ~GraphicsWidget() override = default;
    void initToolBar();
    void initStatusBar();
    void addWidget(QWidget *widget);
    void addAction(QAction *action);
    void removeAction(QAction *action);
    void setToolBarEnable(bool on);
    void setStatusBarEnable(bool on);

    QList<QAction*> getToolBarItems();

    void clear() const;   // Remove all items from scene
    void reset() const;   // Remove all items from scene including sceneRect
    void setSizeGrip(bool on);
    void setLogo(bool on) const;
    void setLogoImage(const QImage &logoImage) const;
    bool isFit() const { return view->isFit(); }

    const QImage& getImage() const { return view->getCurrentImage(); }
    GraphicsView* getView() const { return view; }
    QAction *getActionZoomIn() const { return view->getActionZoomIn(); }
    QAction *getActionZoomOut() const { return view->getActionZoomOut(); }
    QAction *getActionFit() const { return view->getActionFit(); }
    qreal getZoomPercent() const { return view->transform().m11() * 100.0; }
    QRectF getCurrentViewportNormalized() const { return view->getCurrentViewportNormalized(); }
    void setCurrentViewportCenterNormalized(const QPointF &center) const { view->setCurrentViewportCenterNormalized(center); }

public slots:
    void setImage(const QImage &image);
    void updateImage();
    void addGraphicsItem(QGraphicsItem *item) const;
    void setFit(bool on) const;
    void setZoomPercent(qreal percent) const;
    void setFPSEnable(bool on);
    void setBitShift(int val);
    void setCrosshair(bool on) const;
    void setCrosshairOptions(QColor color, Qt::PenStyle style, int width, bool autoWidth) const;
    bool isCrosshairEnabled() const;

signals:
    void fileSelected(const QString& filePath);

private:
    friend GraphicsView;
    QMutex mutex;
    GraphicsView *view = nullptr;
    QVBoxLayout *layout = nullptr;
    QToolBar toolBar;
    QAction* actionToolBar{};

    QStatusBar statusBar;
    QAction* actionStatusBar{};
    QLabel *labelImageInformation = nullptr;

    // FPS
    QLabel labelFPS;
    QTimer fpsTimer;
    int timerCnt = 0;

    // Image Control
    int bitShift = 0;
    QString lastImageInfoText;

};
}
#endif // GRAPHICSWIDGET_H
