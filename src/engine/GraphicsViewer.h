#pragma once

struct RangeSurfaceGeometry;
struct RangeSurfaceTopology;
struct GraphicsSaveSnapshot;
#include "graphics/plot/PlotInteractionState.h"

#include "GraphicsEngineExport.h"

/**
 * @file GraphicsViewer.h
 * @brief Public QWidget API for multimodal 2D/3D visualization.
 *
 * Stores external input as scene state and routes Image2D/Range2D to the 2D
 * backend, while Surface3D/PointCloud3D go to the VTK backend.
 */

#include "GraphicsPresentation.h"
#include "GraphicsPresentationConfig.h"
#include "GraphicsDiagnostics.h"
#include "GraphicsFrameContext.h"
#include "GraphicsSceneTypes.h"
#include "engine/analysis/AnalysisResultStore.h"
#include "engine/analysis/AnalysisSourceResolver.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/RoiRepository.h"
#include "engine/analysis/MeasurementSnapshot.h"
#include "engine/range/GeometryRangeBuilder.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "graphics/vtk/ScreenProjection.h"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <QPointer>
#include <QSet>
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
class GraphicsEngineChrome;
class GraphicsSaveCoordinator;
class AnalysisPanelManager;
class GraphicsSettingsPanel;
class MultiSourceImageBackend;
class PlotViewWidget;
class VtkViewBackend;
struct GraphicsPresentationWaiter;

namespace graphics
{
class PresentationPaintCounters;
}

enum class GraphicsRangeProjectionError
{
    None, NoGeometry, InvalidGrid, Busy, Empty, SourceChanged, Failed
};

struct GraphicsRangeProjectionResult
{
    GraphicsRangeProjectionError error = GraphicsRangeProjectionError::None;
    QString rangeResourceId;
    int width = 0;
    int height = 0;
};

struct GraphicsRangeProjectionSource
{
    QString resourceId;
    QString displayName;
    bool surface = false;
    GraphicsLengthUnit unit = GraphicsLengthUnit::Unspecified;
    GeometryRangeBuilder::ProjectionBounds bounds;
};

namespace graphics::presentation
{
class PresentationScheduler;
}

/**
 * @brief Top-level widget for multimodal 2D and 3D visualization.
 *
 * @details Combines the lightweight image backend and the VTK 3D backend under
 *          one shared chrome and exposes only a sensor-neutral public API.
 */
class GRAPHICSENGINE_EXPORT GraphicsViewer final : public QWidget
{
    Q_OBJECT

public:
    using Image = GraphicsImage;

    /**
     * @brief Installs the default QVTK OpenGL surface format once per process.
     *
     * @details A host may call this before it creates its first visible
     *          top-level window. The constructor performs the same
     *          installation for hosts that only create a GraphicsViewer.
     *          It also routes VTK diagnostics, including OpenGL context
     *          failures, to Qt warnings instead of VTK's interactive window.
     */
    static void installDefaultSurfaceFormat();

    /**
     * @brief Creates the engine with its 2D and 3D backends and chrome.
     *
     * @param frameContext Allocation context used for viewer-owned file loads and derived frames.
     * @param parent Qt parent widget; a null parent creates a top-level widget.
     */
    explicit GraphicsViewer(GraphicsFrameContext& frameContext, QWidget* parent = nullptr);
    /**
     * @brief Shuts down presentation ingress and waits for worker calls in flight.
     *
     * Worker-thread calls to the presentation ingress API (`submitPresentation()`,
     * `setFrame`, `clearData()`,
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
    ~GraphicsViewer() override;

    /**
     * Shows only the active 2D/3D viewport while retaining the engine object
     * and its backend-owned interaction state.
     */
    void setViewportOnly(bool enabled);
    [[nodiscard]] bool isViewportOnly() const noexcept;

    void loadFile(const QString& filePath);

    /** Reports whether the active cohort contains explicit geometry. GUI thread only. */
    [[nodiscard]] bool canProjectRange() const noexcept;
    /** Copies matching geometry metadata and bounds once for a settings editor. */
    [[nodiscard]] std::optional<GraphicsRangeProjectionSource> rangeProjectionSource() const;
    /** Creates an organized range from the selected geometry off the GUI thread. */
    QFuture<GraphicsRangeProjectionResult> projectRange(const GeometryRangeBuilder::ProjectionOptions& options);

    /**
     * @brief Replaces the complete authoritative payload through the configured ingress.
     *
     * @details The sole general frame ingress. It uses the presentation policy
     *          and capacity from `GraphicsDisplayOptions::presentation`.
     *          A GUI-thread call never blocks its own event loop. When ingress
     *          is not paused and no Strict frame is queued anywhere in the
     *          FIFO, it applies the pending backlog and this frame before
     *          return; only a frame above the hard ceiling is rejected. A
     *          worker still waiting for a FIFO credit is admitted after it.
     *          Behind a pause or a queued Strict frame it applies nothing
     *          synchronously: it is admitted and applied later (LatestOnly
     *          slot, or Ordered behind the Strict frame with a free FIFO
     *          credit) or returns `RejectedCapacity` when the FIFO or byte
     *          cap is full, or, behind a Strict frame, while a worker is
     *          waiting for a FIFO credit. A worker-thread call returns after admission only
     *          (it does not wait for paint), and may wait for a FIFO credit
     *          under the Ordered policy.
     * @param frame Complete replacement payload.
     * @param options Optional source identity, route token, sequence and
     *        GUI-thread completion hook.
     * @return The admission outcome. Display-only callers may ignore it.
     */
    GraphicsSubmitResult setFrame(GraphicsFrame frame, GraphicsSubmitOptions options = {});
    [[nodiscard]] const GraphicsFrame& currentFrame() const noexcept;
    /** @brief Shares the current immutable presentation root without copying its payload.
     * @note GUI-thread only. The root survives replacement, clear and engine destruction.
     * It describes accepted current scene data, not every producer frame or inactive source cache.
     * Image storage retains its existing producer ownership and immutability contract.
     */
    [[nodiscard]] std::shared_ptr<const GraphicsFrame> currentFrameSnapshot() const;
    /** @brief Reports whether current assembly context establishes resource-wide frame attribution.
     * @note False means attribution is not established. Combined scenes lack per-image metadata; RangeFrame identities remain independent.
     */
    [[nodiscard]] bool currentFrameMetadataAppliesToResources() const;
    /** @brief Copies the registered producer-source topology on the GUI thread. */
    [[nodiscard]] std::vector<GraphicsSourceDescriptor> sources() const;
    /** @brief Shares one source's last accepted immutable root without copying its payload.
     * @note GUI-thread only. Returns null before data arrives or after clear/re-registration.
     * Does not enable hidden-view reception; retained roots preserve source-local resource ids.
     */
    [[nodiscard]] std::shared_ptr<const GraphicsFrame> sourceFrameSnapshot(const QString& sourceId) const;
    /** Returns the exact source root when it owns the current primary; combined scenes return null. */
    [[nodiscard]] std::shared_ptr<const GraphicsFrame> displayedSourceFrameSnapshot(const QString& sourceId) const;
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
    /** @brief Replaces one source revision, retaining all image and geometry resources. GUI thread only. */
    bool setSourceFrame(const QString& sourceId, const QString& sourceTitle, const GraphicsFrame& frame);

    /**
     * Submits a sensor-neutral live frame through the engine-owned ingress.
     * Ordered preserves every frame in a bounded FIFO and applies backpressure;
     * LatestOnly coalesces live input; Strict waits for paint/render completion
     * only for non-GUI callers. GUI-thread Strict applies directly so it does
     * not block its own event loop. Range-derived Surface/PointCloud geometry
     * prepares asynchronously on one shared worker; whenPresentationFinished()
     * observes the derived render rather than only source application.
     */
    /**
     * @note LatestOnly keeps one pending frame per source and presents
     *       sources in the order they became pending, so a fast source cannot
     *       starve another. A GUI-thread Ordered call first applies frames
     *       already queued by workers, preserving FIFO order. Behind a Strict
     *       frame or active presentation cycle, it returns after bounded queue
     *       admission and applies later. If the pending slot is full it returns
     *       false without consuming the input; the caller may retry.
     */
    bool submitPresentation(
        GraphicsPresentationFrame&& frame,
        GraphicsPresentationPolicy policy = GraphicsPresentationPolicy::Ordered);
    /** Stops new submissions and releases workers waiting for presentation. */
    void beginPresentationShutdown();
    /** Cancels pending ingress, then clears the visible scene. */
    void enqueuePresentationClear();
    [[nodiscard]] GraphicsPresentationStats presentationStats() const;
    /** @brief Reads the requested and effective ingress configuration on any thread. */
    [[nodiscard]] GraphicsPresentationConfigState presentationConfigState() const;
    void resetPresentationStats();
    /** @brief Enables optional CPU timing; GUI thread only, disabled by default. */
    void setDiagnosticsEnabled(bool enabled);
    /** @brief Returns the existing detailed-capture switch; GUI thread only. */
    [[nodiscard]] bool diagnosticsEnabled() const noexcept { return m_diagnosticsEnabled; }

    /** @brief Sets an optional Live presentation cap (0 = adaptive only, default; 1..1000 Hz).
     *  GUI thread only. Streaming Live analysis and its frame commit together.
     *  Explicit GUI setters, Refresh, Live activation and ROI edits remain immediate.
     */
    void setLiveAnalysisMaxHz(int maxHz);
    /** @brief Returns the configured automatic Live calculation cap. */
    [[nodiscard]] int liveAnalysisMaxHz() const noexcept { return m_liveAnalysisMaxHz; }
    /** @brief Copies source-qualified plot/Measure binding state; GUI thread only. IDs survive Live refresh, not removal. */
    [[nodiscard]] QJsonArray liveAnalysisBindings() const;
    /** @brief Changes an exact existing binding through the same command as GUI controls. Returns false for missing/unavailable bindings. */
    bool setLiveAnalysisBinding(const QUuid& bindingId, bool live);
    /** @brief Samples CPU payload metadata and bounded timing; empty when disabled. GUI thread only.
     * @note Excludes GPU memory, allocator overhead, image staging, and transient peaks.
     */
    [[nodiscard]] QJsonObject diagnosticSnapshot() const;


    /**
     * Completes after the active 2D paint or 3D VTK render for the current
     * presentation has returned. The callback is delivered on the GUI thread.
     */
    void whenPresentationFinished(std::function<void()> completion);
    /** @brief Applies contract-valid surface settings; invalid values preserve current settings. */
    void setSurfaceRenderOptions(const SurfaceRenderOptions& options);
    [[nodiscard]] SurfaceRenderOptions surfaceRenderOptions() const noexcept;
    /** @brief Applies contract-valid point settings; invalid values preserve current settings. */
    void setPointCloudRenderOptions(const PointCloudRenderOptions& options);
    [[nodiscard]] PointCloudRenderOptions pointCloudRenderOptions() const noexcept;
    void setRangeDisplayOptions(const RangeImageDisplayOptions& options);
    [[nodiscard]] RangeImageDisplayOptions rangeDisplayOptions() const noexcept;

    /**
     * @brief Switches the display mode and remembers it as the preferred mode.
     *
     * @param mode Requested mode; ignored when the scene has no payload for it.
     */
    void setDisplayMode(GraphicsDisplayMode mode);

    /**
     * @brief Selects the RangeFrame channel shown by the 2D range view.
     *
     * @param channel Range, Intensity, or Confidence; ignored when the
     *        current RangeFrame does not carry it.
     */
    void setActiveChannel(RangeFrameChannel channel);
    void setColorView(ImageColorView view);

    /**
     * @brief Applies the view options shared by the 2D and 3D displays.
     *
     * @param options Fit-on-update, 2D monitor-refresh pacing, length display unit, and the shared
     *        Rainbow color-range settings. Invalid contract values preserve current settings.
     */
    void setDisplayOptions(const GraphicsDisplayOptions& options);
    /** Returns current display settings on the GUI thread; the reference lives with this engine. */
    [[nodiscard]] const GraphicsDisplayOptions& displayOptions() const noexcept;

    /**
     * @brief Removes all scene data.
     * @note A GUI-thread call clears immediately. A worker-thread call is
     *       routed to enqueuePresentationClear() and returns once the clear is
     *       scheduled; it no longer blocks on the GUI thread.
     */
    void clearData();

    /**
     * @brief Resets the active backend's camera (3D) or zoom and fit state (2D).
     */
    void resetView();

    /**
     * @brief Opens the image Save dialog for the active 2D source.
     * @details A wide native scalar source is offered only as a TIFF that keeps
     *          its exact uint32/int32/float32 samples; other sources export the
     *          full-resolution rendered image with the current color view. Zoom
     *          and overlays are not exported. The write runs on the same single
     *          save worker as the toolbar Save action and completes through
     *          `saveFinished`; a request while another save is active is ignored.
     * @note GUI thread only. Does nothing when no 2D source is available.
     */
    void saveCurrentImage();

    /** @brief Returns the active display mode. */
    [[nodiscard]] GraphicsDisplayMode displayMode() const noexcept;

    /** @brief Returns the RangeFrame channel shown by the 2D range view. */
    [[nodiscard]] RangeFrameChannel activeChannel() const noexcept;

    /** @brief Copies GUI-thread view selection and availability from the actual selected scene aliases. */
    [[nodiscard]] GraphicsViewState viewState() const;
    /** @brief Runs the existing accepted-source analysis and publishes an immutable result.
     * @note GUI-thread synchronous calculation; no new workers or automatic live recalculation.
     * A false presentation flag retains the result without opening an analysis panel.
     */
    AnalysisResultPtr requestAnalysis(AnalysisRequest request, bool present = false);
    /** @brief Analyzes a caller-captured native source without changing the current scene.
     * @note Range results use the captured native length unit, independent of view settings.
     */
    AnalysisResultPtr requestAnalysis(AnalysisRequest request, MeasurementSnapshot snapshot, bool present = false);
    /** @brief Calculates one analysis of a caller-captured native source without any engine, viewer or result-store state.
     * @note Stateless and read-only: nothing is retained, published or presented. The same validation, unsupported-reason,
     * source-identity, normalization and terminal-error path as requestAnalysis(); Range sources use their captured native
     * length unit. Failures are returned as a non-ready result carrying a diagnostic, never thrown.
     */
    [[nodiscard]] static AnalysisResult calculateSnapshotAnalysis(AnalysisRequest request, MeasurementSnapshot snapshot);
    /** @brief Copies immutable retained-result handles in publication order on the GUI thread. */
    [[nodiscard]] QVector<AnalysisResultPtr> analysisResults() const;
    /** @brief Finds an exact retained result without consulting panel visibility. */
    [[nodiscard]] AnalysisResultPtr analysisResult(const QUuid& id) const;
    /** @brief Uses the existing explicit Results action to release retained records and close their views. */
    void clearAnalysisResults();
    /** @brief Recalculates a retained request into a linked immutable result, refusing a different input.
     * An explicit capture must match retained input/resource identity; current inputs use source-generation fences.
     */
    AnalysisResultPtr recalculateAnalysis(const QUuid& resultId, AnalysisRequest request,
        std::optional<MeasurementSnapshot> snapshot = std::nullopt, bool present = false);
    /** @brief Queues an existing immutable result for presentation without recalculation. */
    bool presentAnalysisResult(const QUuid& resultId);
    /** @brief Closes only this result's views and cancels pending presentation; retains measurements. */
    bool closeAnalysisResultViews(const QUuid& resultId);
    /** @brief Removes one retained result and its presentation. */
    bool removeAnalysisResult(const QUuid& resultId);
    /** @brief Reads an exact live plot's displayed interaction state, independent of panel visibility. */
    [[nodiscard]] std::optional<PlotInteractionState> analysisInteraction(const QUuid& resultId) const;
    /** @brief Changes only the exact live plot's interaction state through its owning commands. */
    bool setAnalysisInteraction(const QUuid& resultId, const PlotInteractionState& state);
    /** @brief Clears GUI comparisons without deleting immutable result data. */
    bool clearAnalysisInteraction(const QUuid& resultId);
    /** @brief Copies effective settings of an exact live result plot. */
    [[nodiscard]] std::optional<PlotViewSettings> analysisViewSettings(const QUuid& resultId) const;
    /** @brief Applies the same Y-range command as the owning plot controls. */
    bool setAnalysisViewSettings(const QUuid& resultId, const PlotViewSettings& settings);
    /** @brief Fits an exact live result plot, preserving its manual Y policy. */
    bool fitAnalysisView(const QUuid& resultId);
    /** @brief Copies ROI records for the explicitly identified active populated 2D page. */
    [[nodiscard]] std::optional<QVector<RoiRecord>> roiRecords(const QString& pageId) const;
    /** @brief Copies the highlighted analysis ROI on an explicitly active populated 2D page; no highlight returns empty. */
    [[nodiscard]] std::optional<RoiRecord> activeRoi(const QString& pageId) const;
    /** @brief Creates source-coordinate geometry on an explicit active page without analysis. */
    RoiResult createRoi(const QString& pageId, const AnalysisRegion& geometry);
    /** @brief Changes exact ROI geometry with optional observed geometry revision checking. */
    RoiResult updateRoi(const QString& pageId, const QString& id, const AnalysisRegion& geometry, std::optional<quint64> revision = {});
    /** @brief Applies a visible name override to an exact ROI identity. */
    RoiResult renameRoi(const QString& pageId, const QString& id, const QString& name, std::optional<quint64> revision = {});
    /** @brief Removes one exact ROI through the owning overlay's existing lifecycle boundary. */
    RoiResult removeRoi(const QString& pageId, const QString& id, std::optional<quint64> revision = {});
    /** @brief Sets manual 2D zoom in the owning widget's supported [5, 102400] percent range. */
    bool set2DZoom(double percent);
    /** @brief Applies the active populated 2D page's existing fit/manual toggle. */
    bool set2DFit(bool enabled);
    /** @brief Adjusts a populated 3D camera through existing rotation/dolly paths with finite bounded input. */
    bool adjust3DCamera(double azimuthDegrees, double elevationDegrees, double dollyFactor);
    /** @brief Centers a populated manual 2D page in logical source pixels through existing pan behavior. */
    bool set2DCenter(double x, double y);
    /** @brief Assigns a validated complete populated render camera without changing original geometry or Reset state. */
    bool set3DCamera(const GraphicsCameraState& state);
    /** @brief Selects a populated page in the current 2D mode through the owning backend's tab/grid path. */
    bool setActive2DSource(const QString& pageId);
    /** @brief Changes Tabs/Grid only when the existing multiple-source control is available. */
    bool setSourceLayout(GraphicsSourceLayout layout);

signals:
    /** Reports the immutable root of a file that was successfully displayed. */
    void fileFrameDisplayed(std::shared_ptr<const GraphicsFrame> frame);
    /** Reports an imminent primary replacement or clear and its optional producer route. */
    void primaryFrameChanging(std::shared_ptr<const GraphicsPresentationRouteState> route);
    /** A user chose Load and the decoded file contains explicit 3D geometry without a range. */
    void rangeProjectionRequested();
    /**
     * @brief Reports display options accepted by the visible settings panel.
     * @details Emitted on the GUI thread after all display, range, surface, and
     *          point-cloud options have been applied. The value is a snapshot;
     *          programmatic setDisplayOptions() calls do not emit this signal.
     */
    void displayOptionsApplied(GraphicsDisplayOptions options);
    void displayModeChanged(GraphicsDisplayMode mode);
    void longTaskStarted(const QString& text);
    void longTaskFinished();
    /**
     * @brief Reports that a save request was accepted for background execution.
     * @details Emitted on the GUI thread after the destination was chosen and
     *          the status-bar save bubble was shown. Save is disabled until the
     *          matching completion. The save writes the data captured at the
     *          request; later frame replacement or `clearData()` does not affect
     *          it. A save is not a long task and emits neither `longTaskStarted`
     *          nor `longTaskFinished`.
     * @param jobId Identifier repeated by the matching `saveFinished`.
     * @param filePath Destination selected in the dialog.
     */
    void saveStarted(quint64 jobId, const QString& filePath);
    /**
     * @brief Reports the result of an accepted save on the GUI thread.
     * @details Emitted once per `saveStarted` while the engine exists, after
     *          the save bubble is hidden and Save availability is restored, and
     *          before a failure message is presented. Success has no result UI;
     *          it is reported through the existing info log. Destroying the
     *          engine waits for the active save to finish writing and emits no
     *          completion.
     * @param jobId Identifier from the matching `saveStarted`.
     * @param filePath Published file on success.
     * @param success Whether the file was published.
     * @param error Writer diagnostic; empty on success.
     */
    void saveFinished(quint64 jobId, const QString& filePath, bool success, const QString& error);

protected:
    bool event(QEvent* event) override;

private:
    struct LiveAnalysisBinding;
    struct LiveBindingEpochs;

    friend class GraphicsEngineFrameRoutingTests;
    /** @brief Drops scene payload aliases and fences loads while preserving source cache and selection preference. */
    void resetScenePayload();
    /** @brief Presents an already validated image-only root, preserving identity during cached-source restoration. */
    void applyPreviewSourceRoot(const QString& sourceId, const QString& sourceTitle,
                               std::shared_ptr<GraphicsFrame> acceptedRoot);
    /** @brief Reuses unshared cache capacities while issuing a fresh root identity; pinned roots remain immutable. */
    [[nodiscard]] std::shared_ptr<GraphicsFrame> makeSourceRoot(const QString& sourceId, const GraphicsFrame& frame);

    enum class DerivedGeometryKind { PointCloud, Surface };

    /** One CPU-derived geometry request; shared source and topology are immutable. */
    struct DerivedGeometryRequest
    {
        std::shared_ptr<const RangeFrame> source;
        std::uint64_t generation = 0;
        DerivedGeometryKind kind = DerivedGeometryKind::PointCloud;
        std::shared_ptr<RangeSurfaceTopology> topology;
        std::uint64_t conversionRevision = 0;
    };

    /** Output of a derived geometry build, produced on a worker thread. */
    struct DerivedGeometryResult
    {
        PointCloudData cloud;
        GraphicsFrameError cloudError = GraphicsFrameError::None;
        std::shared_ptr<RangeSurfaceGeometry> surface;
        DerivedGeometryKind kind = DerivedGeometryKind::PointCloud;
        std::vector<std::size_t> rowPointStarts;
        std::shared_ptr<const RangeFrame> source;
        std::uint64_t generation = 0;
        std::uint64_t conversionRevision = 0;
    };

    /**
     * @brief Fixes the palette and background of the 2D work surface to white.
     *
     * @details The 2D view stays white regardless of the system dark mode.
     */
    void applyLightSurfacePolicy();
    void applyFrame(GraphicsFrame&& frame);
    void loadFileInternal(const QString& filePath, bool offerRangeProjection);
    [[nodiscard]] bool projectionUsesSurface() const noexcept;
    [[nodiscard]] QString projectionResourceId() const;
    void cancelRangeProjection();
    /**
     * @brief Schedules the derived point cloud for the active RangeFrame.
     * @return False when the active scene cannot derive a point cloud.
     * @note The build runs off the GUI thread; the result is applied later by
     *       handleDerivedBuildFinished() only if it is still current.
     */
    bool applyPointCloudFromRangeFrame();
    /** Schedules CPU range derivation on the shared single-job worker. */
    bool applyDerivedRange(DerivedGeometryKind kind);
    void startDerivedBuild(DerivedGeometryRequest request);
    void handleDerivedBuildFinished();
    /** Drops the pending build and makes any running build stale. */
    void cancelDerivedBuild();
    [[nodiscard]] bool derivedBuildInFlight() const;
    /** Hands parked completions to the current backend once no build is in flight. */
    void releaseDerivedBuildCompletions();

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
        const std::shared_ptr<GraphicsPresentationWaiter>& waiter = nullptr,
        bool allowAsync = true,
        std::uint64_t admissionSequence = 0);
    /**
     * @brief Applies one admitted frame on the GUI thread.
     * @return `true` when the payload was applied to the visible view, which
     *         arms render completion; `false` for a hidden target or a
     *         rejected payload (counted as `skipped`).
     */
    bool applyPresentationPayload(GraphicsPresentationFrame&& frame);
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
    /** @brief Stores a resolved mode; notification follows backend application. */
    void commitDisplayMode(GraphicsDisplayMode mode);
    /** @brief Resolves the mode after input changes, applies its payload, and optionally refreshes chrome. */
    void reconcileDisplayState(bool refreshChrome = true);
    /** @brief Starts a nested synchronous display update without adding ingress work. */
    void beginDisplayUpdate();
    /** @brief Applies pending display work at the outermost update boundary. */
    void endDisplayUpdate();
    /** @brief Merges display work requested by setters and source callbacks. */
    void requestDisplayRefresh(bool reconcile, bool chrome);
    /** @brief Applies merged work and publishes coherent mode notifications. */
    void flushDisplayUpdate();
    /** @brief Applies one valid settings snapshot; returns false on rejection before mutation. */
    bool applySettings(const GraphicsDisplayOptions& display, const RangeImageDisplayOptions& range,
                       const SurfaceRenderOptions& surface, const PointCloudRenderOptions& cloud);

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

    /** @brief Publishes the active backend state to the shared status bar. */
    void refreshStatusBar();

    /** @brief Reports whether the active display mode has a displayable payload. */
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
     * @brief Records that a new payload reached the view API, for the FPS window.
     *
     * @details FPS measures input cadence, not render callbacks: it counts new
     *          image, range, or point-cloud payloads over the last second, per
     *          source key.
     */
    void noteViewInput(const QString& sourceId = QString());

    /** @brief Formats the input cadence of the last second as an FPS readout. */
    [[nodiscard]] QString fpsText();

    /** @brief Returns the status-bar payload summary, without placeholders. */
    [[nodiscard]] QString statusSummaryText() const;
    [[nodiscard]] QString colorViewText() const;

    /** @brief Returns the zoom readout; empty outside the 2D views. */
    [[nodiscard]] QString zoomStatusText() const;

    /** @brief Updates pointer text only when the readout changes. */
    void setPointerStatusText(const QString& text);

    /** @brief Handles the shared toolbar's Open action. */
    void openFileFromDialog();

    /** @brief Saves the active scene or view through the save dialog. */
    void saveCurrentData();
    /** Shared request half of both save actions; ends at coordinator submission. */
    void saveFromDialog(bool currentImageOnly);
    /** Reports one coordinator completion through `saveFinished`, then presents a failure when needed. */
    void handleSaveFinished(quint64 jobId, const QString& filePath, bool success, const QString& error);
    [[nodiscard]] GraphicsSaveSnapshot saveSnapshotForSave() const;
    void showAnalysisFromRequest(AnalysisRequest request);
    void handleAnalysisPresented(AnalysisResultPtr result, QWidget* view);
    void handleLivePlotModeRequested(PlotViewWidget* plot, bool live);
    void handleLiveStatisticsModeRequested(int row, bool live);
    void handleHistogramBinSettingsRequested(PlotViewWidget* plot, const QUuid& resultId, AnalysisRequest request);
    void handleLiveRegionChanged(AnalysisRegion region);
    void handleLiveRegionRemoved(const AnalysisRegionKey& regionKey);
    void refreshLiveAnalysisForSource(const QString& sourceId);
    /** @brief Calculates dirty bindings from current sources after the coalescing interval. */
    void flushLiveAnalysis();
    void refreshLiveAnalysisAvailability();
    void clearLiveAnalysisBindings();
    void invalidateLiveSource(const QString& sourceId);
    [[nodiscard]] std::optional<MeasurementSnapshot> captureLiveSnapshot(
        const QString& sourceId,
        AnalysisSourceKind kind,
        std::optional<RangeFrameChannel> rangeChannel) const;
    [[nodiscard]] std::shared_ptr<const GraphicsFrame> liveSourceFrame(const QString& sourceId) const noexcept;
    [[nodiscard]] const GraphicsFrame* sourceProvenanceFrame(const QString& resourceId) const noexcept;
    [[nodiscard]] bool liveBindingAvailable(const LiveAnalysisBinding& binding) const;
    void recalculateLiveBinding(LiveAnalysisBinding& binding);
    /** @brief Updates one existing Live view without retaining a history record. */
    void applyLiveAnalysisDataset(LiveAnalysisBinding& binding, AnalysisRequest request,
                              AnalysisDataset data, std::uint64_t generation);
    /** @brief Computes an owned snapshot without accessing engine or widget state. */
    static AnalysisDataset calculateSnapshotAnalysisDataset(const MeasurementSnapshot& snapshot,
        AnalysisRequest& request, GraphicsLengthDisplayUnit lengthUnit, bool liveRecalculation);
    /**
     * @brief Rebuilds a Histogram from the same accepted source after bin editing.
     * @param resultId Published result whose source provenance must still match.
     * @param request Updated Histogram request from the plot editor.
     */
    void recalculateHistogramFromPlot(const QUuid& resultId, AnalysisRequest request);
    /** @brief Publishes an immutable result and optionally queues existing presentation. */
    AnalysisResultPtr queueAnalysisResult(AnalysisResult result, bool present = true);
    void queueAnalysisPresentation(AnalysisResultPtr result);
    /** @brief Calculates through the same snapshot/normalization/error path as GUI requests. */
    [[nodiscard]] AnalysisResult calculateAnalysisRequest(AnalysisRequest request);
    /** @brief Shares normalization, numeric calculation and terminal errors for captured sources. */
    [[nodiscard]] AnalysisResult calculateCapturedAnalysis(AnalysisRequest request, std::optional<MeasurementSnapshot> snapshot,
                                                          std::optional<GraphicsLengthDisplayUnit> lengthUnit = {});
    [[nodiscard]] static AnalysisResult calculateSnapshotAnalysis(AnalysisRequest request, MeasurementSnapshot snapshot,
                                                                 GraphicsLengthDisplayUnit lengthUnit);
    void updateLineProfileFromAnalysis(PlotViewWidget* source, QLine line);
    [[nodiscard]] AnalysisSourceResolver analysisSourceResolver() const;
    /**
     * @brief Builds analysis data from one immutable snapshot and normalized request.
     * @param snapshot Source payload retained for this calculation.
     * @param request Request to normalize and execute.
     * @return Calculated plot or measurement data.
     * @throws std::runtime_error when the snapshot has no supported payload.
     */
    [[nodiscard]] AnalysisDataset calculateAnalysisDataset(
        const MeasurementSnapshot& snapshot,
        AnalysisRequest& request, std::optional<GraphicsLengthDisplayUnit> lengthUnit = {},
        bool liveRecalculation = false) const;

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

    struct LiveAnalysisBinding
    {
        QUuid bindingId = QUuid::createUuid();
        AnalysisRequest request;
        AnalysisRequest displayedRequest;
        QString sourceId;
        AnalysisSourceKind sourceKind = AnalysisSourceKind::Image;
        std::optional<RangeFrameChannel> rangeChannel;
        QString fieldId;
        QVector<QString> fieldIds;
        QPointer<PlotViewWidget> plot;
        QMetaObject::Connection plotDestroyedConnection;
        int statisticsRow = -1;
        QUuid statisticsEntryId;
        std::uint64_t sourceEpoch = 0;
        std::uint64_t regionEpoch = 0;
        std::uint64_t sourceRegistryEpoch = 0;
        std::uint64_t displayedGeneration = 0;
        bool fieldUnavailable = false;
        bool live = false;
        bool refreshPending = false;
    };
    struct LiveBindingEpochs
    {
        QString sourceId;
        std::uint64_t sourceEpoch = 0;
        std::uint64_t regionEpoch = 0;
        std::uint64_t sourceRegistryEpoch = 0;
    };

    /** @brief Reports whether the scene has an image or a valid RangeFrame. */

    /**
     * @brief Reports whether the scene has 3D data: a valid RangeFrame, a point
     *        cloud, a surface mesh, or a loaded geometry file.
     */
    /** Selects one frame resource and updates active backend resource references. */
    void activateFrameResource(const QString& resourceId);

    /** @brief Returns the short display-mode name used by the toolbar and status bar. */
    [[nodiscard]] QString displayModeText() const;
    void applyRenderOptions();
    [[nodiscard]] ColorMappingSettings colorMapping() const;

private:
    enum class SurfaceDisplaySource
    {
        None,
        RangeFrame,
        SurfaceMesh,
        ScalarImage
    };
    /** @brief Resolves one usable surface input for both admission and rendering. */
    [[nodiscard]] SurfaceDisplaySource resolveSurfaceDisplaySource() const noexcept;
    /**
     * @brief Resolves the screen projection shared by Surface3D and PointCloud3D.
     * @details Resolves the file grid against the established camera basis, or
     *          the active resource's hint before a camera has been established.
     */
    [[nodiscard]] GraphicsScreenProjection::Transform resolveScreenProjection() const;
    /**
     * @brief Returns the camera hint that the active 3D view will install.
     * @details Hints are per resource, and Surface3D and PointCloud3D can carry
     *          different ones, so the projection must consult the hint for the mode
     *          actually being presented rather than the union of both.
     */
    [[nodiscard]] const std::optional<InitialView3D>& surfaceHintForActiveResource() const noexcept;
    [[nodiscard]] const std::optional<InitialView3D>& pointCloudHintForActiveResource() const noexcept;
    /** @brief Returns the explicitly linked original grid of direct geometry. */
    template<class Resource>
    [[nodiscard]] const RangeFrame* sourceGridForResource(GraphicsResourceView<Resource> resources, const QString& activeId) const;
    /** @brief Returns the image page key, distinct from source-local resource identity. */
    [[nodiscard]] QString activeImagePageId() const;
    /** @brief Selects the same cadence key for input recording and status queries. */
    [[nodiscard]] QString viewInputSourceId() const;
    /** Cold path: registers or looks up a producer slot and reserves backend buffers. */
    std::size_t resolveProducerSlot(const std::string& sourceId);
    void reserveContributionBuffers();
    [[nodiscard]] std::size_t resourceSlotForId(const QString& resourceId) const;
    [[nodiscard]] std::size_t active3DSourceSlot(const QString& resourceId);
    [[nodiscard]] std::uint64_t submitVtkConversionForResource(const QString& resourceId);

    /**
     * The authoritative current frame. Shared so that scene-state mirrors and
     * source views alias its resources instead of copying payloads (GE-37).
     * Never null.
     */
    GraphicsFrameContext m_frameContext;
    std::shared_ptr<const GraphicsFrame> m_currentFrame = std::make_shared<const GraphicsFrame>();
    QString m_activeFrameResourceId;
    QString m_primarySourceId;
    QString m_activeImageResourceId;
    QString m_activeRangeResourceId;
    QString m_activePointCloudResourceId;
    QString m_activeSurfaceResourceId;
    /** @brief Derives active image/range references from the authoritative accepted frame. */
    [[nodiscard]] GraphicsFrameView currentFrameView() const;
    GraphicsDisplayMode m_displayMode = GraphicsDisplayMode::Image2D;
    GraphicsDisplayMode m_notifiedDisplayMode = GraphicsDisplayMode::Image2D;
    int m_displayUpdateDepth = 0;
    bool m_flushingDisplayUpdate = false;
    bool m_displayPayloadPending = false;
    bool m_displayChromePending = false;
    bool m_displayReconcilePending = false;
    // A user-selected mode is retained across complete frame replacements.
    // Incompatible frames use a temporary fallback without replacing this preference.
    std::optional<GraphicsDisplayMode> m_displayModePreference;
    RangeFrameChannel m_activeChannel = RangeFrameChannel::Range;
    GraphicsDisplayOptions m_displayOptions;
    SurfaceAppearance m_surfaceAppearance;
    PointCloudAppearance m_pointCloudAppearance;

    bool m_hasLiveSurfaceMeshData = false;
    bool m_namedImagePreviewActive = false;
    QHash<QString, QString> m_registeredSourceTitles;
    std::vector<GraphicsSourceDescriptor> m_registeredSources;
    QHash<QString, std::shared_ptr<GraphicsFrame>> m_sourceFrames;
    std::size_t m_pointCloudPointCount = 0;
    /** Alias of the active point-cloud resource in m_currentFrame. */
    std::shared_ptr<const PointCloudData> m_pointCloudData;
    /** Alias of the active surface resource in m_currentFrame. */
    std::shared_ptr<const SurfaceMeshData> m_surfaceMeshData;
    std::optional<InitialView3D> m_rangeInitialView;
    std::optional<InitialView3D> m_surfaceInitialView;
    std::optional<InitialView3D> m_pointCloudInitialView;
    QString m_saveResultSummary;
    QString m_saveDestination;
    std::size_t m_surfaceMeshPointCount = 0;
    std::size_t m_surfaceMeshTriangleCount = 0;

    QStackedLayout* m_stackedLayout = nullptr;
    QWidget* m_backendHost = nullptr;
    QSplitter* m_contentSplitter = nullptr;
    QSplitter* m_viewSplitter = nullptr;
    GraphicsEngineChrome* m_chrome = nullptr;
    MultiSourceImageBackend* m_imageBackend = nullptr;
    VtkViewBackend* m_vtkBackend = nullptr;
    AnalysisPanelManager* m_analysisPanelManager = nullptr;
    AnalysisResultStore m_analysisResultStore;
    QHash<QUuid, quint64> m_pendingAnalysisPresentations;
    quint64 m_analysisPresentationSequence = 0;
    GraphicsSettingsPanel* m_settingsPanel = nullptr;
    QString m_pointerStatusText;
    QString m_imageSourcePixelText;
    QHash<QString, std::uint64_t> m_measurementGenerations;
    QVector<LiveAnalysisBinding> m_liveAnalysisBindings;
    int m_liveAnalysisMaxHz = 0;
    struct LiveCalculation
    {
        QUuid bindingId;
        QString resourceId;
        AnalysisRequest request;
        std::optional<AnalysisDataset> data;
        quint64 cpuWallUs = 0;
        quint64 diagnosticEpoch = 0;
    };
    struct LivePresentationWork
    {
        GraphicsPresentationFrame frame;
        std::shared_ptr<GraphicsFrame> root;
        std::shared_ptr<GraphicsPresentationWaiter> waiter;
        std::uint64_t admissionSequence = 0;
        std::string sourceId;
        std::uint64_t ingressGeneration = 0;
        std::uint64_t epoch = 0;
        std::uint64_t revision = 0;
        std::uint64_t serial = 0;
        quint64 diagnosticEpoch = 0;
        QElapsedTimer elapsed;
        bool applied = false;
        bool hadLiveAnalysis = false;
    };
    /** @brief Starts paired presentation or a Strict paint barrier; only Live work uses a worker. */
    bool startLivePresentation(GraphicsPresentationFrame& frame,
                               const std::shared_ptr<GraphicsPresentationWaiter>& waiter,
                               std::uint64_t admissionSequence);
    void calculateLivePresentation();
    /** @brief Copies affected binding requests and resolves their incoming resource IDs. */
    [[nodiscard]] QVector<LiveCalculation> liveCalculationsForFrame(
        const GraphicsPresentationFrame& frame, const GraphicsFrame& root) const;
    /** @brief Rejects obsolete worker output or commits the paired image and results. */
    void finishLivePresentationCalculation(QVector<LiveCalculation> jobs);
    /** @brief Releases the active cycle and its Strict waiter, then wakes bounded ingress. */
    void finishLivePresentation(bool accepted);
    std::optional<LivePresentationWork> m_livePresentationWork;
    std::uint64_t m_livePresentationEpoch = 0;
    std::uint64_t m_livePresentationRevision = 0;
    std::uint64_t m_livePresentationSerial = 0;
    bool m_livePresentationCommitting = false;
    std::shared_ptr<const GraphicsPresentationRouteState> m_applyingRoute;
    /// Nonempty while assembling one named source; retained sources keep their generations.
    QString m_sourceFrameUpdatePrefix;
    QTimer* m_livePresentationResumeTimer = nullptr;
    GraphicsDiagnosticTiming m_diagnosticLivePresentation;
    qint64 m_livePresentationLastCostUs = 0;
    int m_livePresentationDelayMs = 0;
    QThreadPool m_liveAnalysisPool;
    QFutureWatcher<QVector<LiveCalculation>> m_liveAnalysisWatcher;
    QHash<QString, std::uint64_t> m_liveSourceEpochs;
    QHash<AnalysisRegionKey, std::uint64_t> m_liveRegionEpochs;
    QHash<QUuid, LiveBindingEpochs> m_queuedResultEpochs;
    std::uint64_t m_liveSourceRegistryEpoch = 0;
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
    std::weak_ptr<const GraphicsFrame> m_fileOriginFrame;
    std::shared_ptr<std::atomic_bool> m_rangeProjectionCancellation;
    std::function<void()> m_projectionWorkerHookForTest;
    bool m_waitForProjectionWorkerForTest = false;
    int m_longTaskDepth = 0;
    int m_pendingVtkRenderTasks = 0;
    /** Single-worker save admission; owns the immutable request until completion. */
    std::unique_ptr<GraphicsSaveCoordinator> m_saveCoordinator;

    // Range-derived Surface/PointCloud builds: one running job, one pending slot.
    // A build applies only while its generation is current; the previously
    // displayed geometry stays visible until then.
    std::optional<DerivedGeometryRequest> m_pendingDerivedBuild;
    DerivedGeometryKind m_runningDerivedKind = DerivedGeometryKind::PointCloud;
    std::shared_ptr<RangeSurfaceTopology> m_cachedSurfaceTopology;
    std::uint64_t m_derivedBuildGeneration = 0;
    /** Presentation completions parked until the latest derived geometry is rendered. */
    std::deque<std::function<void()>> m_derivedBuildCompletions;
    /** Source grid of the derived geometry currently in the 3D view, or null. */
    std::shared_ptr<const RangeFrame> m_displayedDerivedSource;
    bool m_derivedBuildTaskActive = false;
    /** True from dispatch until the finished handler runs on the GUI thread. */
    bool m_derivedBuildRunning = false;
    bool m_derivedBuildCancelled = false;
    std::shared_ptr<std::atomic<bool>> m_derivedBuildCancellation;
    // Declared last among build members: destroyed first, so no finished
    // signal reaches the engine; the pool destructor then waits for the job.
    QThreadPool m_derivedBuildPool;
    QFutureWatcher<DerivedGeometryResult> m_derivedBuildWatcher;

    mutable std::mutex m_ingressMutex;
    mutable std::condition_variable m_ingressCallsChanged;
    std::uint64_t m_presentationGeneration = 0;
    bool m_diagnosticsEnabled = false;
    GraphicsDiagnosticTiming m_diagnosticApply;
    GraphicsDiagnosticTiming m_diagnosticLiveAnalysis;
    GraphicsDiagnosticTiming m_diagnosticLiveAnalysisGui;
    quint64 m_liveAnalysisRequests = 0;
    quint64 m_liveAnalysisSkipped = 0;
    quint64 m_diagnosticEpoch = 0;
    std::uint64_t m_liveFrameCoalescedBaseline = 0;

    /** Worker-thread ingress calls in flight; guarded by m_ingressMutex. */
    mutable std::size_t m_activeIngressCalls = 0;
    /** Set once by the destructor; guarded by m_ingressMutex. */
    bool m_presentationDestroying = false;
    std::shared_ptr<graphics::PresentationPaintCounters> m_paintCounters;
    /**
     * Admission state, wake flags and presentation statistics. Declared last
     * so it is destroyed first; the destructor has already released every
     * worker and asserts that shutdown ran.
     */
    std::unique_ptr<graphics::presentation::PresentationScheduler> m_presentationScheduler;
    QHash<QString, std::size_t> m_resourceSourceSlots;
    QHash<QString, std::size_t> m_pendingResourceSourceSlots;
};
