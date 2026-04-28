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
#include <QTimer>
#include <QVTKOpenGLNativeWidget.h>
#include <QMainWindow>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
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

struct BlazePipelineProfile
{
    std::atomic<std::uint64_t> frames{0};
    std::atomic<std::uint64_t> adapterMicros{0};
    std::atomic<std::uint64_t> queueMicros{0};
    std::atomic<std::uint64_t> applyMicros{0};

    void addSample(const std::uint64_t adapterUs,
                   const std::uint64_t queueUs,
                   const std::uint64_t applyUs) noexcept
    {
        adapterMicros.fetch_add(adapterUs, std::memory_order_relaxed);
        queueMicros.fetch_add(queueUs, std::memory_order_relaxed);
        applyMicros.fetch_add(applyUs, std::memory_order_relaxed);
        frames.fetch_add(1, std::memory_order_relaxed);
    }
};

struct PendingBlazeScene
{
    GraphicsScenePayload payload;
    std::size_t frameIndex = 0;
    std::size_t pointCount = 0;
    std::chrono::steady_clock::time_point adapterStart;
    std::chrono::steady_clock::time_point adapterEnd;
};

class LatestBlazeSceneDispatcher final : public QObject
{
public:
    LatestBlazeSceneDispatcher(GraphicsEngine* engine,
                               std::atomic<std::uint8_t>& sceneContentHint,
                               std::atomic<std::uint8_t>& displayModeHint,
                               const bool profilingEnabled,
                               BlazePipelineProfile& profile,
                               QObject* parent = nullptr)
        : QObject(parent)
        , m_engine(engine)
        , m_sceneContentHint(sceneContentHint)
        , m_displayModeHint(displayModeHint)
        , m_profilingEnabled(profilingEnabled)
        , m_profile(profile)
    {
    }

    void submit(PendingBlazeScene&& scene)
    {
        bool shouldQueue = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_pendingScene = std::move(scene);
            if (!m_applyQueued)
            {
                m_applyQueued = true;
                shouldQueue = true;
            }
        }

        if (shouldQueue)
        {
            QMetaObject::invokeMethod(this, [this]()
            {
                applyLatest();
            }, Qt::QueuedConnection);
        }
    }

private:
    void applyLatest()
    {
        std::optional<PendingBlazeScene> scene;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            scene = std::move(m_pendingScene);
            m_pendingScene.reset();
            m_applyQueued = false;
        }

        if (!scene.has_value() || m_engine.isNull())
        {
            return;
        }

        const auto applyStart = m_profilingEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        m_engine->setSceneData(std::move(scene->payload));
        m_sceneContentHint.store(static_cast<std::uint8_t>(m_engine->preferredSceneContent()), std::memory_order_relaxed);
        m_displayModeHint.store(static_cast<std::uint8_t>(m_engine->displayMode()), std::memory_order_relaxed);
        const auto applyEnd = m_profilingEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};

        if (m_profilingEnabled)
        {
            const auto adapterUs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(scene->adapterEnd - scene->adapterStart).count());
            const auto queueUs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(applyStart - scene->adapterEnd).count());
            const auto applyUs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(applyEnd - applyStart).count());
            m_profile.addSample(adapterUs, queueUs, applyUs);

            const std::uint64_t frames = m_profile.frames.load(std::memory_order_relaxed);
            if ((frames % 30U) == 0U)
            {
                const double avgAdapterMs = static_cast<double>(m_profile.adapterMicros.load(std::memory_order_relaxed)) / 1000.0 / static_cast<double>(frames);
                const double avgQueueMs = static_cast<double>(m_profile.queueMicros.load(std::memory_order_relaxed)) / 1000.0 / static_cast<double>(frames);
                const double avgApplyMs = static_cast<double>(m_profile.applyMicros.load(std::memory_order_relaxed)) / 1000.0 / static_cast<double>(frames);
                CameraSystem::syslog("[BlazeProfile] frames=" + std::to_string(frames)
                                     + " lastFrame=" + std::to_string(scene->frameIndex)
                                     + " points=" + std::to_string(scene->pointCount)
                                     + " avgAdapterMs=" + std::to_string(avgAdapterMs)
                                     + " avgQueueMs=" + std::to_string(avgQueueMs)
                                     + " avgApplyMs=" + std::to_string(avgApplyMs));
            }
        }

        bool shouldQueue = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_pendingScene.has_value() && !m_applyQueued)
            {
                m_applyQueued = true;
                shouldQueue = true;
            }
        }

        if (shouldQueue)
        {
            QTimer::singleShot(0, this, [this]()
            {
                applyLatest();
            });
        }
    }

private:
    QPointer<GraphicsEngine> m_engine;
    std::atomic<std::uint8_t>& m_sceneContentHint;
    std::atomic<std::uint8_t>& m_displayModeHint;
    bool m_profilingEnabled = false;
    BlazePipelineProfile& m_profile;
    std::mutex m_mutex;
    std::optional<PendingBlazeScene> m_pendingScene;
    bool m_applyQueued = false;
};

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

    QSurfaceFormat surfaceFormat = QVTKOpenGLNativeWidget::defaultFormat();
    surfaceFormat.setSamples(0);
    surfaceFormat.setSwapInterval(0);
    QSurfaceFormat::setDefaultFormat(surfaceFormat); // 기본 서피스 포맷 설정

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
    std::atomic<std::uint8_t> sceneContentHint{static_cast<std::uint8_t>(widget->preferredSceneContent())};
    std::atomic<std::uint8_t> displayModeHint{static_cast<std::uint8_t>(widget->displayMode())};
    BlazeAdapter blazeAdapter;
    const bool blazeProfilingEnabled = qEnvironmentVariableIsSet("GRAPHICSENGINE_BLAZE_PROFILE");
    BlazePipelineProfile blazeProfile;
    auto* blazeSceneDispatcher = new LatestBlazeSceneDispatcher(widget,
                                                                sceneContentHint,
                                                                displayModeHint,
                                                                blazeProfilingEnabled,
                                                                blazeProfile,
                                                                widget);
    QPointer<LatestBlazeSceneDispatcher> blazeSceneDispatcherGuard(blazeSceneDispatcher);
    QObject::connect(widget, &GraphicsEngine::displayModeChanged, widget, [&sceneContentHint, &displayModeHint, widget]()
    {
        sceneContentHint.store(static_cast<std::uint8_t>(widget->preferredSceneContent()), std::memory_order_relaxed);
        displayModeHint.store(static_cast<std::uint8_t>(widget->displayMode()), std::memory_order_relaxed);
    });
    const auto grabCallbackId = cam->registerGrabCallback([engineGuard, cam, &sceneContentHint](const CPylonImage& pylonImage, size_t frameCnt) { // 캡처 콜백 등록
        if (!hasSceneContent(static_cast<GraphicsSceneContent>(sceneContentHint.load(std::memory_order_relaxed)), GraphicsSceneContent::Image))
        {
            cam->ready();
            return;
        }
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
    const auto grab3DCallbackId = cam->registerGrab3DCallback([engineGuard, blazeSceneDispatcherGuard, cam, &sceneContentHint, &displayModeHint, &blazeAdapter, blazeProfilingEnabled](const Pylon::CPylonDataContainer& container, size_t frameCnt) {
        const auto adapterStart = blazeProfilingEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        BlazeAdapter::Options blazeViewOptions(false, false, true);
        blazeViewOptions.content = static_cast<GraphicsSceneContent>(sceneContentHint.load(std::memory_order_relaxed));
        blazeViewOptions.includeRangeAuxiliaryChannels =
            static_cast<GraphicsDisplayMode>(displayModeHint.load(std::memory_order_relaxed)) == GraphicsDisplayMode::Range2D;
        auto payload = blazeAdapter.convertScenePayload(container, frameCnt, blazeViewOptions);
        const auto adapterEnd = blazeProfilingEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        if (engineGuard && blazeSceneDispatcherGuard && payload.has_value())
        {
            PendingBlazeScene scene;
            scene.payload = std::move(*payload);
            scene.frameIndex = frameCnt;
            if (scene.payload.pointCloud.has_value())
            {
                scene.pointCount = scene.payload.pointCloud->xyz.size() / 3U;
            }
            scene.adapterStart = adapterStart;
            scene.adapterEnd = adapterEnd;
            blazeSceneDispatcherGuard->submit(std::move(scene));
            cam->ready();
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
