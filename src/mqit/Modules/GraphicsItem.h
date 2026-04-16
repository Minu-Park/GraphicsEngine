#ifndef GRAPHICSITEM_H
#define GRAPHICSITEM_H
#include <QGraphicsItem>
#include <QDialog>
#include <QVBoxLayout>
#include <QIcon>
namespace MQIT{
class GraphicsView;
class GraphicsItem;
class GraphicsItemDialog : public QDialog{
    Q_OBJECT
public:
    GraphicsItemDialog(GraphicsView* parent=nullptr, GraphicsItem *item=nullptr) : parent(parent), layout(new QVBoxLayout){
        setLayout(layout);
        setWindowFlags(Qt::Tool);
        if(parent!=nullptr) setWindowIcon(reinterpret_cast<QWidget*>(parent)->parentWidget()->windowIcon());
    }

protected:
    QVBoxLayout *layout = nullptr;
    GraphicsView *parent = nullptr;
};

class GraphicsItem : public QGraphicsItem{
public:
    GraphicsItem(GraphicsView *parent = nullptr) : parent(parent){
        setAcceptHoverEvents(true);
        setFlag(QGraphicsItem::ItemIsSelectable, true);
        setCursor(Qt::CursorShape::PointingHandCursor);
    }
    virtual ~GraphicsItem(){
        delete dialog;
    }
    QDialog *getConfigurationDialog(){ // Changing positions of the item
        return dialog;
    }
    virtual QString getName() const = 0;
    QList<QAction*> getActions(){
        return dialog->actions();
    }

protected:
    void setDialog(QDialog *customDialog){
        dialog = customDialog;
    }
    QDialog *dialog = nullptr;
    GraphicsView *parent = nullptr;

};
}
#endif // GRAPHICSITEM_H
