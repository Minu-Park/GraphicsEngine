#include "engine/GraphicsEngine.h"
#include "engine/adapters/Basler/Blaze/BlazeScene3DAdapter.h"
#if defined(GRAPHICSENGINE_HAS_GOPXL)
#include "gocator/Gocator.h"
#include "gocator/QGocatorWidget.h"
#include "engine/adapters/LMI/Gocator/GocatorDataSetScene3DAdapter.h"
#endif

#include <QApplication>
#include <QCheckBox>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDebug>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QSurfaceFormat>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>
#include <QVTKOpenGLNativeWidget.h>

#include <memory>
#include <utility>

#include "CameraSystem.h"
#include "Utility/Qt/QCameraWidget.h"
#include "Utility/Qt/QtConverter.h"

static void applyApplicationStyleSheet(QApplication& app)
{
    QFile file(QStringLiteral(":/Resources/Style.qss"));
    if (!file.open(QFile::ReadOnly | QFile::Text))
    {
        return;
    }

    QTextStream stream(&file);
    app.setStyleSheet(stream.readAll());
}

int main(int argc, char* argv[])
{
    QSurfaceFormat surfaceFormat = QVTKOpenGLNativeWidget::defaultFormat();
    surfaceFormat.setSamples(0);
    surfaceFormat.setSwapInterval(0);
    QSurfaceFormat::setDefaultFormat(surfaceFormat);

    QApplication app(argc, argv);
    app.setWindowIcon(QIcon(QStringLiteral(":/Resources/Icon.png")));
    applyApplicationStyleSheet(app);

    QCommandLineParser parser;
    parser.addHelpOption();
    const QCommandLineOption gocatorOption(QStringList{QStringLiteral("gocator")},
                                           QStringLiteral("Use LMI Gocator/GoPxL live source."));
    const QCommandLineOption gocatorIpOption(QStringList{QStringLiteral("gocator-ip")},
                                             QStringLiteral("Gocator IPv4 address. Empty value uses discovery."),
                                             QStringLiteral("ip"));
    const QCommandLineOption gocatorProfileOutputOption(
        QStringList{QStringLiteral("gocator-profile-output")},
        QStringLiteral("Use profile scan mode before streaming. Default is surface scan mode."));
    const QCommandLineOption gocatorScanLengthOption(QStringList{QStringLiteral("gocator-scan-mm")},
                                                     QStringLiteral("Gocator scan length in millimeters."),
                                                     QStringLiteral("mm"),
                                                     QStringLiteral("20"));
    parser.addOption(gocatorOption);
    parser.addOption(gocatorIpOption);
    parser.addOption(gocatorProfileOutputOption);
    parser.addOption(gocatorScanLengthOption);
    parser.process(app);

    QMainWindow main;
    auto* widget = new GraphicsEngine(&main);
    widget->resize(1600, 900);
    main.setCentralWidget(widget);
    main.setWindowTitle(" ");

    std::unique_ptr<CameraSystem> cameraSystem;
#if defined(GRAPHICSENGINE_HAS_GOPXL)
    std::unique_ptr<Gocator> gocator;
#endif

#if defined(GRAPHICSENGINE_HAS_GOPXL)
    gocator = std::make_unique<Gocator>();
    auto* gocatorDock = new QDockWidget(QStringLiteral("Gocator"), &main);
    auto* gocatorWidget = new QGocatorWidget(gocatorDock, gocator.get());

    gocatorWidget->setIpAddress(parser.value(gocatorIpOption));
    gocatorWidget->setScanLengthMm(parser.value(gocatorScanLengthOption).toDouble());
    gocatorWidget->setScanMode(parser.isSet(gocatorProfileOutputOption) ? Gocator::ScanMode::ProfileMode : Gocator::ScanMode::SurfaceMode);

    gocatorDock->setWidget(gocatorWidget);
    main.addDockWidget(Qt::RightDockWidgetArea, gocatorDock);

    const auto gocatorGrabId = gocator->registerGrabCallback([widget](const GoPxLSdk::GoDataSet& dataSet, size_t) {
        GocatorDataSetScene3DAdapter adapter;
        GraphicsScene3DRequest request;
        request.content = GraphicsScene3DContent::RangeFrame;
        request.includeRangeAuxiliaryChannels = true;
        request.includePointCloudColors = true;
        request.retainSurfaceMesh = false;

        auto scene = adapter.convert(dataSet, request);
        if (scene.has_value())
        {
            QPointer<GraphicsEngine> target(widget);
            QMetaObject::invokeMethod(target.data(),
                                      [target, scene = std::move(*scene)]() mutable {
                                          if (!target.isNull())
                                          {
                                              target->setScene3D(std::move(scene));
                                          }
                                      },
                                      Qt::QueuedConnection);
        }
    });

    if (parser.isSet(gocatorOption))
    {
        QTimer::singleShot(0, &main, [gocator = gocator.get(), gocatorWidget]() {
            if (gocator->open(gocatorWidget->ipAddress().toStdString()))
            {
                gocator->configure(gocatorWidget->scanLengthMm(),
                                   gocatorWidget->scanMode(),
                                   gocatorWidget->intensityEnabled(),
                                   gocatorWidget->uniformSpacingEnabled(),
                                   gocatorWidget->exposureUs());
                gocator->grab();
            }
        });
    }

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [gocator = gocator.get(), gocatorWidget, gocatorGrabId]() {
        gocatorWidget->prepareForShutdown();
        gocator->deregisterGrabCallback(gocatorGrabId);
        gocator->close();
    });
#else
    if (parser.isSet(gocatorOption))
    {
        parser.showHelp(1);
    }
#endif

    cameraSystem = std::make_unique<CameraSystem>();
    auto* cam = cameraSystem->addCamera();

    auto* cameraDock = new QDockWidget(QStringLiteral("Camera"), &main);
    auto* cameraWidget = new QCameraWidget(cameraDock, cam);
    cameraDock->setWidget(cameraWidget);
    main.addDockWidget(Qt::RightDockWidgetArea, cameraDock);

    const auto grabCallbackId = cam->registerGrabCallback([widget, cam](const CPylonImage& pylonImage, size_t) {
        const QImage image = convertPylonImageToQImage(pylonImage);
        if (!image.isNull())
        {
            widget->setImage(image);
        }

        cam->ready();
    });

    const BlazeScene3DAdapter scene3DAdapter;
    const auto grab3DCallbackId = cam->registerGrab3DCallback(
        [widget, cam, scene3DAdapter](const Pylon::CPylonDataContainer& container, size_t) {
            const GraphicsScene3DRequest request = widget->scene3DRequest();
            auto scene = scene3DAdapter.convert(container, request);
            if (scene.has_value())
            {
                widget->setScene3D(std::move(*scene));
            }
            cam->ready();
        });

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [cameraWidget, cam, grabCallbackId, grab3DCallbackId]() {
        cameraWidget->prepareForShutdown();
        cam->deregisterGrabCallback(grabCallbackId);
        cam->deregisterGrab3DCallback(grab3DCallbackId);
        cam->stop();
    });

    main.show();

    return app.exec();
}
