#pragma once

/**
 * @file GraphicsEngine.h
 * @brief Public QWidget API for multimodal 2D/3D visualization.
 *
 * Stores external input as scene state and routes Image2D/Range2D to the 2D
 * backend, while Surface3D/PointCloud3D go to the VTK backend.
 */

#include "GraphicsPresentation.h"
#include "GraphicsSceneTypes.h"
#include "engine/analysis/AnalysisResultStore.h"
#include "engine/analysis/AnalysisSourceResolver.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/MeasurementSnapshot.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <QThreadPool>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <unordered_map>

class QAction;
class QEvent;
class QStackedLayout;
class QSplitter;
class QVBoxLayout;
class GraphicsEngineChrome;
class AnalysisPanelManager;
class GraphicsSettingsPanel;
class MultiSourceImageBackend;
class PlotViewWidget;
class VtkViewBackend;
struct GraphicsPresentationWaiter;

/**
 * @brief 멀티모달 2D/3D 시각화를 담당하는 상위 엔진 위젯이다.
 *
 * @details
 * 경량 이미지 뷰 backend와 VTK 3D backend를 같은 상위 chrome 아래에 묶고,
 * 외부에는 sensor-neutral public API만 노출한다.
 */
class GraphicsEngine final : public QWidget
{
    Q_OBJECT

public:
    using Image = GraphicsImage;

    /**
     * @brief QVTK OpenGL 기본 surface format을 프로세스 최초 한 번 설치한다.
     *
     * @details
     * 호스트 애플리케이션은 표시되는 최상위 창을 만들기 전에 이 함수를 호출할 수 있다.
     * 직접 GraphicsEngine만 생성하는 사용 경로에서는 생성자 내부 기본 경로가 동일 설치를 수행한다.
     */
    static void installDefaultSurfaceFormat();

    /**
     * @brief GraphicsEngine 인스턴스를 생성하고 기본 2D backend를 구성한다.
     *
     * @param parent
     * Qt 부모 위젯이다. null이면 독립 위젯으로 생성된다.
     */
    explicit GraphicsEngine(QWidget* parent = nullptr);
    /**
     * @brief Shuts down presentation ingress and waits for worker calls in flight.
     *
     * Worker-thread calls to the presentation ingress API (`submitPresentation()`,
     * `setFrame()`, `clearData()`,
     * `beginPresentationShutdown()`, `enqueuePresentationClear()`,
     * `presentationStats()`, and `resetPresentationStats()`) that entered before
     * destruction return safely; blocked Strict and Ordered producers are
     * released and return `false`. Calls that start after destruction begins
     * are rejected.
     *
     * @note The wait is bounded: after shutdown no worker call depends on the
     *       GUI event loop. The owner must still stop using the engine pointer
     *       before destruction completes, for example by shutting down its
     *       sink first; a call that starts after the object is gone is a
     *       caller lifetime error.
     */
    ~GraphicsEngine() override;

    /**
     * Shows only the active 2D/3D viewport while retaining the engine object
     * and its backend-owned interaction state.
     */
    void setViewportOnly(bool enabled);
    [[nodiscard]] bool isViewportOnly() const noexcept;

    void loadFile(const QString& filePath);

    /**
     * @brief Replaces the complete authoritative payload for the current frame.
     * @note A GUI-thread call applies directly. A worker-thread call is routed
     *       through `submitPresentation(..., Strict)`: it waits for
     *       presentation, is released by shutdown, and follows ingress policy,
     *       including hidden-view skipping. Live producers should call
     *       submitPresentation() and choose a policy explicitly.
     */
    void setFrame(const GraphicsFrame& frame);
    void setFrame(GraphicsFrame&& frame);
    [[nodiscard]] const GraphicsFrame& currentFrame() const noexcept;
    /** Selects a resource by its stable frame-local identifier. */
    bool setActiveFrameResource(const QString& resourceId);
    [[nodiscard]] QString activeFrameResource() const;
    /** Replaces the fixed source registry used by source-aware presentation ingress. */
    bool setSources(std::vector<GraphicsSourceDescriptor> sources);
    /**
     * Adds one named image-only frame to the multi-source GUI prototype.
     *
     * @return `true` when the frame contains exactly one valid image.
     * @note GUI-thread preview API only; live producers continue to use bounded
     *       presentation ingress until the source-aware contract is complete.
     */
    bool setPreviewSourceFrame(const QString& sourceId,
                               const QString& sourceTitle,
                               const GraphicsFrame& frame);

    /**
     * Submits a sensor-neutral live frame through the engine-owned ingress.
     * Ordered preserves every frame in a bounded FIFO and applies backpressure;
     * LatestOnly coalesces live input; Strict waits for paint/render completion
     * only for non-GUI callers. GUI-thread Strict applies directly so it does
     * not block its own event loop.
     */
    /**
     * @note LatestOnly keeps one pending frame per source and presents
     *       sources in the order they became pending, so a fast source cannot
     *       starve another. A GUI-thread Ordered call first applies frames
     *       already queued by workers, preserving FIFO order.
     */
    bool submitPresentation(
        GraphicsPresentationFrame&& frame,
        GraphicsPresentationPolicy policy = GraphicsPresentationPolicy::Ordered);
    /** Stops new submissions and releases workers waiting for presentation. */
    void beginPresentationShutdown();
    /** Cancels pending ingress, then clears the visible scene. */
    void enqueuePresentationClear();
    [[nodiscard]] GraphicsPresentationStats presentationStats() const;
    void resetPresentationStats();

    /**
     * Completes after the active 2D paint or 3D VTK render for the current
     * presentation has returned. The callback is delivered on the GUI thread.
     */
    void whenPresentationFinished(std::function<void()> completion);
    void setSurfaceRenderOptions(const SurfaceRenderOptions& options);
    [[nodiscard]] const SurfaceRenderOptions& surfaceRenderOptions() const noexcept;
    void setPointCloudRenderOptions(const PointCloudRenderOptions& options);
    [[nodiscard]] const PointCloudRenderOptions& pointCloudRenderOptions() const noexcept;
    void setRangeDisplayOptions(const RangeImageDisplayOptions& options);
    [[nodiscard]] const RangeImageDisplayOptions& rangeDisplayOptions() const noexcept;

    /**
     * @brief 현재 표시 모드를 변경한다.
     *
     * @param mode
     * GraphicsDisplayMode enum 값이다.
     */
    void setDisplayMode(GraphicsDisplayMode mode);

    /**
     * @brief RangeFrame에서 어떤 채널을 표시할지 변경한다.
     *
     * @param channel
     * Range, Intensity, Confidence 중 하나다.
     */
    void setActiveChannel(RangeFrameChannel channel);
    void setColorView(ImageColorView view);

    /**
     * @brief 표시 옵션을 변경한다.
     *
     * @param options
     * fit 및 Global Rainbow range 동작을 포함하는 경량 표시 옵션 집합이다.
     */
    void setDisplayOptions(const GraphicsDisplayOptions& options);

    /**
     * @brief Removes all scene data.
     * @note A GUI-thread call clears immediately. A worker-thread call is
     *       routed to enqueuePresentationClear() and returns once the clear is
     *       scheduled; it no longer blocks on the GUI thread.
     */
    void clearData();

    /**
     * @brief 현재 활성 backend의 카메라 또는 뷰 상태를 초기화한다.
     */
    void resetView();

    /**
     * @brief 현재 표시 모드를 반환한다.
     *
     * @return
     * GraphicsEngine의 활성 표시 모드다.
     */
    [[nodiscard]] GraphicsDisplayMode displayMode() const noexcept;

    /**
     * @brief 현재 활성 채널을 반환한다.
     *
     * @return
     * RangeFrame 표시 시 사용하는 채널이다.
     */
    [[nodiscard]] RangeFrameChannel activeChannel() const noexcept;

signals:
    void displayModeChanged(GraphicsDisplayMode mode);
    void longTaskStarted(const QString& text);
    void longTaskFinished();

protected:
    bool event(QEvent* event) override;

private:
    friend class GraphicsEngineFrameRoutingTests;

    /** One derived point-cloud build: the shared source grid and its generation. */
    struct DerivedPointCloudRequest
    {
        std::shared_ptr<const RangeFrame> source;
        std::uint64_t generation = 0;
    };

    /** Output of a derived point-cloud build, produced on a worker thread. */
    struct DerivedPointCloudResult
    {
        PointCloudData cloud;
        std::vector<std::size_t> rowPointStarts;
        std::shared_ptr<const RangeFrame> source;
        std::uint64_t generation = 0;
    };

    /**
     * @brief UI palette와 background를 성능 우선 2D 뷰에 맞게 흰색으로 고정한다.
     *
     * @details
     * 시스템 다크모드 여부와 무관하게 2D 작업 화면은 흰색 배경을 유지한다.
     */
    void applyLightSurfacePolicy();
    void applyFrame(GraphicsFrame&& frame);
    /**
     * @brief Schedules the derived point cloud for the active RangeFrame.
     * @return False when the active scene cannot derive a point cloud.
     * @note The build runs off the GUI thread; the result is applied later by
     *       handlePointCloudBuildFinished() only if it is still current.
     */
    bool applyPointCloudFromRangeFrame();
    void startPointCloudBuild(DerivedPointCloudRequest request);
    void handlePointCloudBuildFinished();
    /** Drops the pending build and makes any running build stale. */
    void cancelPointCloudBuild();
    [[nodiscard]] bool pointCloudBuildInFlight() const;
    /** Hands parked completions to the current backend once no build is in flight. */
    void releasePointCloudBuildCompletions();
    void presentSurfaceFromRangeFrame(const RangeFrame& frame, bool notifyTask = true);
    void presentPointCloud(const PointCloudData& cloud, bool notifyTask = true);
    void presentPointCloud(PointCloudData&& cloud, bool notifyTask = true);
    void presentSurfaceMesh(const SurfaceMeshData& mesh, bool notifyTask = true);
    void presentSurfaceMesh(SurfaceMeshData&& mesh, bool notifyTask = true);
    /** Starts an explicit presentation task; geometry-file loads use their own token. */
    void beginVtkRenderTask(const QString& text);
    void beginLongTask(const QString& text);
    void endLongTask();
    void applyPresentation(
        GraphicsPresentationFrame&& frame,
        const std::shared_ptr<GraphicsPresentationWaiter>& waiter = nullptr);
    /**
     * @brief Applies one admitted frame on the GUI thread.
     * @return `true` when the payload was applied to the visible view, which
     *         arms render completion; `false` for a hidden target or a
     *         rejected payload (counted as `skipped`).
     */
    bool applyPresentationPayload(GraphicsPresentationFrame&& frame);
    /** Drops every pending Ordered and LatestOnly frame and counts it as `cancelled`. */
    void cancelPendingPresentationsLocked();
    /**
     * @brief Registers a worker-thread ingress call so destruction waits for it.
     * @return `true` for GUI-thread calls (not counted) and for admitted worker
     *         calls; `false` once destruction has begun.
     * @note Each `true` result is paired with exitIngressCall(). GUI-thread
     *       calls are not counted, so an engine destroyed from its own
     *       callback cannot wait for itself.
     */
    [[nodiscard]] bool enterIngressCall(bool workerCall) const;
    /** @brief Releases one worker-thread ingress call registered by enterIngressCall(). */
    void exitIngressCall(bool workerCall) const;
    bool setDisplayModeInternal(GraphicsDisplayMode mode, bool rememberPreference);
    void updatePresentationQueueStatsLocked();

    /**
     * @brief Pushes the current scene into the visible backend and refreshes chrome.
     * @note Live frames call payload application only; chrome rebuild is reserved
     *       for mode, availability, and layout changes.
     */
    void refreshVisibleBackend();
    /** @brief Pushes the current scene payload into the visible backend. */
    void applyVisibleBackendPayload();
    /** @brief Rebuilds mode actions, toolbar, status, and viewport-only visibility. */
    void refreshPresentationChrome();
    void applyViewportOnlyVisibility();

    /**
     * @brief Rebuilds the toolbar for the current scene and display mode.
     */
    void rebuildToolBar();

    /**
     * @brief Synchronizes mode and Save action availability with current scene data.
     * @note Save becomes enabled as soon as a saveable 2D or 3D resource is
     *       accepted, before deferred presentation finishes.
     */
    void updateModeActions();
    void setSettingsPanelVisible(bool visible);
    void applySettingsPanelVisibility();

    /**
     * @brief 현재 backend 상태를 공용 statusbar에 반영한다.
     */
    void refreshStatusBar();

    /**
     * @brief 현재 표시 모드에 실제로 표시 가능한 payload가 있는지 확인한다.
     */
    [[nodiscard]] bool currentDisplayHasPayload() const noexcept;
    /**
     * @brief Returns whether the current scene/frame owns a valid image.
     */
    [[nodiscard]] bool hasImageDisplayResource() const noexcept;
    [[nodiscard]] bool hasThreeDimensionalPayload() const noexcept;
    [[nodiscard]] bool hasPointCloudData() const noexcept;
    [[nodiscard]] bool hasSurfaceMeshPayload() const noexcept;
    [[nodiscard]] bool sceneSupportsDisplayMode(GraphicsDisplayMode mode) const noexcept;
    void applyDisplayModeFallback();

    /**
     * @brief 새 payload가 view API에 들어왔음을 FPS 샘플 윈도우에 기록한다.
     *
     * @details
     * 현재 FPS는 실제 render callback이 아니라 image/range/point cloud 같은
     * 새 입력 데이터가 view API에 유입된 시점을 기준으로 최근 1초 창에서 계산한다.
     */
    void noteViewInput(const QString& sourceId = QString());

    /**
     * @brief 최근 1초 입력 cadence를 사람이 읽는 FPS 문자열로 변환한다.
     */
    [[nodiscard]] QString fpsText();

    /**
     * @brief placeholder를 제외한 statusbar summary를 반환한다.
     */
    [[nodiscard]] QString statusSummaryText() const;
    [[nodiscard]] QString colorViewText() const;

    /**
     * @brief 현재 2D 화면에서만 zoom 상태 문구를 반환한다.
     */
    [[nodiscard]] QString zoomStatusText() const;

    /**
     * @brief 상단 command bar의 현재 컨텍스트 요약 문구를 갱신한다.
     *
     * @details
     * 현재 표시 모드와 로드된 데이터 요약을 짧은 문장으로 합쳐 상단 chrome에 표시한다.
     */
    void refreshToolBarSummary();

    void setPointerStatusText(const QString& text);

    /**
     * @brief 공용 toolbar에서 사용할 파일 열기 액션을 처리한다.
     */
    void openFileFromDialog();

    /**
     * @brief 현재 활성 2D 화면을 이미지 파일로 저장한다.
     */
    void saveCurrentData();
    [[nodiscard]] GraphicsFrame frameSnapshotForSave() const;
    void showAnalysisFromRequest(AnalysisRequest request);
    /**
     * @brief Rebuilds a Histogram from the same accepted source after bin editing.
     * @param resultId Published result whose source provenance must still match.
     * @param request Updated Histogram request from the plot editor.
     */
    void recalculateHistogramFromPlot(const QUuid& resultId, AnalysisRequest request);
    void queueAnalysisResult(AnalysisResult result);
    void updateLineProfileFromAnalysis(PlotViewWidget* source, QLine line);
    /** Clears retained analysis results and their currently open views. */
    void clearAnalysisResults();
    [[nodiscard]] AnalysisSourceResolver analysisSourceResolver() const;
    /**
     * @brief Builds analysis data from one immutable snapshot and normalized request.
     * @param snapshot Source payload retained for this calculation.
     * @param request Request to normalize and execute.
     * @return Calculated plot or measurement data.
     * @throws std::runtime_error when the snapshot has no supported payload.
     */
    [[nodiscard]] AnalysisData calculateAnalysisData(
        const MeasurementSnapshot& snapshot,
        AnalysisRequest& request) const;

    /**
     * @brief Advances the accepted-payload generation for one source.
     * @param sourceId Source identity; empty means the default source.
     * @return The new source generation.
     */
    [[nodiscard]] std::uint64_t advanceMeasurementGeneration(const QString& sourceId);

    /**
     * @brief Returns the accepted-payload generation for one source.
     * @param sourceId Source identity; empty means the default source.
     * @return Current source generation, or zero before the first payload.
     */
    [[nodiscard]] std::uint64_t measurementGeneration(const QString& sourceId) const noexcept;

    /**
     * @brief 현재 scene에서 사용 가능한 2D 계열 데이터가 있는지 확인한다.
     *
     * @return
     * 이미지 또는 range frame 중 하나라도 존재하면 true다.
     */
    [[nodiscard]] bool has2DData() const noexcept;

    /**
     * @brief 현재 scene에서 사용 가능한 3D 계열 데이터가 있는지 확인한다.
     *
     * @return
     * range frame, point cloud, geometry file 중 하나라도 존재하면 true다.
     */
    [[nodiscard]] bool has3DData() const noexcept;
    /** Selects one frame resource and updates the backend compatibility mirrors. */
    void activateFrameResource(const QString& resourceId);

    /**
     * @brief 현재 표시 모드를 사람 친화적인 짧은 이름으로 변환한다.
     *
     * @return
     * toolbar/statusbar에 재사용할 표시 모드 텍스트다.
     */
    [[nodiscard]] QString displayModeText() const;
    void applyGlobalRainbowRange();

private:
    enum class SurfaceDisplaySource
    {
        None,
        RangeFrame,
        SurfaceMesh,
        StandaloneGeometry
    };

    /**
     * The authoritative current frame. Shared so that scene-state mirrors and
     * source views alias its resources instead of copying payloads (GE-37).
     * Never null.
     */
    std::shared_ptr<const GraphicsFrame> m_currentFrame = std::make_shared<const GraphicsFrame>();
    QString m_activeFrameResourceId;
    QString m_activeImageResourceId;
    QString m_activeRangeResourceId;
    QString m_activePointCloudResourceId;
    QString m_activeSurfaceResourceId;
    // Kept as a backend compatibility mirror while the remaining file/UI
    // helpers migrate to GraphicsFrame.
    GraphicsSceneState m_sceneState;
    GraphicsDisplayMode m_displayMode = GraphicsDisplayMode::Image2D;
    // A user-selected mode is retained across complete frame replacements.
    // Incompatible frames leave that mode selected and clear its backend.
    std::optional<GraphicsDisplayMode> m_displayModePreference;
    RangeFrameChannel m_activeChannel = RangeFrameChannel::Range;
    GraphicsDisplayOptions m_displayOptions;
    SurfaceRenderOptions m_surfaceRenderOptions;
    PointCloudRenderOptions m_pointCloudRenderOptions;
    RangeImageDisplayOptions m_rangeDisplayOptions;
    bool m_hasStandaloneSurfaceGeometryData = false;
    bool m_hasStandalonePointCloudGeometryData = false;
    bool m_hasLiveSurfaceMeshData = false;
    bool m_namedImagePreviewActive = false;
    QHash<QString, QString> m_registeredSourceTitles;
    QHash<QString, GraphicsFrame> m_sourceFrames;
    std::size_t m_pointCloudPointCount = 0;
    /** Alias of the active point-cloud resource in m_currentFrame. */
    std::shared_ptr<const PointCloudData> m_pointCloudData;
    /** Alias of the active surface resource in m_currentFrame. */
    std::shared_ptr<const SurfaceMeshData> m_surfaceMeshData;
    SurfaceDisplaySource m_surfaceDisplaySource = SurfaceDisplaySource::None;
    std::optional<InitialView3D> m_rangeInitialView;
    std::optional<InitialView3D> m_surfaceInitialView;
    std::optional<InitialView3D> m_pointCloudInitialView;
    std::size_t m_surfaceMeshPointCount = 0;
    std::size_t m_surfaceMeshTriangleCount = 0;

    QVBoxLayout* m_rootLayout = nullptr;
    QStackedLayout* m_stackedLayout = nullptr;
    QSplitter* m_contentSplitter = nullptr;
    QSplitter* m_viewSplitter = nullptr;
    GraphicsEngineChrome* m_chrome = nullptr;
    MultiSourceImageBackend* m_imageBackend = nullptr;
    VtkViewBackend* m_vtkBackend = nullptr;
    AnalysisPanelManager* m_analysisPanelManager = nullptr;
    AnalysisResultStore m_analysisResultStore;
    GraphicsSettingsPanel* m_settingsPanel = nullptr;
    std::optional<GraphicsDisplayMode> m_lastSettingsPanelDisplayMode;
    QString m_pointerStatusText;
    QString m_imageSourcePixelText;
    QHash<QString, std::uint64_t> m_measurementGenerations;
    struct ViewRateSample
    {
        qint64 timeMs = 0;
    };

    // Per-source sliding 1-second windows for active view-input FPS reporting.
    QElapsedTimer m_frameRateTimer;
    QHash<QString, std::deque<ViewRateSample>> m_viewRateSamples;
    QHash<QString, qint64> m_viewRateStartedMs;
    QTimer* m_statusRefreshTimer = nullptr;
    bool m_viewportOnly = false;
    bool m_settingsPanelRequested = false;
    bool m_analysisPanelSizeInitialized = false;
    QString m_cachedFpsText;
    qint64 m_lastFpsRefreshMs = -1;
    std::uint64_t m_fileLoadSerial = 0;
    int m_longTaskDepth = 0;
    int m_pendingVtkRenderTasks = 0;
    std::optional<std::uint64_t> m_activeGeometryLoadToken;

    // Derived point-cloud builds (GE-39): one running job, one pending slot.
    // A build applies only while its generation is current; the previously
    // displayed cloud stays visible until then.
    std::optional<DerivedPointCloudRequest> m_pendingPointCloudBuild;
    std::uint64_t m_pointCloudBuildGeneration = 0;
    /** Presentation completions parked until the latest derived cloud is rendered. */
    std::deque<std::function<void()>> m_pointCloudBuildCompletions;
    /** Source grid of the derived cloud currently in the 3D view, or null. */
    std::shared_ptr<const RangeFrame> m_displayedPointCloudSource;
    bool m_pointCloudBuildTaskActive = false;
    /** True from dispatch until the finished handler runs on the GUI thread. */
    bool m_pointCloudBuildRunning = false;
    // Declared last among build members: destroyed first, so no finished
    // signal reaches the engine; the pool destructor then waits for the job.
    QThreadPool m_pointCloudBuildPool;
    QFutureWatcher<DerivedPointCloudResult> m_pointCloudBuildWatcher;

    mutable std::mutex m_presentationMutex;
    mutable std::condition_variable m_presentationQueueChanged;
    std::deque<GraphicsPresentationFrame> m_orderedPresentations;
    /** One pending LatestOnly frame per source key. */
    std::unordered_map<std::string, GraphicsPresentationFrame> m_latestPresentations;
    /**
     * Source keys in the order they became pending. Holds exactly the keys
     * of m_latestPresentations; a coalesced frame keeps its position.
     */
    std::deque<std::string> m_latestPresentationOrder;
    // A posted-event flag is set by the poster and cleared only by its event
    // handler, so a queued wake event always exists while the flag is set.
    bool m_orderedPresentationEventPosted = false;
    bool m_latestPresentationEventPosted = false;
    std::uint64_t m_presentationGeneration = 0;
    GraphicsPresentationStats m_presentationStats;
    std::unordered_set<GraphicsPresentationWaiter*> m_activePresentationWaiters;
    bool m_presentationShuttingDown = false;
    /** Worker-thread ingress calls in flight; guarded by m_presentationMutex. */
    mutable std::size_t m_activeIngressCalls = 0;
    /** Set once by the destructor; guarded by m_presentationMutex. */
    bool m_presentationDestroying = false;
};
