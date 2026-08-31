#pragma once

/**
 * @file GraphicsEngine.h
 * @brief Public QWidget API for multimodal 2D/3D visualization.
 *
 * Stores external input as scene state and routes Image2D/Range2D to the 2D
 * backend, while Surface3D/PointCloud3D go to the VTK backend.
 */

#include "GraphicsPresentation.h"
#include "engine/analysis/AnalysisResultStore.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/MeasurementSnapshot.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QElapsedTimer>
#include <QHash>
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
     * 직접 GraphicsEngine만 생성하는 사용 경로에서는 생성자 내부 fallback이 동일 설치를 수행한다.
     */
    static void installDefaultSurfaceFormat();

    /**
     * @brief GraphicsEngine 인스턴스를 생성하고 기본 2D backend를 구성한다.
     *
     * @param parent
     * Qt 부모 위젯이다. null이면 독립 위젯으로 생성된다.
     */
    explicit GraphicsEngine(QWidget* parent = nullptr);
    ~GraphicsEngine() override;

    /**
     * Shows only the active 2D/3D viewport while retaining the engine object
     * and its backend-owned interaction state.
     */
    void setViewportOnly(bool enabled);
    [[nodiscard]] bool isViewportOnly() const noexcept;

    void loadFile(const QString& filePath);

    /**
     * @brief 이미 변환된 QImage를 표시한다.
     *
     * This is the legacy/static import path: QImage does not carry the native
     * pixel-format, packing, and source-stride contract needed for ROI tiles.
     * Live/native producers should use the GraphicsEngine::Image overload.
     *
     * @param image
     * 즉시 표시할 입력 이미지다. null image가 들어오면 현재 장면을 비운다.
     */
    void setImage(
        const QImage& image,
        const QString& sourcePixelText = QString());

    /**
     * @brief 원본 포맷 메타데이터를 유지한 native 2D 이미지를 표시한다.
     *
     * Live camera, frame-grabber, and script-native outputs use this overload.
     * Its GraphicsImage layout enables validation and manual-zoom ROI tiles.
     */
    void setImage(
        const Image& image,
        const QString& sourcePixelText = QString());

    /**
     * Updates one named 2D source without exposing device-specific identity to
     * the engine. The stable ID selects retained viewer state; title is display
     * metadata and may change independently.
     */
    void setSourceImage(const QString& sourceId,
                        const QImage& image,
                        const QString& title = QString(),
                        const QString& sourcePixelText = QString());

    /** Removes one named source. An empty ID addresses the legacy default source. */
    void removeSource(const QString& sourceId);
    void setActiveSource(const QString& sourceId);
    [[nodiscard]] QString activeSource() const;

    /** Selects simultaneous grid presentation or a single-source selector. */
    void setSourceLayout(GraphicsSourceLayout layout);
    [[nodiscard]] GraphicsSourceLayout sourceLayout() const noexcept;

    /**
     * @brief organized range 데이터를 받아 현재 채널 기준 2D 이미지로 변환해 표시한다.
     *
     * @param frame
     * 센서 공통 내부 포맷으로 정규화된 range frame이다.
     */
    void setRangeFrame(const RangeFrame& frame);
    void setRangeFrame(RangeFrame&& frame);

    /**
     * @brief point cloud 데이터를 받아 현재 3D backend 표시 상태를 갱신한다.
     *
     * @param cloud
     * engine 내부 공통 point cloud 구조다.
     */
    void setPointCloud(const PointCloudData& cloud);
    void setPointCloud(PointCloudData&& cloud);

    void setScene3D(const GraphicsScene3D& scene);
    void setScene3D(GraphicsScene3D&& scene);

    /**
     * Submits a sensor-neutral live frame through the engine-owned ingress.
     * Ordered preserves every frame in a bounded FIFO and applies backpressure;
     * LatestOnly coalesces live input; Strict waits for paint/render completion
     * only for non-GUI callers. GUI-thread Strict applies directly so it does
     * not block its own event loop.
     */
    bool submitPresentation(
        GraphicsPresentationFrame&& frame,
        GraphicsPresentationPolicy policy = GraphicsPresentationPolicy::Ordered);
    bool enqueuePresentation(GraphicsPresentationFrame&& frame);
    /**
     * Submits with Strict policy. A non-GUI caller waits for paint/render
     * completion; a GUI-thread caller returns after direct application.
     */
    bool submitPresentationAndWait(GraphicsPresentationFrame&& frame);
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
     * @brief 현재 장면 데이터를 모두 제거한다.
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
    friend class GraphicsEngineSceneRoutingTests;

    /**
     * @brief UI palette와 background를 성능 우선 2D 뷰에 맞게 흰색으로 고정한다.
     *
     * @details
     * 시스템 다크모드 여부와 무관하게 2D 작업 화면은 흰색 배경을 유지한다.
     */
    void applyLightSurfacePolicy();
    void applyRangeFrame(RangeFrame&& frame);
    void applyPointCloud(PointCloudData&& cloud);
    void applyScene3D(GraphicsScene3D&& scene);
    bool applyPointCloudFromRangeFrame(bool notifyTask = true);
    bool applyPointCloudFromSurfaceMesh(bool notifyTask = true);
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
    bool applyPresentationPayload(GraphicsPresentationFrame&& frame);
    bool setDisplayModeInternal(GraphicsDisplayMode mode, bool rememberPreference);
    void updatePresentationQueueStatsLocked();

    /**
     * @brief 현재 scene data와 display mode 조합에 맞는 backend 화면을 갱신한다.
     */
    void refreshVisibleBackend();
    void applyViewportOnlyVisibility();

    /**
     * @brief 현재 scene과 display mode 조합에 맞게 toolbar 구성을 다시 만든다.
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
     * @brief Scene image is authoritative; backend-only images are legacy named sources.
     */
    [[nodiscard]] bool hasImageDisplayResource() const noexcept;
    [[nodiscard]] bool acceptsScenePatch(const GraphicsScene3D& scene) const;
    [[nodiscard]] bool hasThreeDimensionalPayload() const noexcept;
    [[nodiscard]] bool hasPointCloudData() const noexcept;
    [[nodiscard]] bool canBuildPointCloudFromRangeFrame() const noexcept;
    [[nodiscard]] bool canBuildPointCloudFromSurfaceMesh() const noexcept;
    [[nodiscard]] bool hasSurfaceMeshPayload() const noexcept;
    [[nodiscard]] bool sceneSupportsDisplayMode(GraphicsDisplayMode mode) const noexcept;
    [[nodiscard]] GraphicsDisplayMode fallbackDisplayMode() const noexcept;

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
    [[nodiscard]] GraphicsScene3D sceneSnapshotForSave() const;
    [[nodiscard]] QImage sourceImageForSave() const;
    [[nodiscard]] QImage imageForSave() const;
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

    /**
     * @brief Captures the currently accepted 2D source for one analysis request.
     * @return An owned snapshot, or nullopt when no source payload exists.
     * @note The renderer is not consulted after this snapshot is returned.
     */
    [[nodiscard]] std::optional<MeasurementSnapshot> captureAnalysisSnapshot(
        const AnalysisRequest& request) const;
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

    GraphicsSceneState m_sceneState;
    GraphicsDisplayMode m_displayMode = GraphicsDisplayMode::Image2D;
    // A user-selected mode is retained across scene snapshots.  If a later
    // scene cannot render it, routing falls back temporarily and restores the
    // preference when a compatible scene arrives.
    std::optional<GraphicsDisplayMode> m_displayModePreference;
    RangeFrameChannel m_activeChannel = RangeFrameChannel::Range;
    GraphicsDisplayOptions m_displayOptions;
    SurfaceRenderOptions m_surfaceRenderOptions;
    PointCloudRenderOptions m_pointCloudRenderOptions;
    RangeImageDisplayOptions m_rangeDisplayOptions;
    bool m_hasStandaloneSurfaceGeometryData = false;
    bool m_hasStandalonePointCloudGeometryData = false;
    bool m_hasLiveSurfaceMeshData = false;
    std::size_t m_pointCloudPointCount = 0;
    std::optional<PointCloudData> m_pointCloudData;
    std::optional<SurfaceMeshData> m_surfaceMeshData;
    SurfaceDisplaySource m_surfaceDisplaySource = SurfaceDisplaySource::None;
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

    mutable std::mutex m_presentationMutex;
    std::condition_variable m_presentationQueueChanged;
    std::deque<GraphicsPresentationFrame> m_orderedPresentations;
    std::optional<GraphicsPresentationFrame> m_latestPresentation;
    bool m_orderedPresentationEventPosted = false;
    bool m_presentationEventPosted = false;
    std::uint64_t m_presentationGeneration = 0;
    GraphicsPresentationStats m_presentationStats;
    std::unordered_set<GraphicsPresentationWaiter*> m_activePresentationWaiters;
    bool m_presentationShuttingDown = false;
    std::optional<GraphicsDisplayMode> m_lastAutomaticPresentationMode;
};
