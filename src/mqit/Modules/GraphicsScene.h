#ifndef GRAPHICSSCENE_H
#define GRAPHICSSCENE_H
#include <QGraphicsScene>
#include <QGraphicsPixmapItem>
#include <QGraphicsSceneMouseEvent>
#include <QDebug>

namespace MQIT{
class GraphicsView;
class GraphicsScene : public QGraphicsScene{
    Q_OBJECT
public:
    GraphicsScene(GraphicsView *parent);
    ~GraphicsScene();
    void setImage(const QImage &image);
    QGraphicsPixmapItem* getPixmapItem(){ return &Pixmap;}
    GraphicsView* getView(){ return parent; }

private:
    QGraphicsPixmapItem Pixmap;
    GraphicsView *parent;

};
}
#endif // GRAPHICSSCENE_H
