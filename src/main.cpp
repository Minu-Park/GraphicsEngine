#include "engine/GraphicsEngine.h"

#include <QApplication>
#include <QFile>
#include <QIcon>
#include <QMetaObject>
#include <QPointer>
#include <QTimer>
#include <QSurfaceFormat>
#include <QTextStream>
#include <QDockWidget>
#include <QVTKOpenGLNativeWidget.h>
#include <QMainWindow>
#include "CameraSystem.h"
#include "Utility/Qt/QCameraWidget.h"
#include "Utility/Qt/QtConverter.h"
/**
 * @brief 리소스에 포함된 전역 스타일시트를 읽어 애플리케이션 전체에 적용한다.
 *
 * @param app
 * 스타일시트를 적용할 Qt 애플리케이션 인스턴스다.
 */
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

/**
 * @brief Qt 애플리케이션을 시작하고 `GraphicsEngine` 단독 위젯을 실행한다.
 *
 * @param argc
 * 명령행 인자 개수다.
 *
 * @param argv
 * 명령행 인자 문자열 배열이다.
 *
 * @return
 * Qt 이벤트 루프 종료 코드를 반환한다.
 */
int main(int argc, char* argv[])
{
    QSurfaceFormat::setDefaultFormat(QVTKOpenGLNativeWidget::defaultFormat());

    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("GraphicsEngine"));
    app.setWindowIcon(QIcon(QStringLiteral(":/Resources/Icon.png")));
    applyApplicationStyleSheet(app);

    CameraSystem sys;
    sys.updateCameraList();
    auto* cam = sys.addCamera();

    QMainWindow main;
    auto* widget = new GraphicsEngine(&main);
    widget->resize(1440, 900);
    widget->setWindowTitle(QStringLiteral("GraphicsEngine"));
    main.setCentralWidget(widget);

    // The dock owns camera controls only. All display state still flows through
    // the central GraphicsEngine widget.
    auto* dock = new QDockWidget(QStringLiteral("Camera"), &main);
    auto* cameraWidget = new QCameraWidget(dock, cam);
    dock->setWidget(cameraWidget);
    main.addDockWidget(Qt::RightDockWidgetArea, dock);

    QPointer<GraphicsEngine> engineGuard(widget);
    const auto grabCallbackId = cam->registerGrabCallback([engineGuard, cam](const CPylonImage& pylonImage, size_t frameCnt) {
        const QImage image = convertPylonImageToQImage(pylonImage);
        if (engineGuard && !image.isNull())
        {
            // Camera callbacks are not guaranteed to run on the GUI thread.
            QMetaObject::invokeMethod(engineGuard, [engineGuard, image]() {
                if (!engineGuard)
                {
                    return;
                }

                engineGuard->setImage(image);
            }, Qt::QueuedConnection);
        }

        cam->ready();
    });

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() {
        cam->deregisterGrabCallback(grabCallbackId);
        cam->stop();
    });


    main.show();

    return app.exec();
}
