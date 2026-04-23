#include "engine/GraphicsEngine.h"
#include "engine/adapters/Basler/Blaze/BlazeAdapter.h"

#include <QApplication>
#include <QDockWidget>
#include <QFile>
#include <QIcon>
#include <QMetaObject>
#include <QPointer>
#include <QSurfaceFormat>
#include <QTextStream>
#include <QVTKOpenGLNativeWidget.h>
#include <QMainWindow>

#include <atomic>
#include <cstdint>
#include <utility>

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
    QFile file(QStringLiteral(":/Resources/Style.qss")); // 스타일시트 파일 열기
    if (!file.open(QFile::ReadOnly | QFile::Text)) // 파일 열기 실패 시 리턴
    {
        return;
    }

    QTextStream stream(&file); // 파일 스트림 생성
    app.setStyleSheet(stream.readAll()); // 스타일시트 읽어 애플리케이션에 적용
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

    QSurfaceFormat::setDefaultFormat(QVTKOpenGLNativeWidget::defaultFormat()); // 기본 서피스 포맷 설정

    QApplication app(argc, argv); // QApplication 인스턴스 생성
    app.setApplicationName(QStringLiteral("GraphicsEngine")); // 애플리케이션 이름 설정
    app.setWindowIcon(QIcon(QStringLiteral(":/Resources/Icon.png"))); // 애플리케이션 아이콘 설정
    applyApplicationStyleSheet(app); // 스타일시트 적용

    CameraSystem sys; // CameraSystem 인스턴스 생성
    sys.updateCameraList(); // 카메라 목록 업데이트
    auto* cam = sys.addCamera(); // 카메라 추가

    QMainWindow main; // QMainWindow 인스턴스 생성
    auto* widget = new GraphicsEngine(&main); // GraphicsEngine 위젯 생성
    widget->resize(1600, 900); // 위젯 크기 설정
    widget->setWindowTitle(QStringLiteral("GraphicsEngine")); // 위젯 제목 설정
    main.setCentralWidget(widget); // 중앙 위젯으로 설정

    // The dock owns camera controls only. All display state still flows through
    // the central GraphicsEngine widget.
    auto* dock = new QDockWidget(QStringLiteral("Camera"), &main); // QDockWidget 인스턴스 생성
    auto* cameraWidget = new QCameraWidget(dock, cam); // QCameraWidget 인스턴스 생성
    dock->setWidget(cameraWidget); // 도크 위젯으로 설정
    main.addDockWidget(Qt::RightDockWidgetArea, dock); // 오른쪽 도킹 영역에 추가

    QPointer<GraphicsEngine> engineGuard(widget); // GraphicsEngine 위젯 가드 설정
    std::atomic<std::uint8_t> sceneContentHint{static_cast<std::uint8_t>(GraphicsSceneContent::All)};
    QObject::connect(widget, &GraphicsEngine::displayModeChanged, widget, [&sceneContentHint, widget]()
    {
        sceneContentHint.store(static_cast<std::uint8_t>(widget->preferredSceneContent()), std::memory_order_relaxed);
    });
    const auto grabCallbackId = cam->registerGrabCallback([engineGuard, cam](const CPylonImage& pylonImage, size_t frameCnt) { // 캡처 콜백 등록
        const QImage image = convertPylonImageToQImage(pylonImage); // Pylon 이미지를 QImage로 변환
        if (engineGuard && !image.isNull()) // 이미지가 유효한 경우
        {
            // Camera callbacks are not guaranteed to run on the GUI thread.
            QMetaObject::invokeMethod(engineGuard, [engineGuard, cam, image]() { // GUI 스레드에서 실행
                if (!engineGuard)
                {
                    cam->ready();
                    return;
                }

                engineGuard->setImage(image); // 이미지 설정
                cam->ready(); // GUI 적용 완료 후 다음 프레임 허용
            }, Qt::QueuedConnection);
            return;
        }

        cam->ready(); // 카메라 준비 상태로 설정
    });
    const auto grab3DCallbackId = cam->registerGrab3DCallback([engineGuard, cam, &sceneContentHint](const Pylon::CPylonDataContainer& container, size_t frameCnt) {
        BlazeAdapter::Options blazeViewOptions(false, false, true);
        blazeViewOptions.content = static_cast<GraphicsSceneContent>(sceneContentHint.load(std::memory_order_relaxed));
        auto payload = BlazeAdapter::toScenePayload(container, frameCnt, blazeViewOptions);
        if (engineGuard && payload.has_value())
        {
            QMetaObject::invokeMethod(engineGuard, [engineGuard, cam, &sceneContentHint, payload = std::move(*payload)]() mutable {
                if (!engineGuard)
                {
                    cam->ready();
                    return;
                }

                engineGuard->setSceneData(std::move(payload));
                sceneContentHint.store(static_cast<std::uint8_t>(engineGuard->preferredSceneContent()), std::memory_order_relaxed);
                cam->ready();
            }, Qt::QueuedConnection);
            return;
        }

        cam->ready();
    });

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() { // 애플리케이션 종료 시 처리
        cam->deregisterGrabCallback(grabCallbackId); // 캡처 콜백 해제
        cam->deregisterGrab3DCallback(grab3DCallbackId);
        cam->stop(); // 카메라 중지
    });

    main.show(); // 메인 윈도우 표시

    return app.exec(); // 애플리케이션 이벤트 루프 실행
}
