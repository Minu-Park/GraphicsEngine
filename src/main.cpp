#include "engine/GraphicsEngine.h"
#include "engine/adapters/Basler/Blaze/BlazeScene3DAdapter.h"

#include <QApplication>
#include <QDockWidget>
#include <QFile>
#include <QIcon>
#include <QMainWindow>
#include <QSurfaceFormat>
#include <QTextStream>
#include <QVTKOpenGLNativeWidget.h>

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
    app.setApplicationName(QStringLiteral("GraphicsEngine"));
    app.setWindowIcon(QIcon(QStringLiteral(":/Resources/Icon.png")));
    applyApplicationStyleSheet(app);

    CameraSystem sys;
    sys.updateCameraList();
    auto* cam = sys.addCamera();

    QMainWindow main;
    auto* widget = new GraphicsEngine(&main);
    widget->resize(1600, 900);
    widget->setWindowTitle(QStringLiteral("GraphicsEngine"));
    main.setCentralWidget(widget);

    auto* dock = new QDockWidget(QStringLiteral("Camera"), &main);
    auto* cameraWidget = new QCameraWidget(dock, cam);
    dock->setWidget(cameraWidget);
    main.addDockWidget(Qt::RightDockWidgetArea, dock);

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

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() {
        cam->deregisterGrabCallback(grabCallbackId);
        cam->deregisterGrab3DCallback(grab3DCallbackId);
        cam->stop();
    });

    main.show();

    return app.exec();
}
