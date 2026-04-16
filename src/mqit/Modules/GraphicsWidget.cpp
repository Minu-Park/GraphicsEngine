#include "GraphicsWidget.h"
#ifdef TIFF_ENABLED
#include "TiffReader.h"
#endif

#include <QPalette>

MQIT::GraphicsWidget::GraphicsWidget(QWidget *parent)
    : view(new GraphicsView(this)), layout(new QVBoxLayout(this))
{
    setParent(parent);
    setLayout(layout);

    if(parent!=nullptr) setWindowTitle(parent->windowTitle());
    if(parent!=nullptr) setWindowIcon(parent->windowIcon());

    layout->setSpacing(0);
    layout->setContentsMargins(0,0,0,0);
    layout->addWidget(&toolBar);
    layout->addWidget(view);
    layout->addWidget(&statusBar);

    initToolBar();
    initStatusBar();

    setLogo(true);
    setLogoImage(QImage(":/Resources/logo.png"));
}

void MQIT::GraphicsWidget::initToolBar(){
    actionToolBar = new QAction(this);
    actionToolBar->setIcon(QIcon(":/Resources/Icons/icons8-toolbar-48.png"));
    actionToolBar->setText("Tool Bar");
    actionToolBar->setCheckable(true);
    connect(actionToolBar, &QAction::toggled, &toolBar, &QToolBar::setVisible);
    actionToolBar->setChecked(true);

    toolBar.setWindowTitle("Image Tools");
    toolBar.setIconSize(QSize(24,24));
    toolBar.setMovable(false);
    toolBar.setFloatable(false);
    toolBar.setToolButtonStyle(Qt::ToolButtonIconOnly);
    toolBar.setContextMenuPolicy(Qt::PreventContextMenu);

    QWidget *spacer = new QWidget(this);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolBar.addWidget(spacer);

    QAction *actionLoadImage = new QAction(QIcon(":/Resources/Icons/icons8-image-file-add-48.png"),"Load an image", this);
    connect(actionLoadImage, &QAction::triggered, this, [=](){
        auto fileName = QFileDialog::getOpenFileName(this, "Load an image", QDir::currentPath(), "Image(*.png *.jpg *.jpeg *bmp *.tiff *.tif)");
        if(fileName.isEmpty()) return;
        if(fileName.contains(".tiff") || fileName.contains(".tif")){
#ifdef TIFF_ENABLED
            setImage(openTiff(fileName));
#else
            setImage(QImage(fileName));
#endif
        }else setImage(QImage(fileName));
    });
    QAction *actionSaveImage = new QAction(QIcon(":/Resources/Icons/icons8-save-as-48.png"), "Save this image", this);
    actionSaveImage->setShortcut(QKeySequence::Save);
    connect(actionSaveImage, &QAction::triggered, this, [=](){
        auto filePath = QFileDialog::getSaveFileName(this, "Save this image", QDir::currentPath() + "/untitled.png", "Image(*.png *.jpg *.bmp *.tif *.tiff)");
        if(filePath.isEmpty()) return;
        if(view->getCurrentImage().save(filePath))
            QMessageBox::information(this, windowTitle(), "This current image is successfully saved.");
        else
            QMessageBox::critical(this, windowTitle(), "Failed to save this current image.");
    });

    toolBar.addSeparator();
    toolBar.addAction(actionLoadImage);
    toolBar.addAction(actionSaveImage);
    toolBar.addAction(view->actionCrosshair);
    toolBar.addAction(view->actionSetting);
    toolBar.addSeparator();
    toolBar.addAction(view->actionZoomIn);
    toolBar.addAction(view->actionZoomOut);
    toolBar.addAction(view->actionOriginal);
    toolBar.addAction(view->actionFit);
    toolBar.addWidget(view->doubleSpinBoxRatio);
}

void MQIT::GraphicsWidget::initStatusBar()
{
    actionStatusBar = new QAction(this);
    actionStatusBar->setIcon(QIcon(":/Resources/Icons/icons8-bar-48.png"));
    actionStatusBar->setText("Status Bar");
    actionStatusBar->setCheckable(true);
    connect(actionStatusBar, &QAction::toggled, &statusBar, &QStatusBar::setVisible);
    actionStatusBar->setChecked(true);

    statusBar.setSizeGripEnabled(true);
    statusBar.setSizeGripEnabled(true);

    labelImageInformation = new QLabel(&statusBar);
    QLabel *labelCoordinateX = new QLabel(&statusBar);
    QLabel *labelCoordinateY = new QLabel(&statusBar);
    QLabel *labelPixelColor = new QLabel(&statusBar);
    QLineEdit *lineEditPixelColor= new QLineEdit(&statusBar);
    lineEditPixelColor->setObjectName("PixelColor");
    labelFPS.setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);

    QWidget *pixelColorWidget = new QWidget(&statusBar);
    pixelColorWidget->setLayout(new QHBoxLayout);
    pixelColorWidget->layout()->addWidget(labelPixelColor);
    pixelColorWidget->layout()->addWidget(lineEditPixelColor);
    pixelColorWidget->layout()->setContentsMargins(0,0,3,0);
    pixelColorWidget->layout()->setSpacing(3);
    pixelColorWidget->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    labelPixelColor->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    lineEditPixelColor->setFixedWidth(10);
    lineEditPixelColor->setFixedHeight(10);
    lineEditPixelColor->setAlignment(Qt::AlignVCenter | Qt::AlignHCenter);
    lineEditPixelColor->setReadOnly(true);
    lineEditPixelColor->setFrame(false);
    lineEditPixelColor->setHidden(true);


    QWidget *coordinateWidget = new QWidget(&statusBar);
    coordinateWidget->setLayout(new QHBoxLayout);
    coordinateWidget->layout()->addWidget(labelCoordinateX);
    coordinateWidget->layout()->addWidget(labelCoordinateY);
    coordinateWidget->layout()->setContentsMargins(0,0,0,0);
    coordinateWidget->layout()->setSpacing(3);
    labelCoordinateX->setFixedWidth(60);
    labelCoordinateY->setFixedWidth(60);

    connect(&fpsTimer, &QTimer::timeout, this, [&](){
        if(timerCnt ==0){
            labelFPS.setText("");
            return;
        }

        labelFPS.setText(QString::number(timerCnt) +" fps ");
        timerCnt=0;
    });
    connect(view, &GraphicsView::currentPos, this, [=](QPointF point) {
        const auto &image = view->getCurrentImage();
        if(image.isNull()) return;

        const auto rPos = QPoint(trunc(point.x()), trunc(point.y()));
        if(!image.rect().contains(rPos)) return;

        int r, g, b = 0;
        image.pixelColor(rPos.x(), rPos.y()).getRgb(&r, &g, &b);
        labelCoordinateX->setText(" X: " + QString::number(rPos.x()));
        labelCoordinateY->setText("Y: " + QString::number(rPos.y()) + " ");

        // auto corr = (int)((r + g + b) / 3) > 150 ? 0 : 255;
        QString style =  QString("QLineEdit#PixelColor{background-color : rgb(") + QString::number(r) + ", " + QString::number(g) + ", " + QString::number(b) + QString("); }");
        lineEditPixelColor->setStyleSheet(style);
        if(lineEditPixelColor->isHidden()) lineEditPixelColor->setHidden(false);

        QString color;
        if(image.depth() == 16){
            if(image.allGray()){
                const uint16_t *line = reinterpret_cast<const uint16_t *>(image.scanLine(rPos.y()));
                uint16_t pixelValue = line[rPos.x()];
                color = QString::number(pixelValue) +" (" + QString("0x%1").arg(pixelValue, 4, 16, QLatin1Char('0')).toUpper() + ")";
            }else{
                qDebug() << "16bit color image setting is not set yet";
            }
        }else{
            if(image.allGray()){
                color = QString::number(image.pixelColor(rPos.x(), rPos.y()).value());
            }else{
                color = "RGB[" + QString::number(r) + "," + QString::number(g) + "," + QString::number(b) + "] ";
            }
        }
        labelPixelColor->setText(color);
    });
    statusBar.addWidget(&labelFPS);
    statusBar.addPermanentWidget(pixelColorWidget);
    statusBar.addPermanentWidget(coordinateWidget);
    statusBar.addPermanentWidget(labelImageInformation);
}

void MQIT::GraphicsWidget::addWidget(QWidget *widget)
{
    const auto action = toolBar.actions().first();
    toolBar.insertWidget(action, widget);
}

void MQIT::GraphicsWidget::addAction(QAction *action)
{
    const auto cur = toolBar.actions().first();
    toolBar.insertAction(cur, action);
}

void MQIT::GraphicsWidget::removeAction(QAction *action)
{
    toolBar.removeAction(action);
}

void MQIT::GraphicsWidget::setToolBarEnable(bool on){
    emit actionToolBar->toggled(on);
}

void MQIT::GraphicsWidget::setStatusBarEnable(bool on)
{
    statusBar.setHidden(!on);
}

QList<QAction*> MQIT::GraphicsWidget::getToolBarItems()
{
    return toolBar.actions();
}

void MQIT::GraphicsWidget::clear() const {
    view->clear();
}

void MQIT::GraphicsWidget::reset() const {
    view->reset();
}

void MQIT::GraphicsWidget::setSizeGrip(const bool on)
{
    statusBar.setSizeGripEnabled(on);
}

void MQIT::GraphicsWidget::setLogo(const bool on) const {
    view->setLogo(on);
}

void MQIT::GraphicsWidget::setLogoImage(const QImage &logoImage) const {
    view->setLogoImage(logoImage);
}

// bool MQIT::GraphicsWidget::setCrosshairEnable(bool on)
// {
//     if(view->getCurrentImage().isNull()) return false;

//     view->setCrosshairMode(on);
//     return true;
// }

void MQIT::GraphicsWidget::setImage(const QImage &image){
    QMutexLocker locker(&mutex);

    if(image.isNull()){
        view->setImage(QImage());
        labelImageInformation->clear();
        lastImageInfoText.clear();
        view->setLogo(true);
        return;
    }

    ++timerCnt;
    QString colorFormat;
    switch(image.pixelFormat().colorModel()){
    case QPixelFormat::RGB: colorFormat="RGB"; break;
    case QPixelFormat::BGR: colorFormat="BGR"; break;
    case QPixelFormat::Indexed: colorFormat="Indexed"; break;
    case QPixelFormat::Grayscale: colorFormat="Grayscale"; break;
    case QPixelFormat::CMYK: colorFormat="CMYK"; break;
    case QPixelFormat::HSL: colorFormat="HSL"; break;
    case QPixelFormat::HSV: colorFormat="HSV"; break;
    case QPixelFormat::YUV: colorFormat="YUV"; break;
    case QPixelFormat::Alpha: colorFormat="Alpha"; break;
    default: colorFormat="Unknowned"; break; }

    if(image.format() == QImage::Format_Grayscale16 && bitShift != 0) view->setImage(image, bitShift);
    else view->setImage(image);

    const QString format = QString("%1-bit %2 (%3C), %4x%5")
                               .arg(image.depth())
                               .arg(colorFormat)
                               .arg(image.pixelFormat().channelCount())
                               .arg(image.width())
                               .arg(image.height()) + " ";
    if(lastImageInfoText != format){
        labelImageInformation->setText(format);
        lastImageInfoText = format;
    }

    view->setFit(view->isFit());
    view->setLogo(false);
}

void MQIT::GraphicsWidget::updateImage()
{
    setImage(view->getCurrentImage());
}

void MQIT::GraphicsWidget::addGraphicsItem(QGraphicsItem *item) const {
    view->addGraphicsItem(item);
}

void MQIT::GraphicsWidget::setFit(const bool on) const {
    view->setFit(on);
}

void MQIT::GraphicsWidget::setZoomPercent(qreal percent) const {
    const qreal clamped = qBound<qreal>(1.0, percent, 9999.9);
    if (view->isFit()) {
        view->setFit(false);
    }
    view->setRatio(static_cast<float>(clamped / 100.0));
}

void MQIT::GraphicsWidget::setFPSEnable(const bool on){
    if(on){
        fpsTimer.start(1000);
    }else{
        fpsTimer.stop();
    }
}

void MQIT::GraphicsWidget::setBitShift(const int val){
    bitShift = val;
    view->setImage(view->getCurrentImage(), val);
}

void MQIT::GraphicsWidget::setCrosshair(const bool on) const {
    view->setCrosshairEnable(on);
}

void MQIT::GraphicsWidget::setCrosshairOptions(const QColor color, const Qt::PenStyle style, const int width, const bool autoWidth) const {
    view->getCrosshairItem()->properties.color = color;
    view->getCrosshairItem()->properties.style = style;
    view->getCrosshairItem()->properties.width = width;
    view->getCrosshairItem()->properties.autoWidth = autoWidth;
}

bool MQIT::GraphicsWidget::isCrosshairEnabled() const {
    return view->getActionCrosshair()->isChecked();
}
