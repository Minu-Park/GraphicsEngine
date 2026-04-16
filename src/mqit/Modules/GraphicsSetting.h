#ifndef GRAPHICSSETTING_H
#define GRAPHICSSETTING_H
#include <QDialog>
#include <QVBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QComboBox>
#include <QPainter>
#include <QSpinBox>
#include <QCheckBox>
#include <QColorDialog>

namespace MQIT{
class GraphicsView;
class GraphicsSetting : public QDialog{
    Q_OBJECT
public:
    GraphicsSetting(GraphicsView *view, QWidget *parent);

private:
    QVBoxLayout *layout;

    // Crosshair
    QGroupBox *groupBoxCrosshair;
    QPushButton *pushButtonCrosshairColor;
    QComboBox *comboBoxCrosshairStyle;
    QSpinBox *spinBoxWidth;
    QCheckBox *checkBoxAutoWidth;


};
}
#endif // GRAPHICSSETTING_H
