#include "GraphicsSetting.h"
#include "GraphicsView.h"

MQIT::GraphicsSetting::GraphicsSetting(GraphicsView *view, QWidget *parent) : QDialog(parent){
    layout = new QVBoxLayout;
    setLayout(layout);
    setBaseSize(500,500);
    setWindowTitle("Graphics Setting");
    Qt::WindowFlags flags = windowFlags();
    flags &= ~Qt::WindowContextHelpButtonHint;
    setWindowFlags(flags);

    /// CROSSHAIR OPTIONS
    groupBoxCrosshair = new QGroupBox("Crosshair");
    connect(groupBoxCrosshair, &QGroupBox::toggled, this, [=](bool on){
        if(view->getActionCrosshair()){
            view->getActionCrosshair()->setChecked(on);
        }
    });
    connect(view->getActionCrosshair(), &QAction::toggled, this, [=](bool on){
        groupBoxCrosshair->blockSignals(true);
        groupBoxCrosshair->setChecked(on);
        groupBoxCrosshair->blockSignals(false);
    });


    QVBoxLayout *layoutCrosshair = new QVBoxLayout;
    QHBoxLayout *layoutCrosshairColor = new QHBoxLayout;
    QLabel *labelCrosshairColor = new QLabel("Color :");
    pushButtonCrosshairColor = new QPushButton("");
    pushButtonCrosshairColor->setFixedSize(30, 22);
    pushButtonCrosshairColor->setStyleSheet("QPushButton { background-color: rgba(245,157,33,200); border: 1px solid lightgray; border-radius: 4px; }");
    connect(pushButtonCrosshairColor, &QPushButton::clicked, this, [=](){
        auto color = QColorDialog::getColor(QColor(245,157,33,200), this, "Choose a color", QColorDialog::ColorDialogOption::ShowAlphaChannel);
        if(!color.isValid()) return;
        pushButtonCrosshairColor->setStyleSheet("QPushButton {background-color:" + color.name() + "; border: 1px solid lightgray; border-radius: 4px; }");

        view->getCrosshairItem()->properties.color = color;
    });
    layoutCrosshairColor->addWidget(labelCrosshairColor);
    layoutCrosshairColor->addWidget(pushButtonCrosshairColor);
    groupBoxCrosshair->setLayout(layoutCrosshair);
    groupBoxCrosshair->setCheckable(true);
    groupBoxCrosshair->setChecked(false);

    layoutCrosshair->addLayout(layoutCrosshairColor);
    QHBoxLayout *layoutCrosshairStyle = new QHBoxLayout;
    QLabel *labelCrosshairStyle = new QLabel("Style :");
    comboBoxCrosshairStyle = new QComboBox;
    auto createLinePixmap = [](Qt::PenStyle style) -> QPixmap {
        QPixmap pixmap(60, 10);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        QPen pen(Qt::black, 5, style);
        painter.setPen(pen);
        painter.drawLine(0, 5, 60, 5);
        painter.end();
        return pixmap;
    };
    comboBoxCrosshairStyle->addItem(QIcon(createLinePixmap(Qt::SolidLine)), "Solid", QVariant::fromValue(Qt::SolidLine));
    comboBoxCrosshairStyle->addItem(QIcon(createLinePixmap(Qt::DotLine)), "Dot", QVariant::fromValue(Qt::DotLine));
    comboBoxCrosshairStyle->addItem(QIcon(createLinePixmap(Qt::DashLine)), "Dash 1", QVariant::fromValue(Qt::DashLine));
    comboBoxCrosshairStyle->addItem(QIcon(createLinePixmap(Qt::DashDotLine)), "Dash 2", QVariant::fromValue(Qt::DashDotLine));
    comboBoxCrosshairStyle->addItem(QIcon(createLinePixmap(Qt::DashDotDotLine)), "Dash 3", QVariant::fromValue(Qt::DashDotDotLine));
    connect(comboBoxCrosshairStyle, &QComboBox::currentTextChanged, this, [=](QString){
        view->getCrosshairItem()->properties.style = comboBoxCrosshairStyle->currentData().value<Qt::PenStyle>();
        view->getCrosshairItem()->update();
    });

    layoutCrosshairStyle->addWidget(labelCrosshairStyle);
    layoutCrosshairStyle->addWidget(comboBoxCrosshairStyle);
    layoutCrosshair->addLayout(layoutCrosshairStyle);

    QHBoxLayout *layoutCrosshairWidth = new QHBoxLayout;
    QLabel *labelCrosshairWidth = new QLabel("Width :");
    spinBoxWidth = new QSpinBox;
    spinBoxWidth->setAlignment(Qt::AlignmentFlag::AlignRight);
    spinBoxWidth->setRange(1, 100);
    spinBoxWidth->setValue(3);
    connect(spinBoxWidth, QOverload<int>::of(&QSpinBox::valueChanged), this ,[=]{
        view->getCrosshairItem()->properties.width = spinBoxWidth->value();
        view->getCrosshairItem()->update();
    });
    layoutCrosshairWidth->addWidget(labelCrosshairWidth);
    layoutCrosshairWidth->addWidget(spinBoxWidth);
    layoutCrosshair->addLayout(layoutCrosshairWidth);

    QHBoxLayout *layoutCrosshairAutoWidth = new QHBoxLayout;
    QLabel *labelCrosshairAutoWidth = new QLabel("Auto Width :");
    checkBoxAutoWidth = new QCheckBox;
    checkBoxAutoWidth->setChecked(true);
    checkBoxAutoWidth->setLayoutDirection(Qt::LayoutDirection::RightToLeft);
    connect(checkBoxAutoWidth, &QCheckBox::checkStateChanged, this, [=](Qt::CheckState state){
        view->getCrosshairItem()->properties.autoWidth = state == Qt::CheckState::Checked ? true : false;
        view->getCrosshairItem()->update();
    });

    layoutCrosshairAutoWidth->addWidget(labelCrosshairAutoWidth);
    layoutCrosshairAutoWidth->addWidget(checkBoxAutoWidth);
    layoutCrosshair->addLayout(layoutCrosshairAutoWidth);
    layout->addWidget(groupBoxCrosshair);




    /// DRAWING OPTIONS

    // QGroupBox *groupBoxDrawingOption = new QGroupBox("Drawing Option");
    // QVBoxLayout *layoutDrawingOption = new QVBoxLayout;
    // groupBoxDrawingOption->setLayout(layoutDrawingOption);
    // groupBoxDrawingOption->setCheckable(true);
    // groupBoxDrawingOption->setChecked(true);
    // connect(groupBoxDrawingOption, &QGroupBox::toggled, this, [&](bool on){
    //     view->setGraphicsItemsVisible(on);
    // });
    // layout.addWidget(groupBoxDrawingOption);

    // QHBoxLayout *layoutRectColor = new QHBoxLayout;
    // QLabel *labelRectColor = new QLabel("Rectangle Color :");
    // QPushButton *pushButtonRectColor = new QPushButton("");
    // pushButtonRectColor->setFixedSize(30, 20);
    // pushButtonRectColor->setStyleSheet("QPushButton { background-color: rgba(20,72,126, 127); border: 1px solid lightgray; }");
    // layoutRectColor->addWidget(labelRectColor);
    // layoutRectColor->addWidget(pushButtonRectColor);
    // connect(pushButtonRectColor, &QPushButton::clicked, this, [=](){
    //     auto color = QColorDialog::getColor(QColor(20,72,126,127), this, "Choose a color", QColorDialog::ColorDialogOption::ShowAlphaChannel);
    //     if(!color.isValid()) return;
    //     pushButtonRectColor->setStyleSheet("QPushButton {background-color:" + color.name() + "; border: 1px solid lightgray; }");
    //     // parent->setRectColor(color);
    // });
    // layoutDrawingOption->addLayout(layoutRectColor);

    // QHBoxLayout *layoutEllipseColor = new QHBoxLayout;
    // QLabel *labelEllipseColor = new QLabel("Ellipse Color :");
    // QPushButton *pushButtonEllipseColor = new QPushButton("");
    // pushButtonEllipseColor->setFixedSize(30, 20);
    // pushButtonEllipseColor->setStyleSheet("QPushButton { background-color: rgba(104, 189, 69,127); border: 1px solid lightgray; }");
    // layoutEllipseColor->addWidget(labelEllipseColor);
    // layoutEllipseColor->addWidget(pushButtonEllipseColor);
    // connect(pushButtonEllipseColor, &QPushButton::clicked, this, [=](){
    //     auto color = QColorDialog::getColor(QColor(104, 189, 69,127), this, "Choose a color", QColorDialog::ColorDialogOption::ShowAlphaChannel);
    //     if(!color.isValid()) return;
    //     pushButtonEllipseColor->setStyleSheet("QPushButton {background-color:" + color.name() + "; border: 1px solid lightgray; }");
    //     // parent->setEllipseColor(color);
    // });
    // layoutDrawingOption->addLayout(layoutEllipseColor);

    // QHBoxLayout *layoutOutlineColor = new QHBoxLayout;
    // QLabel *labelOutlineColor = new QLabel("Outline Color :");
    // QPushButton *pushButtonOutlineColor = new QPushButton("");
    // pushButtonOutlineColor->setFixedSize(30, 20);
    // pushButtonOutlineColor->setStyleSheet("QPushButton { background-color: rgba(249,157,51,127); border: 1px solid lightgray; }");
    // layoutOutlineColor->addWidget(labelOutlineColor);
    // layoutOutlineColor->addWidget(pushButtonOutlineColor);
    // connect(pushButtonOutlineColor, &QPushButton::clicked, this, [=](){
    //     auto color = QColorDialog::getColor(QColor(249,157,51,127), this, "Choose a color", QColorDialog::ColorDialogOption::ShowAlphaChannel);
    //     if(!color.isValid()) return;
    //     pushButtonOutlineColor->setStyleSheet("QPushButton {background-color:" + color.name() + "; border: 1px solid lightgray; }");
    //     // parent->setOutlineColor(color);
    // });
    // layoutDrawingOption->addLayout(layoutOutlineColor);

    // BIT SHIFT
    // QHBoxLayout *layoutBitShift = new QHBoxLayout;
    // QLabel *labelBitShift = new QLabel("Bit shift(16-bit mono only):");
    // QSpinBox *spinBoxBitShift = new QSpinBox;
    // spinBoxBitShift->setRange(0, 7);
    // spinBoxBitShift->setValue(0);
    // connect(spinBoxBitShift, QOverload<int>::of(&QSpinBox::valueChanged), this, [&](int val){
    //     // emit setBitShift(val);
    //     view->setImage(view->getCurrentImage());
    //     // parent->updateImage();
    // });
    // layoutBitShift->addWidget(labelBitShift);
    // layoutBitShift->addWidget(spinBoxBitShift);
    // layout->addLayout(layoutBitShift);

    // setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    // setMinimumSize(250, 150);
}
