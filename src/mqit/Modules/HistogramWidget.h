#ifndef HISTOGRAMWIDGET_H
#define HISTOGRAMWIDGET_H

#include <QHeaderView>
#include <QObject>
#include <QWidget>
#include <QDebug>
#include <QVBoxLayout>
#include <QIcon>
#include <QTableWidget>
#include "Modules/Graph.h"

namespace MQIT{
class HistogramWidget : public QWidget{
    Q_OBJECT
public:
    HistogramWidget(QWidget *parent);
    void setImage(const QImage &image);
    QAction* getAction(){
        return action;
    }

signals:
    void closed();

private:
    Graph *graph;
    std::vector<std::vector<int>> histogram;
    QHBoxLayout layout;
    QTableWidget *tableWidget;
    QAction *action;


protected:
    void closeEvent(QCloseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Escape) {
            deleteLater();
            emit closed();
        }else{
            QWidget::keyPressEvent(event);
        }
    }
};
}

#endif // HISTOGRAMWIDGET_H
