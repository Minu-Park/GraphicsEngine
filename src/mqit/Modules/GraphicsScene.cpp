#include "GraphicsScene.h"
#include "Modules/GraphicsView.h"

MQIT::GraphicsScene::GraphicsScene(GraphicsView *parent) : parent(parent){
    Pixmap.setZValue(-1);
    addItem(&Pixmap);
}

MQIT::GraphicsScene::~GraphicsScene(){
}

void MQIT::GraphicsScene::setImage(const QImage &image){
    Pixmap.setPixmap(QPixmap::fromImage(image));
}
