#pragma once

struct GraphicsViewerPreparedRange;
struct GraphicsViewerPreparedDrawPayload;
struct GraphicsViewerPreparedPointCloudDraw;
struct GraphicsViewerRangeTopology;
struct GraphicsSaveSnapshot;
#include "graphics/plot/PlotInteractionState.h"

#include "GraphicsEngineExport.h"

/**
 * @file GraphicsViewer.h
 * @brief Public QWidget API for multimodal 2D/3D visualization.
 *
 * Stores external input as scene state and routes Image2D/Range2D to the 2D
 * backend, while Surface3D/PointCloud3D go to the 3D backend.
 */

#include "GraphicsPresentation.h"
#include "GraphicsPresentationConfig.h"
#include "GraphicsViewerTypes.h"
#include "GraphicsDiagnostics.h"
#include "GraphicsFrameContext.h"
#include "GraphicsSceneTypes.h"
#include "data/GraphicsReferencePlane.h"
#include "engine/analysis/AnalysisResultStore.h"
#include "engine/analysis/AnalysisSourceResolver.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/RoiRepository.h"
#include "engine/analysis/MeasurementSnapshot.h"
#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/range/GeometryRangeBuilder.h"
#include "engine/backends/MultiSourceImageBackend.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "graphics/data/ScreenProjection.h"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QThreadPool>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QWidget>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <unordered_map>

class QAction;
class QEvent;
class QStackedLayout;
class QSplitter;
class GraphicsEngineChrome;
class GraphicsViewportOverlay;
class GraphicsSaveCoordinator;
struct GraphicsViewerFileService;
class AnalysisPanelManager;
class GraphicsSettingsPanel;
class PlotViewWidget;
class View3DBackend;
class ImageViewWidget;

namespace graphics
{
class PresentationPaintCounters;
}

enum class GraphicsRangeProjectionError
{
    None, NoGeometry, InvalidGrid, Busy, Empty, SourceChanged, Failed,
    /** The presentation queue is temporarily full; the projection may be retried. */
    Capacity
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
struct PresentationItem;
struct PresentationRequest;
struct PresentationDocumentRoot;
}

/** Outcome of one exact presentation-target observation. */
enum class GraphicsRenderResult
{
    Painted2D, Rendered3D, Superseded, SkippedHidden, Cancelled, StaleTarget
};

using GraphicsRenderObserver = std::function<void(GraphicsRenderResult)>;

/**
 * Opaque value captured on the GUI thread from the exact page or 3D backend,
 * view generation and installed or reserved conversion serial. It is only
 * meaningful to the viewer that produced it.
 */
class GraphicsPresentationTarget final
{
public:
    GraphicsPresentationTarget() = default;

private:
    friend class GraphicsViewer;
    enum class Kind { Image, View3D };
    Kind m_kind = Kind::Image;
    QString m_pageId;
    std::uint64_t m_serial = 0;
    std::uint64_t m_viewGeneration = 0;
};

/**
 * @brief Top-level widget for multimodal 2D and 3D visualization.
 *
 * @details Combines the lightweight image backend and the 3D backend under
 *          one shared chrome and exposes only a sensor-neutral public API.
 *
 * @par Destroying the viewer from a callback
 * A host may delete the viewer synchronously only on the GUI thread, only while
 * the viewer is not already being destroyed, and only from these callback points:
 * a frame terminal callback (`GraphicsSubmitOptions::onOutcome`) delivered on the
 * GUI thread, `primaryFrameCommitted`, `detachedViewEmptied` and the
 * `DetachedViewPlacement` callback. The viewer stops touching itself after each of
 * them and still delivers every pending frame terminal exactly once. A terminal
 * callback that runs on a worker thread (a `Superseded` ticket displaced by a
 * worker submission, or a cancellation during a worker-requested shutdown) must
 * not touch widgets; it requests disposal on the GUI thread instead (for example
 * the thread-safe `deleteLater()`). Every other signal
 * (progress, display-mode, option and request notifications such as
 * `longTaskStarted`, `longTaskFinished`, `displayModeChanged` or
 * `displayOptionsApplied`) may be emitted from inside rendering or Qt widget
 * event delivery; a host that wants to dispose the viewer from one of them must
 * use `deleteLater()`.
 */
class GRAPHICSENGINE_EXPORT GraphicsViewer final : public QWidget
{
    Q_OBJECT

public:
    using Image = GraphicsImage;

    /**
     * @brief True when the selected 3D renderer requires QOpenGLWidget composition.
     * @details Hosts may query before their first window is shown or a Viewer exists.
     * The answer includes the startup selector's fallback, stays fixed for the
     * process, and only describes this Viewer, not other OpenGL users in the host.
     */
    [[nodiscard]] static bool requiresOpenGLWidgetComposition();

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
     * @brief Sets the default QSurfaceFormat from the QVTK default without installing logging.
     *
     * @details Pure format configuration with no QApplication-dependent resources, so a host
     *          can call it before constructing QApplication (required for the requested
     *          profile on some platforms). The format explicitly requests the sRGB color
     *          space so every surface created from the default carries the same color-space
     *          metadata; leaving it unspecified let surfaces created before and after a
     *          monitor migration be tagged inconsistently, which presented as intermittent
     *          whole-window brightness flashes (#749).
     */
    static void configureDefaultSurfaceFormat();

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
     * Worker-thread calls to the presentation ingress API (`setFrame()`,
     * `clearData()`, `beginPresentationShutdown()`, `presentationStats()`, and
     * `resetPresentationStats()`) that entered before destruction return
     * safely; blocked Ordered producers are released and return `ShuttingDown`.
     * Calls that start after destruction begins are refused.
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

    /**
     * @brief Host placement callback for a GE-created detached view (#844).
     * @details Receives the new detached `GraphicsViewer` (already hosting the
     *          detached tab) and its title. Returning true transfers widget
     *          ownership to the host (for example an MDI shell); returning
     *          false refuses placement, and GE restores the exact tab to the
     *          originating viewer and deletes the detached view.
     */
    using DetachedViewPlacement = std::function<bool(GraphicsViewer* view, const QString& title)>;
    /** @brief Opts this originating viewer into per-tab Detach/Close (#844).
     *  @details Host opt-in on a non-detached viewer; an empty placement disables
     *          the per-tab Detach and Close affordances entirely, leaving other
     *          viewers (script output, detached views) unchanged. GUI thread only. */
    void setDetachedViewPlacement(DetachedViewPlacement placement);
    /** @brief True while this viewer is a detached view hosting a transferred tab (#844). */
    [[nodiscard]] bool isDetachedView() const noexcept { return m_authoritativeOwner != nullptr; }
    /** @brief Moves this detached view's tab back to its Authoritative Source Owner (#844).
     *  @details Allowed even when the owner currently has zero or one attached tabs.
     *          The tab is appended at the end of the owner's strip user order
     *          (owner decision 2026-12-11; no remembered relative position).
     *          On failure the tab stays intact in this detached view. GUI thread only. */
    bool attachBack();
    /**
     * @brief Drags this detached view's tab over its originating viewer's strip (#890, Option B).
     * @details Owner-approved minimal host seam: the host forwards title-bar
     *          drag-move positions while the user drags a detached shell. Only
     *          the authoritative owner in a visible, non-minimized, Tabs,
     *          non-viewport-only window whose reservation for this exact tab is
     *          still valid can accept; the pointer must be in the owner's
     *          bottom strip band (the strip itself widened by 12px, or the
     *          36px above the status bar while a 0/1-tab strip is hidden), the
     *          upper viewport canvas never qualifies. Inside the band a faded
     *          ghost preview tab appears/moves at the computed drop index and
     *          true is returned; outside or ineligible the ghost is cleared
     *          and false is returned. Works for every detached tab kind (2D
     *          Image, Range, and 3D-only PointCloud/Surface) from the hosted
     *          tab's source-slot identity. GUI thread only.
     */
    bool updateAttachDrag(const QPoint& globalPos);
    /**
     * @brief Drops this detached view's tab into the originating strip (#890).
     * @details Recomputes eligibility and the exact drop index from
     *          @p globalPos, clears the ghost, then transfers the exact tab
     *          into `attachDataTabAt(insertIndex)` (zero-copy, state
     *          preserving, same seam as `attachBack()`). On failure the tab is
     *          restored at its original detached index without emitting
     *          `detachedViewEmptied` and false is returned; on success
     *          `detachedViewEmptied` is the last action. GUI thread only.
     */
    bool finishAttachDrag(const QPoint& globalPos);
    /**
     * @brief Cancels an active attach drag (#890).
     * @details Clears this view's ghost on the originating viewer, if any;
     *          the tab stays in this detached view. Safe to call when no drag
     *          is active, and from the destructor. GUI thread only.
     */
    void cancelAttachDrag();
    /** @brief Retires this detached view's tab without attaching back (#844).
     *  @details The closed role is recorded on the owner, so only data newly
     *          accepted after this close recreates the tab. GUI thread only. */
    void closeDetachedView();

    void loadFile(const QString& filePath);

    /** Reports whether the active cohort contains explicit geometry. GUI thread only. */
    [[nodiscard]] bool canProjectRange() const noexcept;
    /** Copies matching geometry metadata and bounds once for a settings editor. */
    [[nodiscard]] std::optional<GraphicsRangeProjectionSource> rangeProjectionSource() const;
    /** Creates an organized range from the selected geometry off the GUI thread. */
    QFuture<GraphicsRangeProjectionResult> projectRange(const GeometryRangeBuilder::ProjectionOptions& options);

    /**
     * @brief Replaces one source's complete payload through the configured ingress.
     *
     * @details The only external frame-data ingress. `options.source` names the
     *          source (null selects the implicit source); the options may fence
     *          the producer route and the committed source revision and observe
     *          the ticket's single terminal outcome. A GUI-thread call never
     *          blocks its own event loop. When ingress is not paused it applies
     *          the pending backlog and this frame before return. While paused it
     *          applies nothing synchronously: it is admitted and applied later
     *          (LatestOnly slot, or Ordered with a free FIFO credit) or returns
     *          `RejectedCapacity` when the FIFO or byte cap is full. A
     *          worker-thread call returns after admission only (it does not wait
     *          for paint), and may wait for a FIFO credit under the Ordered
     *          policy. A conditional request (`expectedRevision`) and a request
     *          on an active stepped route never coalesce.
     * @param frame Complete replacement payload of the source.
     * @param options Optional source, fences and terminal observer.
     * @return The admission result. Display-only callers may ignore it.
     */
    GraphicsSubmitResult setFrame(GraphicsFrame frame, GraphicsSubmitOptions options = {});
    /** @brief Resolves a normalized registered source ID to its current binding; any thread.
     *  An empty ID returns the implicit binding; an unknown name fails.
     */
    [[nodiscard]] std::optional<GraphicsSourceBinding> sourceBinding(std::string_view sourceId) const;
    /** @brief Copies the registered producer-source topology on the GUI thread. */
    [[nodiscard]] std::vector<GraphicsSourceDescriptor> sources() const;
    /** @brief Replaces the fixed source registry used by source-aware presentation ingress.
     *  Every older binding becomes stale, even for an identical source ID. GUI thread only.
     *  @return false when refused, or when a callback run by the old topology's teardown
     *          (withdrawal completion, Detached GV retirement) re-entered with a newer
     *          clear, replacement or frame commit; that newer state stands and nothing
     *          of this replacement is registered.
     */
    bool setSources(std::vector<GraphicsSourceDescriptor> sources);
    /**
     * @brief Registers one additional source with a fresh never-reused incarnation. GUI thread only.
     * @details Creates no reserved tab and does not change the visible selection, the
     *          image backend topology, other sources or detached views; the source's
     *          first committed frame materializes its tabs. Returns nullopt when refused,
     *          while shutting down, or on a detached view.
     */
    [[nodiscard]] std::optional<GraphicsSourceBinding> addSource(GraphicsSourceDescriptor source);
    /**
     * @brief Retires one exact dynamic source and all its live views. GUI thread only.
     * @details Cancels only that source's pending presentation items, releases its
     *          retained ledger accounting, retires its attached and detached tabs
     *          through the two-phase retirement path and repairs selection. Does not
     *          emit `sourceViewsClosed`. Returns false for a stale or invalid binding.
     */
    bool removeSource(GraphicsSourceBinding binding);
    /**
     * @brief Updates a source title and refreshes its attached and detached tab titles.
     * @details Slot 0 accepts an empty title to clear its override; a registered source
     *          falls back to its source ID for an empty title. Bindings, frames and tabs
     *          stay intact. GUI thread only. Returns false for a stale binding or on a
     *          detached view.
     */
    bool setSourceTitle(GraphicsSourceBinding binding, const QString& title);
    /**
     * @brief Returns this viewer when it has attached tabs for `binding`, otherwise the
     *        first live detached view hosting a tab of that source, or null. GUI thread only.
     */
    [[nodiscard]] GraphicsViewer* hostViewerForSource(GraphicsSourceBinding binding) const noexcept;
    /** @brief Returns all live tab/page IDs of `binding`, including attached and live detached tabs. GUI thread only. */
    [[nodiscard]] QStringList pageIdsForSource(GraphicsSourceBinding binding) const;
    /**
     * @brief Returns the view state of one source without changing the active visible tab.
     * @details Returns nullopt for a stale binding; delegates to a detached host when the
     *          source is detached-only, filters the active viewer state when `binding` is
     *          active on this viewer, and synthesizes source-local state when it is attached
     *          but inactive. GUI thread only.
     */
    [[nodiscard]] std::optional<GraphicsViewState> viewStateForSource(GraphicsSourceBinding binding) const;
    /**
     * @brief Activates the first attached tab of `binding` on this viewer. GUI thread only.
     * @details A no-op returning true when the source's first tab is already active on
     *          this viewer; returns false when this viewer has no attached tab for it.
     */
    bool activateSource(GraphicsSourceBinding binding);
    /** @brief Shares the active source's last committed immutable root without copying its payload.
     *  @note GUI-thread only. Empty before data arrives or after clear.
     */
    [[nodiscard]] std::optional<GraphicsSourceSnapshot> activeSourceSnapshot() const;
    /** @brief Shares one source's last committed immutable root; empty for a stale or empty binding. GUI thread only. */
    [[nodiscard]] std::optional<GraphicsSourceSnapshot> sourceSnapshot(GraphicsSourceBinding binding) const;
    /** @brief Shares every populated source root in descriptor order plus the active key. GUI thread only. */
    [[nodiscard]] GraphicsSceneSnapshot sceneSnapshot() const;
    /** Selects a resource by its qualified key; a stale binding or unknown resource selects nothing. */
    bool setActiveFrameResource(const GraphicsResourceKey& key);
    [[nodiscard]] std::optional<GraphicsResourceKey> activeFrameResource() const;
    /**
     * @brief Activates or retires the finite stepped route of a source before it begins. Any thread.
     * @details While active, a request whose route token matches takes the
     *          non-coalescing Ordered lane. The host activates it at the start of
     *          stepped acquisition and retires it after the last terminal receipt.
     */
    void setSteppedRoute(GraphicsSourceBinding source, const GraphicsPresentationRouteToken& token, bool active);
#ifdef GRAPHICSENGINE_TESTING
    /** Test-only: true while a range-derived 3D build has not been rendered yet. */
    [[nodiscard]] bool derivedBuildInFlightForTest() const { return derivedBuildInFlight(); }
#endif
    /** @brief Captures the exact page or backend, view generation and conversion serial of a committed resource. GUI thread only. */
    [[nodiscard]] std::optional<GraphicsPresentationTarget> presentationTarget(
        GraphicsSourceRevision revision, const GraphicsResourceKey& key) const;
    /**
     * @brief Observes one exact target without blocking. GUI thread only.
     * @return False when the target is already stale; the observer then runs once with `StaleTarget`.
     */
    bool observePresentation(GraphicsSourceRevision revision, const GraphicsPresentationTarget& target,
                             GraphicsRenderObserver observer);

    /** Stops new submissions and releases workers waiting for presentation. */
    void beginPresentationShutdown();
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
    /** @brief Copies live-binding state whose owning tab belongs to `binding`, across attached and detached hosts. GUI thread only. */
    [[nodiscard]] QJsonArray liveAnalysisBindingsForSource(GraphicsSourceBinding binding) const;
    /** @brief Changes an exact existing binding through the same command as GUI controls. Returns false for missing/unavailable bindings. */
    bool setLiveAnalysisBinding(const QUuid& bindingId, bool live);
    /** @brief Samples CPU payload metadata and bounded timing; empty when disabled. GUI thread only.
     * @note Excludes GPU memory, allocator overhead, image staging, and transient peaks.
     */
    [[nodiscard]] QJsonObject diagnosticSnapshot() const;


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
     * @brief Removes all scene data. GUI thread only.
     * @note Queued, pending and claimed work is cancelled by a scene barrier; a
     *       worker blocked on credit is admitted in the post-clear epoch. A host
     *       on another thread posts one generation-fenced control intent to the
     *       GUI thread instead of calling this directly.
     */
    void clearData();

    /**
     * @brief Resets the active backend's camera (3D) or zoom and fit state (2D).
     * @note On a hidden viewer this first renders the latest committed state, as viewState() does.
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

    /** @brief Emphasis of a message published through the viewport overlay. */
    enum class ViewportMessageKind
    {
        Info,
        Warning,
        Error
    };

    /**
     * @brief Shows a short-lived engine message in the viewport overlay bubble.
     *
     * @details One bubble serves every display mode and takes precedence over
     *          the pointer readout until cleared. Save progress uses the same
     *          surface; consumers can publish their own info or error text.
     */
    void showViewportMessage(const QString& text, ViewportMessageKind kind = ViewportMessageKind::Info);
    /** @brief Clears the viewport message and restores the pointer readout. */
    void clearViewportMessage();
    /**
     * @brief Suppresses or restores long-task busy indicators on the viewport overlay.
     * @details Consumers streaming live 3D frames suppress per-frame spinner flicker
     *          and forced synchronous overlay repaints while still receiving
     *          `longTaskStarted` / `longTaskFinished`. Save progress and explicit
     *          viewport messages are unaffected.
     */
    void setLongTaskOverlaySuppressed(bool suppressed);
    /** @brief Returns whether long-task busy badges are currently suppressed on the viewport overlay. */
    [[nodiscard]] bool isLongTaskOverlaySuppressed() const noexcept { return m_longTaskOverlaySuppressed; }

    /** @brief Returns the active display mode. */
    [[nodiscard]] GraphicsDisplayMode displayMode() const noexcept;

    /** @brief Returns the RangeFrame channel shown by the 2D range view. */
    [[nodiscard]] RangeFrameChannel activeChannel() const noexcept;

    /** @brief Copies GUI-thread view selection and availability from the actual selected scene aliases.
     * @note On a hidden viewer an explicit query first renders the deferred latest committed state
     *       (active 2D page, 3D payload, pending reset); hidden commits alone never render.
     */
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
    /** @brief Copies retained results whose source provenance names `binding`, in publication order. GUI thread only. */
    [[nodiscard]] QVector<AnalysisResultPtr> analysisResultsForSource(GraphicsSourceBinding binding) const;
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

    /**
     * @brief Compares the currently picked calibrated Range sample to an oriented plane.
     * @note GUI thread only. The plane belongs to the picked Range resource, not other sources.
     * The native Viewer displays deviation in mm, following only submitted samples.
     * Pass nullopt to clear. Returns false on unsupported backends or when setting a
     * plane without a valid physical Range pick; the previous plane is then unchanged.
     */
    bool setRangeInspectionReferencePlane(std::optional<GraphicsReferencePlane> plane);
    /** @brief Selects a populated page in the current 2D mode through the owning backend's tab/grid path. */
    bool setActive2DSource(const QString& pageId);
    /** @brief Changes Tabs/Grid only when the existing multiple-source control is available. */
    bool setSourceLayout(GraphicsSourceLayout layout);

    /** Sets the consumer-owned acquisition binding and its initial request. GUI thread only. */
    void setFrameResourceBinding(bool applicable, std::uint64_t bindingGeneration,
        std::optional<std::uint64_t> peerEpoch, std::uint32_t initialCapacity = 16U);

    /** Updates resource readback if the observation matches the current binding and request. GUI thread only. */
    bool setFrameResourceSnapshot(const GraphicsFrameResourceSnapshot& snapshot);

signals:
    /** Reports the committed scene of a successfully opened file after its data commit; a hidden viewer renders it when shown. */
    void fileFrameDisplayed(GraphicsSceneSnapshot scene);
    /** Emitted after the data transaction that replaced the primary source, changed the active selection or cleared the scene; not a paint signal. */
    void primaryFrameCommitted(GraphicsPrimaryCommit commit);
    /** A user chose Open and the committed file contains explicit 3D geometry without a range; names its committed revision. */
    void rangeProjectionRequested(GraphicsSourceRevision revision);
    /**
     * @brief Reports display options accepted by the visible settings panel.
     * @details Emitted on the GUI thread after all display, range, surface, and
     *          point-cloud options have been applied. The value is a snapshot;
     *          programmatic setDisplayOptions() calls do not emit this signal.
     */
    void displayOptionsApplied(GraphicsDisplayOptions options);
    /** Reports a changed acquisition capacity committed through the settings Apply action. */
    void frameResourceRequestApplied(GraphicsFrameResourceRequest request);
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
     *          nor `longTaskFinished`. Save stores the data itself and never
     *          captures the rendered viewport.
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
    /**
     * @brief Reports that a detached view stopped hosting any tab (#844).
     * @details Emitted exactly once per transition to zero hosted tabs: after a
     *          successful `attachBack()`, `closeDetachedView()`, source
     *          withdrawal or kind change, owner clear/topology replacement, or
     *          owner teardown. It never fires while the view still hosts a tab.
     *          Safe to delete the view with `deleteLater()` from a slot.
     */
    void detachedViewEmptied();
    /**
     * @brief Reports that a user Close retired the last live view of a source.
     * @details Emitted on the originating viewer after an attached or detached
     *          Close leaves `binding` with no attached and no detached tabs. It is
     *          never emitted by `removeSource()`, `clearData()`, `setSources()` or
     *          teardown, nor by closing one tab of a source while a sibling tab
     *          remains attached or detached.
     */
    void sourceViewsClosed(GraphicsSourceBinding binding);
    /**
     * @brief Reports a changed title of one tab hosted by a detached view.
     * @details Emitted on the detached viewer when its hosted tab title changes,
     *          for example after `setSourceTitle()` or a commit that changes the
     *          resource display name.
     */
    void detachedTabTitleChanged(const QString& title);

protected:
    bool event(QEvent* event) override;
    /** Renders the latest committed state once if work was deferred while hidden. */
    void showEvent(QShowEvent* event) override;
    /** Stops render work and releases render-paced scheduling; committed data is kept. */
    void hideEvent(QHideEvent* event) override;

private:
    struct LiveAnalysisBinding;
    struct LiveBindingEpochs;

    friend class GraphicsEngineFrameRoutingTests;
    /** @brief Drops scene payload aliases and fences loads; sources and their topology stay registered.
     *  With `preserveDynamic`, live dynamic slots keep their roots, pages and committed revisions.
     *  Returns false when a page-withdrawal completion callback destroyed this viewer or a
     *  reentrant replacement/clear/load overtook this reset; callers must return immediately
     *  without touching members or mutating the newer configuration (liveness is not validity). */
    bool resetScenePayload(bool preserveDynamic = false);

    /** Anchor kind of one logical data tab; identity is (binding, anchorKind, resourceId). */
    enum class DataTabAnchorKind
    {
        Image,
        Range,
        PointCloud,
        Surface
    };

    /**
     * One materialized logical data tab of one source. The page ID is the opaque tab ID
     * (`page.<slot>.<serial>`), created once when the tab first appears and never reused;
     * it never encodes the resource ID or the shape of the source, so it survives every
     * revision of that resource. Image/Range tabs also own a 2D backend page; 3D tabs
     * carry saved 3D presentation state and bind to the host's single 3D backend.
     */
    struct PageEntry
    {
        QString pageId;
        QString title;
        std::string resourceId;
        std::string displayName;
        std::string groupId;
        DataTabAnchorKind anchorKind = DataTabAnchorKind::Image;
        bool range = false;
        /** Authoritative source revision forwarded to this page by its latest commit. */
        std::uint64_t committedRevision = 0;
        std::uint64_t tabGeneration = 0;
        std::uint64_t hostBindingGeneration = 0;
        /** Viewer-local monotonic fence mirrored into GraphicsPresentationTarget::m_viewGeneration. */
        std::uint64_t targetFenceToken = 0;
        GraphicsDisplayMode displayMode = GraphicsDisplayMode::Image2D;
        std::optional<GraphicsDisplayMode> tabModePreference;
        RangeFrameChannel activeChannel = RangeFrameChannel::Range;
        /** True once a settings edit targeted this tab; uncustomized tabs follow the host seed. */
        bool presentationCustomized = false;
        GraphicsDisplayOptions visualOptions;
        RangeImageDisplayOptions rangeDisplayOptions;
        SurfaceAppearance surfaceAppearance;
        PointCloudAppearance pointCloudAppearance;
        std::optional<GraphicsCameraState> saved3DCamera;
        std::optional<InitialView3D> saved3DInitialView;
        std::optional<GraphicsScreenProjection::Transform> saved3DScreenProjection;
        /** Resolved cohort binding of this tab inside its source root. */
        std::string imageResourceId;
        std::string rangeResourceId;
        std::string pointCloudResourceId;
        std::string surfaceResourceId;
    };

    /** One GUI-owned source: binding, descriptor, committed root and installed pages. Slot 0 is the implicit source. */
    struct SourceSlot
    {
        GraphicsSourceBinding binding;
        GraphicsSourceDescriptor descriptor;
        QString id;
        QString title;
        /** False for a retired dynamic slot kept as an inactive placeholder. */
        bool active = true;
        /** True for a source added and retired through addSource()/removeSource(). */
        bool dynamic = false;
        std::uint64_t revision = 0;
        std::shared_ptr<const GraphicsFrame> root;
        std::size_t producerSlot = static_cast<std::size_t>(-1);
        /** Tabs of this source's current root, in image, range, point-cloud, surface order. */
        std::vector<PageEntry> pages;
        /**
         * Retained non-anchor cohort representatives keyed by (groupId, anchor-kind value):
         * sole-of-kind 3D resources bound into a 2D tab's cohort without their own tab.
         */
        std::map<std::pair<std::string, int>, std::string> cohortRepresentatives;
        /** (anchor-kind value, resourceId) roles of independently materialized tabs closed by the user,
         *  mapped to the latest scheduler admission sequence at close time: only a commit whose
         *  admission sequence is newer may recreate the tab (#844 close/commit ordering fence). */
        std::map<std::pair<int, std::string>, std::uint64_t> closedIndependentRoles;
        /** Tab pre-registered by the topology for the source's first page; consumed when that page appears. */
        QString reservedPageId;
    };

    /**
     * @brief One logical data tab detached from its departing Presentation Host (#854 F3).
     * @details Move-only transfer unit of the internal `takeDataTab`/`attachDataTab` seam:
     * it carries the tab entry verbatim (identity, mode/preference, channel, visual and
     * range options, appearances, saved 3D camera state and resolved cohort, with the
     * already-bumped `hostBindingGeneration`), the zero-copy shared source root and
     * revision, the optionally reparented 2D page, the open analysis result IDs and the
     * captured Live-binding metadata. It is internal state only; no public ABI exposes it.
     */
    struct DetachedDataTab
    {
        /** Metadata of one Live binding captured before its views closed on the departing host. */
        struct TransferredLiveBinding
        {
            QUuid bindingId;
            bool live = false;
            bool statistics = false;
            AnalysisMode mode = AnalysisMode::Histogram;
            AnalysisRegionKey regionKey;
            QString fieldId;
            QVector<QString> fieldIds;
            std::uint64_t requestGeneration = 0;
        };

        QPointer<GraphicsViewer> authoritativeOwner;
        GraphicsSourceBinding sourceBinding;
        GraphicsSourceDescriptor sourceDescriptor;
        std::shared_ptr<const GraphicsFrame> root;
        std::uint64_t sourceRevision = 0;
        PageEntry tabEntry;
        std::optional<MultiSourceImageBackend::DetachedImagePage> imagePage;
        QVector<QUuid> openAnalysisResultIds;
        QVector<TransferredLiveBinding> liveBindings;

        DetachedDataTab() = default;
        ~DetachedDataTab();
        DetachedDataTab(const DetachedDataTab&) = delete;
        DetachedDataTab& operator=(const DetachedDataTab&) = delete;
        DetachedDataTab(DetachedDataTab&& other) noexcept;
        DetachedDataTab& operator=(DetachedDataTab&& other) noexcept;

    private:
        /** Clears an orphaned owner binding when this held tab was never attached. */
        void releaseAbandonedTab() noexcept;
    };
    using SchedulerItem = graphics::presentation::PresentationItem;
    [[nodiscard]] SourceSlot* slotFor(const GraphicsSourceBinding& binding) noexcept;
    [[nodiscard]] const SourceSlot* slotFor(const GraphicsSourceBinding& binding) const noexcept;
    /** Resolves (and caches) the producer counter slot of one source on the cold path. */
    std::size_t producerSlotOf(SourceSlot& slot);
    /** Number of active registered sources excluding the implicit slot. */
    [[nodiscard]] std::size_t activeRegisteredSourceCount() const noexcept;
    /** First live detached view hosting a tab of `binding`, or null. */
    [[nodiscard]] GraphicsViewer* detachedHostForBinding(GraphicsSourceBinding binding) const noexcept;
    /** Page ID of one resource of one source, or empty when no page is installed; never allocates. */
    [[nodiscard]] QString pageIdOf(const SourceSlot& slot, QStringView resourceId) const;
    [[nodiscard]] QString pageIdOf(const SourceSlot& slot, const std::string& resourceId) const;
    /** Creates the next never-reused page ID of one source (cold path: page creation only). */
    [[nodiscard]] QString newPageId(const SourceSlot& slot);
    /** Display title of one page (cold path: page creation and topology change only). */
    [[nodiscard]] QString pageTitle(const SourceSlot& slot, const GraphicsFrame& root,
                                    const std::string& resourceId, const std::string& displayName) const;
    /** Validates a topology (non-empty unique trimmed IDs, unique indices) without changing any state. */
    [[nodiscard]] static bool validateSources(const std::vector<GraphicsSourceDescriptor>& sources,
                                              std::vector<QString>& ids, QHash<QString, QString>& titles);
    /**
     * Replaces the registered topology: new incarnations, fresh slots and reserved tabs. Drops the
     * visible payload and selection. Returns false, with the topology unchanged, during shutdown.
     */
    bool replaceTopology(const std::vector<GraphicsSourceDescriptor>& sources, const std::vector<QString>& ids,
                         const QHash<QString, QString>& titles, std::vector<SchedulerItem>& cancelled);
    /** Releases the Live pacing wait once the exact committed resource is painted or rendered. */
    void observeCommitted(GraphicsSourceRevision revision, GraphicsResourceKey key, std::function<void()> done);
    /** Reconciles one source's page identities with its committed root: warm reuse or cold adopt/withdraw.
     *  Returns true when the attached-tab set, titles, or resolved 2D eligibility changed
     *  (cold path); a warmed same-shape commit returns false and allocates nothing.
     *  Returns nullopt when a phase-B withdrawal callback destroyed this host or replaced
     *  the topology: the caller must abort the commit chain without touching the slot. */
    std::optional<bool> reconcileSourcePages(SourceSlot& slot, std::uint64_t admissionSequence);
    /** Seeds a fresh tab entry's presentation state from the host defaults. */
    void seedTabState(PageEntry& entry, DataTabAnchorKind anchorKind) const;
    /** Copies tab-local visual fields (never host ingress/pacing) between option sets. */
    static void copyTabVisualFields(GraphicsDisplayOptions& target, const GraphicsDisplayOptions& source);
    /** Writes the Presentation Host mirrors into the active tab entry. */
    void syncActiveTabState(bool presentationCustomized = false);
    /** Snapshots the 3D camera/projection of the active tab when it shows a populated 3D scene. */
    void saveActiveTabCameraState();
    /** Loads one tab's state into the Presentation Host mirrors and applies it to the backends. */
    void loadTabState(PageEntry& entry);
    /** Saves the outgoing active tab and loads the incoming one; a no-op for the current tab. */
    void switchActiveTab(SourceSlot& slot, const QString& tabId);

    /** Source-qualified 2D target key of one Grid claim (#854 F2b, D-854-4). */
    struct GridTargetKey
    {
        GraphicsSourceBinding binding;
        bool isRange = false;
        std::string resourceId;
        [[nodiscard]] friend bool operator==(const GridTargetKey& left, const GridTargetKey& right)
        {
            return left.binding == right.binding && left.isRange == right.isRange
                && left.resourceId == right.resourceId;
        }
        [[nodiscard]] friend bool operator<(const GridTargetKey& left, const GridTargetKey& right)
        {
            if (left.binding.slot != right.binding.slot) return left.binding.slot < right.binding.slot;
            if (left.binding.incarnation != right.binding.incarnation)
                return left.binding.incarnation < right.binding.incarnation;
            if (left.isRange != right.isRange) return left.isRange < right.isRange;
            return left.resourceId < right.resourceId;
        }
    };
    /** Deterministic 2-pass Grid claim of one participating tab (#854 F2b). */
    struct GridClaim
    {
        QString tabId;
        GridTargetKey target;
        /** 2D display mode that renders the claimed target. */
        [[nodiscard]] GraphicsDisplayMode mode() const noexcept
        {
            return target.isRange ? GraphicsDisplayMode::Range2D : GraphicsDisplayMode::Image2D;
        }
    };
    /**
     * @brief Recomputes deterministic 2-pass Grid claims over all attached tabs.
     * @details Pass 1: 2D-anchored tabs claim their own anchor. Pass 2: 3D-anchored
     * tabs in stable strip order claim their first unclaimed cohort 2D target
     * (Image2D before Range2D). Runs only on topology/eligibility/strip-order
     * changes signalled by page reconciliation, never on selection alone.
     */
    void recomputeGridClaims();
    /** Pushes attached tabs, active tab and claimed Grid cells to the image backend. */
    void syncAttachedTabStrip();
    /**
     * @brief Applies a user strip reorder reported by the image backend (#843).
     * @details Only currently attached tab IDs are kept, in reported order;
     *          the result becomes this host's user order for strip and Grid.
     */
    void applyAttachedTabReorder(const QStringList& tabIdsInOrder);
    /**
     * @brief Attached tab IDs in effective strip order (#843).
     * @details User-ordered tabs first (in `m_userTabOrder`), then every other
     *          attached tab in materialization (slot page) order. A tab
     *          recreated after Close therefore follows the existing layout
     *          ordering among unordered tabs, appended after ordered ones.
     */
    [[nodiscard]] QStringList userOrderedAttachedTabIds() const;
    /** Attached (slot, entry) pairs in effective strip order; see userOrderedAttachedTabIds(). */
    [[nodiscard]] std::vector<std::pair<const SourceSlot*, const PageEntry*>> userOrderedTabEntries() const;
    /** Recomputes effective presentation from preference, eligibility and compatibility. */
    void updateEffectiveSourceLayout();
    /** Applies a changed effective layout to the backend (no preference write). */
    void syncEffectiveLayoutToBackend();
    /** True when the active tab's current representation matches its Grid claim. */
    [[nodiscard]] bool gridSelectionCompatible() const;
    /** Borrowed Grid claim of one tab, or null; never copies the claim on the warm path. */
    [[nodiscard]] const GridClaim* claimForTab(const QString& tabId) const;
    [[nodiscard]] bool hostSourceLayoutAvailable() const noexcept
    {
        return !m_viewportOnly && m_gridEligibleCount >= 2;
    }
    /** Writes the stored layout preference (explicit user/API choice only) and applies it. */
    void applySourceLayoutPreference(GraphicsSourceLayout layout);
    /** Restores the active tab's saved mode/channel/camera after leaving effective Grid. */
    void restoreActiveTabSavedPresentation();
    /** Activates a Grid cell's tab for chrome without mutating any tab's saved state. */
    void lightActivateGridClaim(const GridClaim& claim);
    /** Activates an attached tab by opaque tab ID (tab-strip click, #854 F2b). */
    void activateLogicalTab(const QString& tabId);
    /**
     * @brief Re-evaluates Grid fallback/displacement after a topology-changing commit.
     * @details Runs after ordinary selection maintenance: eligibility loss falls
     * back to Tabs, and an active tab that lost its Grid cell moves selection to
     * the claiming (or first) cell without mutating the displaced tab's state.
     */
    void evaluateGridAfterTopology();
    /** Finds a tab entry by opaque tab ID inside one slot, or null. */
    [[nodiscard]] static PageEntry* findTabEntry(SourceSlot& slot, const QString& tabId) noexcept;
    [[nodiscard]] static const PageEntry* findTabEntry(const SourceSlot& slot, const QString& tabId) noexcept;
    /**
     * Resolves the tab owning a resource selection: the exact anchor tab, or for a
     * non-anchor cohort representative the tab whose resolved cohort binds it.
     * Returns the tab ID (empty when none) and the effective resource ID to activate.
     */
    [[nodiscard]] std::pair<QString, QString> resolveTabForResource(const SourceSlot& slot,
                                                                    const QString& resourceId) const;
    /** Resolves one tab's cohort resource IDs inside its slot root (anchor-pinned, rep-aware). */
    [[nodiscard]] std::array<std::string, 4> resolveTabCohort(const SourceSlot& slot, const PageEntry& tab) const;
    /**
     * Retires one live independent tab through the existing two-phase page retirement and
     * records its independent materialization role (#844 seam; no Close UI in F2).
     */
    bool retireClosedIndependentTab(const QString& tabId);
    /**
     * @brief Internal F3 transfer seam: authoritative-owner binding and tab/host tracking.
     * @details A Detached Presentation Host consumes the Authoritative Source Owner's exact
     * shared roots, store and Live transaction through `m_authoritativeOwner`; the owner
     * tracks every detached host and live detached tab so commits forward zero-copy and
     * reconciliation never recreates a tab on the originating host while it is detached.
     * All of these stay private (friend tests only); no public signature changes.
     */
    [[nodiscard]] GraphicsViewer* authoritativeOwner() noexcept;
    [[nodiscard]] const GraphicsViewer* authoritativeOwner() const noexcept;
    [[nodiscard]] bool isDetachedHost() const noexcept { return m_authoritativeOwner != nullptr; }
    [[nodiscard]] AnalysisResultStore& analysisStore() noexcept;
    [[nodiscard]] const AnalysisResultStore& analysisStore() const noexcept;
    [[nodiscard]] int attachedTabCount() const noexcept;
    [[nodiscard]] QSet<QString> attachedTabIds() const;
    [[nodiscard]] GraphicsViewer* hostForTab(const QString& tabId) noexcept;
    [[nodiscard]] const GraphicsViewer* hostForTab(const QString& tabId) const noexcept;
    [[nodiscard]] bool hasDetachedTabsForSlot(const SourceSlot& slot) const noexcept;
    /** Removes one detached host and its tab tracking from the Authoritative Source Owner. */
    void unregisterDetachedHost(GraphicsViewer* host) noexcept;
    /** Registers one host in `m_detachedHosts` exactly once. */
    void registerDetachedHost(GraphicsViewer* host);
    /**
     * @brief Detaches one attached tab intact for transfer to another Presentation Host.
     * @details Refuses on the Originating GV unless it currently has at least two attached
     * data tabs; a Detached GV may always attach back. Snapshots the active tab, bumps its
     * `hostBindingGeneration`, settles departing-host observations and derived builds,
     * fences only this tab's Live/barrier work, extracts the 2D page and closes (without
     * deleting) its analysis views, then repairs selection, strip and Grid claims.
     */
    [[nodiscard]] std::optional<DetachedDataTab> takeDataTab(const QString& tabId);
    /**
     * @brief User-action eligibility seam for Detach (#844, internal only).
     * @details True only on the Originating GV with at least two attached tabs in
     * Tabs mode, not viewport-only, with a visible source strip. The private
     * `takeDataTab` stays available for non-user/internal transfer paths.
     */
    [[nodiscard]] bool canUserDetachDataTab(const QString& tabId) const noexcept;
    /**
     * @brief User-action entry to `takeDataTab` (#844, internal only).
     * @details On a Detached GV this is Attach Back and is not subject to the
     * originating strip/count/Tabs restrictions. On the Originating GV it
     * rechecks `canUserDetachDataTab` at the action boundary before delegating.
     */
    [[nodiscard]] std::optional<DetachedDataTab> takeDataTabForUserAction(const QString& tabId);
    /**
     * @brief Attaches a detached tab to this host (Detach onto a Detached GV, or Attach Back).
     * @details Binds a Detached GV to the tab's Authoritative Source Owner, installs the
     * mirrored source slot with the exact shared root, reparents the 2D page, binds saved
     * 3D state to this host's preinitialized 3D backend, and reprojects the tab's analysis
     * results and Live bindings into this host's panel without copying payloads.
     */
    bool attachDataTab(DetachedDataTab&& detached);
    /**
     * @brief Rollback form of attachDataTab (#890): the tab returns to `userOrderIndex`
     * in this host's effective strip order (clamped; negative appends) instead of the end. Used only to
     * undo a failed Detach or Attach Back; explicit Attach Back keeps appending.
     */
    bool attachDataTabAt(DetachedDataTab&& detached, std::optional<qsizetype> userOrderIndex);
    /**
     * @brief Hosted-tab identity for drag-attach (#890).
     * @details Reads `(pageId, title)` of the first page of the first active
     *          source slot hosted by this detached view (same traversal as
     *          `attachBack()`); every tab kind qualifies. An empty title falls
     *          back to `tr("Tab")` for display only and never rejects.
     */
    [[nodiscard]] bool attachDragIdentity(QString& tabId, QString& title) const;
    /**
     * @brief Originating-viewer eligibility for drag-attach (#890).
     * @details True only for a detached view whose authoritative owner is a
     *          different, visible, non-minimized-window, non-viewport-only,
     *          Tabs-effective viewer still reserving @p tabId for this host.
     */
    [[nodiscard]] GraphicsViewer* attachDragEligibleOwner(const QString& tabId);
    /** @brief Stable per-view ghost owner tag handed to the owner's backend (#890). */
    [[nodiscard]] QString attachDragOwnerTag() const;
    /**
     * @brief Transfers the validated drop after the gesture has cleared its ghost.
     * @details Keeps the temporary tab, exact-index rollback and final empty-host
     *          notification with the Viewer. Uses the drop's existing lifetime
     *          guards across synchronous take/attach callbacks.
     */
    bool transferAttachDragTab(const QPointer<GraphicsViewer>& self,
                               const QPointer<GraphicsViewer>& ownerGuard,
                               const QString& tabId, qsizetype originalIndex, int insertIndex);
    /** Retires this Detached GV's mirrored tabs after authoritative teardown/clear. */
    void handleAuthoritativeTeardown();
    /** Forwards one committed authoritative revision to every Detached GV hosting its tabs. */
    void forwardCommittedRevisionToDetachedHosts(const GraphicsSourceBinding& binding);
    /** Applies one authoritative revision to this Detached GV's mirrored slot (zero-copy). */
    void applyAuthoritativeRevisionToDetachedHost(const GraphicsSourceBinding& binding,
                                                  std::shared_ptr<const GraphicsFrame> root,
                                                  std::uint64_t revision);
    /** Forwards this mirrored slot's payloads to its attached pages by anchor/cohort identity. */
    void forwardPayloadsToMirroredPages(const SourceSlot& slot);
    /** Forwards the slot root payload of one page to its backend page by anchor/cohort identity. */
    void forwardPayloadToSinglePage(const SourceSlot& slot, const PageEntry& entry);
    /**
     * @brief Retires one mirrored tab whose resource was withdrawn or changed kind.
     * @details Two-phase page withdrawal on this host, Live invalidation, owner tracking
     * removal and queued historical-result projection onto the Authoritative Source Owner;
     * no closed-independent materialization role is recorded for a withdrawal.
     */
    bool retireMirroredTabForWithdrawal(const QString& tabId);
    /** Detached Close (#844 seam): retires the tab through this host, records its role on the owner. */
    bool retireDetachedClosedTab(const QString& tabId);
    /**
     * @brief User-action Detach (#844): creates the Detached GV, transfers the exact tab, places it.
     * @details Rechecks placement + `canUserDetachDataTab` at the action boundary. On attach or
     *          placement failure the exact tab is restored to this viewer and the new view deleted.
     */
    bool detachDataTabForUserAction(const QString& tabId);
    /** @brief User-action attached-tab Close (#844): rechecks eligibility, then retires the exact tab. */
    bool closeAttachedTabForUserAction(const QString& tabId);
    /** @brief Emits `detachedViewEmptied()` once when a previously hosting detached view reaches zero tabs. */
    void notifyDetachedViewEmptiedIfNeeded(bool wasDetachedHost);
    /** Ensures a mirrored slot for `binding` exists on this Detached GV and mirrors its header. */
    SourceSlot* ensureMirroredSlot(const GraphicsSourceBinding& binding,
                                  const GraphicsSourceDescriptor& descriptor,
                                  std::shared_ptr<const GraphicsFrame> root, std::uint64_t revision);
    /** Cancels a pending/running derived build belonging to one tab on this host. */
    void cancelDerivedBuildForTab(const QString& tabId);
    /** Restores cleared result IDs on one tab's live plots so panel view closing enumerates them. */
    void restoreLivePlotResultIds(const QString& tabId);
    /** Activates the first remaining tab after a departure, restoring its saved mode. */
    bool activateFirstRemainingTab();
    /** Rebinds captured Live-binding metadata onto bindings recreated by result presentation. */
    void installTransferredLiveBindings(const QString& tabId,
                                        QVector<DetachedDataTab::TransferredLiveBinding>&& captured);
    /** Flushes Live analysis on this host and every registered Detached GV. */
    void flushLiveAnalysisAcrossHosts();
    /** Refreshes Live availability on this host and every registered Detached GV. */
    void refreshLiveAnalysisAvailabilityAcrossHosts();
    /** Settles only pending barrier targets hosted by one Presentation Host. */
    void settleLiveBarrierTargetsForHost(GraphicsViewer* host, bool immediateResumeOnEmpty);
    /** @brief Finds one Live binding in its owning host; the host pointer is returned too. */
    [[nodiscard]] LiveAnalysisBinding* findLiveBinding(const QUuid& bindingId, GraphicsViewer** owningHost) noexcept;
    /** @brief Collects this host (as Authoritative Source Owner) plus its Detached GVs. */
    [[nodiscard]] QVector<GraphicsViewer*> liveParticipantHosts() noexcept;
    [[nodiscard]] bool resultOwnedByAttachedTab(const AnalysisResultPtr& result) const;
    /** @brief Removes one exact result from the authoritative store and closes views everywhere. */
    bool removeAnalysisResultFromAuthoritativeStore(const QUuid& resultId);
    /** Forwards every committed resource payload to its existing page, in image-then-range order. */
    void forwardSourcePagePayloads(const SourceSlot& slot);
    /**
     * Shared Authoritative Source Owner commit step used by both live source commits and
     * document commits: stores the immutable shared root, advances `slot.revision`, notifies
     * the scheduler, reconciles source pages, stamps `PageEntry::committedRevision` before
     * forwarding, forwards every image/range payload, and advances measurement generations.
     * It does not directly read or write `m_activeView`; preserving baseline F1 first-page
     * behavior, `MultiSourceImageBackend` may synchronously emit `activeSourceChanged` during
     * forwarding when no active source is selected yet, reentering `syncActiveViewProjection()`.
     * Returns whether page reconciliation changed the attached-tab topology; grid claims are
     * recomputed only then, never on a warmed same-shape commit. Returns nullopt when a
     * completion-running step destroyed this host or replaced the topology: the slot
     * reference must never be reused and the caller must abort immediately.
     */
    std::optional<bool> commitAuthoritativeSlotRoot(SourceSlot& slot, std::shared_ptr<const GraphicsFrame> root,
                                                    std::uint64_t admissionSequence);
    /**
     * Live-frame Authoritative Source Owner commit wrapper: commits `frame` via
     * `commitAuthoritativeSlotRoot()`, clears a matching `fileOrigin`, records `committed`,
     * and invalidates removed pages' live bindings. Returns the topology-change flag, or
     * nullopt when the commit was aborted by host death or topology replacement.
     */
    std::optional<bool> commitAuthoritativeSourceFrame(SourceSlot& slot, GraphicsFrame&& frame,
                                                       std::optional<GraphicsSourceRevision>& committed,
                                                       std::uint64_t admissionSequence);
    /** Syncs the Presentation Host active-view projection to one slot/resource without committing.
     *  `syncTabStrip` is false only on a warmed commit whose tab set and active tab are unchanged. */
    void syncActiveViewProjection(SourceSlot& slot, const QString& resourceId, bool syncTabStrip = true);
    /** Clears the Presentation Host active-view projection; authoritative source state stays. */
    void clearActiveViewProjection();
    /** Removes one installed page from the image backend and forgets its qualified page key. */
    void withdrawSourcePage(const QString& pageId);
    /** Removes every page of one source from the image backend. */
    void withdrawSourcePages(SourceSlot& slot);
    /** Qualified selection: makes `slot` and `resourceId` the active resource.
     *  `syncTabStrip` is false only on a warmed commit whose tab set and active tab are unchanged. */
    void activateSlotResource(SourceSlot& slot, const QString& resourceId, bool syncTabStrip = true);
    /** Selects the first eligible resource of `slot` in resource order; false when it holds none. */
    bool activateFirstResource(SourceSlot& slot);
    [[nodiscard]] static QString firstResourceId(const GraphicsFrame& root);
    /** Delivers one terminal event outside every lock. */
    void deliverOutcome(SchedulerItem& item, GraphicsFrameOutcome outcome,
                        std::optional<GraphicsSourceRevision> committed = std::nullopt,
                        std::shared_ptr<const GraphicsFrame> root = {});
    /** Claims one admitted item on the GUI thread: validates fences, starts Live pairing or commits.
     *  A `direct` item is the GUI caller's own frame and applies even for a hidden viewer. */
    void claimItem(SchedulerItem&& item, bool allowAsync, bool direct);
    /** Outcome of one commit transaction; the terminal event is delivered by the caller afterwards. */
    struct CommitReceipt
    {
        bool applied = false;
        std::optional<GraphicsSourceRevision> committed;
        std::shared_ptr<const GraphicsFrame> root;
    };
    /** Single commit of one admitted item: root(s), qualified selection, Live state and credit in one transaction. */
    CommitReceipt commitItem(SchedulerItem& item);
    /** Commits one source revision. Returns false when the frame is not displayable. */
    bool commitSourceFrame(SchedulerItem& item, std::optional<GraphicsSourceRevision>& committed);
    /** Replaces the whole scene from a decoded document, keeping host bindings registered. */
    bool commitDocument(SchedulerItem& item, std::optional<GraphicsSourceRevision>& committed);
    /** Validates the fences of a claimed item at the commit point; returns the terminal outcome that applies. */
    [[nodiscard]] std::optional<GraphicsFrameOutcome> commitFenceOutcome(const SchedulerItem& item) const;
    void dispatchSchedulerCancelled(std::vector<SchedulerItem>& items, GraphicsFrameOutcome outcome,
                                    const char* reason);
    /** Starts one bounded decode of `route` for `filePath` and commits it through the document scheduler. */
    void beginFileOpen(const QString& filePath, bool offerRangeProjection);
    /** Maps a decoded scene to bindings and submits it as one document transaction; false when refused. */
    bool submitFileScene(GraphicsSceneFileLoadResult&& scene, bool offerRangeProjection);
    /** Shared admission for the public ingress and the private document ingress. */
    GraphicsSubmitResult submitRequest(graphics::presentation::PresentationRequest&& request);

    enum class DerivedGeometryKind { PointCloud, Surface };

    /** One CPU-derived geometry request; shared source and topology are immutable. */
    struct DerivedGeometryRequest
    {
        std::shared_ptr<const RangeFrame> source;
        std::uint64_t generation = 0;
        DerivedGeometryKind kind = DerivedGeometryKind::PointCloud;
        std::shared_ptr<GraphicsViewerRangeTopology> topology;
        std::uint64_t conversionRevision = 0;
        /** Owning logical tab fence; a build for an outgoing/mode-switched tab is discarded. */
        QString tabId;
        std::uint64_t tabGeneration = 0;
        std::uint64_t hostBindingGeneration = 0;
        GraphicsSourceBinding sourceBinding;
        std::uint64_t sourceRevision = 0;
    };

    /** Output of a derived geometry build, produced on a worker thread. */
    struct DerivedGeometryResult
    {
        PointCloudData cloud;
        GraphicsFrameError cloudError = GraphicsFrameError::None;
        std::shared_ptr<GraphicsViewerPreparedRange> surface;
        /** Worker-packed RHI payloads; null unless the RHI backend packed this build. */
        std::shared_ptr<GraphicsViewerPreparedDrawPayload> drawPayload;
        std::shared_ptr<GraphicsViewerPreparedPointCloudDraw> pointCloudDraw;
        /** Cloud validity and count captured before the worker released the cloud spans. */
        bool cloudBuilt = false;
        std::size_t cloudPointCount = 0;
        DerivedGeometryKind kind = DerivedGeometryKind::PointCloud;
        std::vector<std::size_t> rowPointStarts;
        std::shared_ptr<const RangeFrame> source;
        std::uint64_t generation = 0;
        std::uint64_t conversionRevision = 0;
        QString tabId;
        std::uint64_t tabGeneration = 0;
        std::uint64_t hostBindingGeneration = 0;
        GraphicsSourceBinding sourceBinding;
        std::uint64_t sourceRevision = 0;
    };

    /**
     * @brief Fixes the palette and background of the 2D work surface to white.
     *
     * @details The 2D view stays white regardless of the system dark mode.
     */
    void applyLightSurfacePolicy();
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
    /** @brief Drops queued and running derived builds of a hidden viewer and marks a reveal refresh. */
    void deferDerivedBuildsWhileHidden();
    [[nodiscard]] bool derivedBuildInFlight() const;
    /** Hands parked completions to the current backend once no build is in flight. */
    void releaseDerivedBuildCompletions();

    void presentPointCloud(const PointCloudData& cloud, bool notifyTask = true);
    void presentPointCloud(PointCloudData&& cloud, bool notifyTask = true);
    void presentSurfaceMesh(const SurfaceMeshData& mesh, bool notifyTask = true);
    void presentSurfaceMesh(SurfaceMeshData&& mesh, bool notifyTask = true);
    /** Starts an explicit presentation task; geometry-file loads use their own token. */
    void beginView3DRenderTask(const QString& text);
    void beginLongTask(const QString& text);
    void endLongTask();
    /** @brief Resolves the active viewport overlay message by priority without clobbering concurrent states. */
    void syncViewportOverlayMessage();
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
    /** @brief Resets now when visible; otherwise once the viewer is shown or explicitly queried. */
    void requestViewReset();
    /** @brief Renders deferred hidden state for an explicit view query or command; no-op when visible. */
    void materializeHiddenPresentation();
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
    /** True when the display mode presents an attached 2D image/range page. */
    [[nodiscard]] bool isTwoDimensionalMode() const noexcept
    {
        return m_displayMode == GraphicsDisplayMode::Image2D
            || m_displayMode == GraphicsDisplayMode::Range2D;
    }
    /** True when the display mode is rendered by the 3D backend. */
    [[nodiscard]] bool isThreeDimensionalMode() const noexcept
    {
        return m_displayMode == GraphicsDisplayMode::Surface3D
            || m_displayMode == GraphicsDisplayMode::PointCloud3D;
    }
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
    /** Page ID to qualified key; empty when the page is unknown. */
    [[nodiscard]] std::optional<std::pair<std::uint32_t, QString>> pageKey(const QString& pageId) const;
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
    /** Original root of the source owning `pageId`; the resource ID inside that root is returned in `resourceId`. */
    [[nodiscard]] std::shared_ptr<const GraphicsFrame> rootOfPage(const QString& pageId, QString* resourceId = nullptr) const;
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
    /** @brief Copies one live binding through the public JSON schema. */
    [[nodiscard]] QJsonObject liveAnalysisBindingJson(const LiveAnalysisBinding& binding) const;
    /** @brief Resolves the live source binding owning a page/tab ID across attached and detached hosts. */
    [[nodiscard]] std::optional<GraphicsSourceBinding> liveSourceBindingForPage(const QString& sourceId) const noexcept;
    /** @brief Stamps a live page/tab result's exact source binding when resolved. */
    void stampLiveSourceBinding(AnalysisResult& result) const noexcept;
    /** @brief Publishes an immutable result and optionally queues existing presentation. */
    AnalysisResultPtr queueAnalysisResult(AnalysisResult result, bool present = true, bool stampSourceBinding = true);
    void queueAnalysisPresentation(AnalysisResultPtr result);
    /** @brief Drains queued presentations for one tab so transfer/withdrawal can reroute them. */
    QVector<QUuid> drainPendingAnalysisPresentationsForSource(const QString& tabId);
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
        /** Bumped by this binding's own request/ROI/Live edits; fences only its in-flight jobs. */
        std::uint64_t requestGeneration = 0;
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
    /** Page ID of the active range resource, or empty when none is installed. */
    [[nodiscard]] QString activeRangePageId() const;
    /** Exact ROI target: the active attached 2D page's widget, or null when pageId is not that page. */
    [[nodiscard]] ImageViewWidget* roiPageWidget(const QString& pageId) const;
    /** True when a registered source shows a single named image page. */
    [[nodiscard]] bool namedImagePage(const SourceSlot& slot) const noexcept;
    /** @brief Selects the same cadence key for input recording and status queries. */
    [[nodiscard]] QString viewInputSourceId() const;
    /** Cold path: registers or looks up a producer slot and reserves backend buffers. */
    std::size_t resolveProducerSlot(const std::string& sourceId);
    void reserveContributionBuffers();
    [[nodiscard]] std::size_t active3DSourceSlot();
    [[nodiscard]] std::uint64_t submitView3DConversionForResource();

    /**
     * Authoritative Source Owner state: the committed source topology, roots, revisions,
     * page identities and live/measurement epochs. A commit replaces only this state and
     * forwards payloads to the committing source's pages; it never reads Presentation Host
     * selection. Plain value member: no heap indirection and no warm-path allocation.
     */
    struct AuthoritativeSourceState
    {
        /** GUI source slots in topology order; slot 0 is the implicit source and always exists. */
        std::vector<SourceSlot> sourceSlots;
        /** Viewer-local monotonic commit serial; supplies every committed source revision. */
        std::uint64_t commitSerial = 0;
        /** Page ID to (slot, resourceId); rebuilt per source on commit. */
        QHash<QString, std::pair<std::uint32_t, QString>> pageKeys;
        /** Pages withdrawn by the last install; capacity is retained so a warmed commit never allocates. */
        std::vector<QString> removedPages;
        std::uint64_t pageSerial = 0;
        std::uint64_t fileLoadSerial = 0;
        /** Exact file origin: the source revision committed by the last successful Open. */
        std::optional<GraphicsSourceRevision> fileOrigin;
        QHash<QString, std::uint64_t> measurementGenerations;
        QHash<QString, std::uint64_t> liveSourceEpochs;
        QHash<AnalysisRegionKey, std::uint64_t> liveRegionEpochs;
        QHash<QUuid, LiveBindingEpochs> queuedResultEpochs;
        std::uint64_t liveSourceRegistryEpoch = 0;
    };

    /**
     * Presentation Host active-view projection: a zero-copy mirror of the active source's
     * committed root and its selected cohort. `root` always aliases the active slot's root
     * (or a shared empty frame) and is never null, so mirrors alias resources instead of
     * copying payloads. `syncActiveViewProjection()` and `clearActiveViewProjection()` own
     * root, slot and cohort selection projection; derived-geometry completion and primary
     * commit/reset paths update derived counts and transient live-mesh/pixel-text mirrors.
     * Once an active source is selected, an inactive source commit leaves it untouched.
     */
    struct ActiveViewProjection
    {
        std::shared_ptr<const GraphicsFrame> root = std::make_shared<const GraphicsFrame>();
        std::uint32_t activeSlot = 0;
        bool hasActiveSource = false;
        QString activeTabId;
        QString activeFrameResourceId;
        QString activeImageResourceId;
        QString activeRangeResourceId;
        QString activePointCloudResourceId;
        QString activeSurfaceResourceId;
        /** Alias of the active point-cloud resource in `root`. */
        std::shared_ptr<const PointCloudData> pointCloudData;
        /** Alias of the active surface resource in `root`. */
        std::shared_ptr<const SurfaceMeshData> surfaceMeshData;
        std::optional<InitialView3D> rangeInitialView;
        std::optional<InitialView3D> surfaceInitialView;
        std::optional<InitialView3D> pointCloudInitialView;
        std::size_t pointCloudPointCount = 0;
        std::size_t surfaceMeshPointCount = 0;
        std::size_t surfaceMeshTriangleCount = 0;
        bool hasLiveSurfaceMeshData = false;
        QString imageSourcePixelText;
    };

    GraphicsFrameContext m_frameContext;
    /** Authoritative Source Owner state (committed roots, revisions, pages, epochs). */
    AuthoritativeSourceState m_sourceState;
    /**
     * @brief F3 multi-host binding: the Authoritative Source Owner of a Detached GV.
     * @details Null on the Originating GV. The owner tracks its Detached GVs and the live
     * detached tabs they host; detached hosts never own a second ingress, queue, allocator,
     * result store or Live worker pool.
     */
    QPointer<GraphicsViewer> m_authoritativeOwner;
    QVector<QPointer<GraphicsViewer>> m_detachedHosts;
    QHash<QString, QPointer<GraphicsViewer>> m_detachedTabHosts;
    /**
     * @brief Authoritative reservation of one detached or in-transit tab.
     * @details Stored on the Authoritative Source Owner for the whole detach/attach
     * transit (including while no host owns the tab in `m_detachedTabHosts`), so a
     * same-anchor commit can never recreate the tab on the originating host.
     */
    struct DetachedTabRecord
    {
        GraphicsSourceBinding binding;
        DataTabAnchorKind anchorKind = DataTabAnchorKind::Image;
        std::string resourceId;
    };
    QHash<QString, DetachedTabRecord> m_detachedTabBindings;
    /** True while this viewer is a Detached GV: producer ingress is refused at admission. */
    std::atomic<bool> m_detachedHostRole{false};
    /** Host opt-in placement for GE-created detached views (#844); empty disables per-tab Detach/Close. */
    DetachedViewPlacement m_detachedViewPlacement;
    /** True once this detached view hosted a tab and has not yet reported emptying (#844). */
    bool m_detachedViewHostedTab = false;
    /**
     * @brief Active drag-attach ghost owned by this detached view (#890).
     * @details Set only while this view's ghost is shown on the originating
     *          viewer; cleared by leaving the strip band, cancel, finish, or
     *          destruction. The owner pointer is always re-guarded before use.
     */
    bool m_attachDragActive = false;
    QPointer<GraphicsViewer> m_attachDragOwner;
    QString m_attachDragTabId;
    QString m_attachDragTitle;
    int m_attachDragInsertIndex = -1;
    /** Presentation Host active-view projection of the active source slot. */
    ActiveViewProjection m_activeView;
    /** @brief Derives active image/range references from the authoritative accepted frame. */
    [[nodiscard]] GraphicsFrameView currentFrameView() const;
    // Presentation Host controls: display mode/channel/appearance and chrome state.
    GraphicsDisplayMode m_displayMode = GraphicsDisplayMode::Image2D;
    GraphicsDisplayMode m_notifiedDisplayMode = GraphicsDisplayMode::Image2D;
    int m_displayUpdateDepth = 0;
    bool m_flushingDisplayUpdate = false;
    bool m_displayPayloadPending = false;
    // A payload applied while hidden deferred its 3D build: showEvent() renders the latest state once.
    bool m_hiddenRenderPending = false;
    // A document committed while hidden resets the view against the payload rendered at reveal.
    bool m_resetViewPending = false;
    // Set while an explicit query renders the deferred hidden payload.
    bool m_materializingHiddenRender = false;
    bool m_displayChromePending = false;
    bool m_displayReconcilePending = false;
    // A user-selected mode is retained across complete frame replacements.
    // Incompatible frames use a temporary fallback without replacing this preference.
    std::optional<GraphicsDisplayMode> m_displayModePreference;
    RangeFrameChannel m_activeChannel = RangeFrameChannel::Range;
    GraphicsDisplayOptions m_displayOptions;
    SurfaceAppearance m_surfaceAppearance;
    PointCloudAppearance m_pointCloudAppearance;

    /** Bumped on every renderer switch or reset so an older tab-less target is stale. */
    std::uint64_t m_viewGeneration = 0;
    /** Monotonic source of per-tab presentation-target fence tokens (PageEntry::targetFenceToken). */
    std::uint64_t m_targetFenceSerial = 0;

    /** Saved 3D camera of the just-loaded tab, restored after its payload is applied. */
    std::optional<GraphicsCameraState> m_pendingTabCameraRestore;
    /** Stored host layout preference; only explicit user/API layout choice writes it (#854 F2b). */
    GraphicsSourceLayout m_sourceLayoutPreference = GraphicsSourceLayout::Tabs;
    /** Effective presentation after eligibility fallback and selection compatibility. */
    GraphicsSourceLayout m_effectiveSourceLayout = GraphicsSourceLayout::Tabs;
    /** Sticky temporary exit from effective Grid after an incompatible selection. */
    bool m_gridSelectionIncompatible = false;
    /** Deterministic Grid claims by tab ID and in stable strip order (#854 F2b). */
    std::map<QString, GridClaim> m_gridClaimsByTab;
    /** Claims replaced by the latest topology recompute, for displaced-cell detection. */
    std::map<QString, GridClaim> m_previousGridClaims;
    /** True when the latest recompute changed the claim map (or eligible count). */
    bool m_gridClaimsChanged = false;
    std::vector<GridClaim> m_gridClaimsInStripOrder;
    int m_gridEligibleCount = 0;
    /** Number of attached-tab strip pushes; warmed same-shape commits must not increase it. */
    std::uint64_t m_tabStripSyncCount = 0;
    /**
     * @brief User-defined strip order of attached tab IDs on this host (#843).
     * @details Written only by a completed strip reorder; pruned to attached
     *          tabs at every strip sync. Tabs absent here keep materialization
     *          order after the ordered ones (see userOrderedAttachedTabIds()).
     */
    QStringList m_userTabOrder;
    /** True when a tab load set the display mode whose payload has not been applied yet. */
    bool m_tabModePendingPayload = false;
    QString m_saveResultSummary;
    QString m_saveDestination;

    // Presentation Host composition: chrome, backend stack and analysis/settings panels.
    QStackedLayout* m_stackedLayout = nullptr;
    QWidget* m_backendHost = nullptr;
    GraphicsViewportOverlay* m_viewportOverlay = nullptr;
    QSplitter* m_contentSplitter = nullptr;
    QSplitter* m_viewSplitter = nullptr;
    GraphicsEngineChrome* m_chrome = nullptr;
    MultiSourceImageBackend* m_imageBackend = nullptr;
    View3DBackend* m_view3DBackend = nullptr;
    AnalysisPanelManager* m_analysisPanelManager = nullptr;
    AnalysisResultStore m_analysisResultStore;
    QHash<QUuid, quint64> m_pendingAnalysisPresentations;
    quint64 m_analysisPresentationSequence = 0;
    GraphicsSettingsPanel* m_settingsPanel = nullptr;
    QString m_pointerStatusText;
    // Shared Authoritative Source Owner subsystems (presentation scheduler, paint
    // counters, analysis store and the single Live-analysis transaction above/below)
    // stay on this host object; only their per-source epoch state moved into
    // AuthoritativeSourceState.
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
        /** Immutable per-job input capture and freshness tokens, taken on the GUI thread. */
        QString tabId;
        bool hasTab = false;
        std::uint64_t tabGeneration = 0;
        std::uint64_t hostBindingGeneration = 0;
        GraphicsSourceBinding sourceBinding;
        std::uint64_t sourceRevision = 0;
        std::uint64_t regionEpoch = 0;
        std::uint64_t requestGeneration = 0;
        std::uint64_t sourceEpoch = 0;
        std::uint64_t sourceRegistryEpoch = 0;
        std::uint64_t expectedMeasurementGeneration = 0;
        GraphicsLengthDisplayUnit lengthUnit = GraphicsLengthDisplayUnit::Automatic;
        /** Presentation Host owning the binding and its plot/Measure views (F3 multi-host). */
        QPointer<GraphicsViewer> owningHost;
    };
    /** Exact pending post-commit barrier target, qualified by its owning logical tab. */
    struct LiveBarrierKey
    {
        QString tabId;
        std::uint64_t tabGeneration = 0;
        std::uint64_t hostBindingGeneration = 0;
        QString targetIdentity;
        [[nodiscard]] friend bool operator==(const LiveBarrierKey& left, const LiveBarrierKey& right)
        {
            return left.tabId == right.tabId && left.tabGeneration == right.tabGeneration
                && left.hostBindingGeneration == right.hostBindingGeneration
                && left.targetIdentity == right.targetIdentity;
        }
        [[nodiscard]] friend bool operator<(const LiveBarrierKey& left, const LiveBarrierKey& right)
        {
            if (left.tabId != right.tabId) return left.tabId < right.tabId;
            if (left.tabGeneration != right.tabGeneration) return left.tabGeneration < right.tabGeneration;
            if (left.hostBindingGeneration != right.hostBindingGeneration)
                return left.hostBindingGeneration < right.hostBindingGeneration;
            return left.targetIdentity < right.targetIdentity;
        }
    };
    /** Registration-complete gate for the post-commit multi-target pacing barrier. */
    struct LiveBarrierState
    {
        bool registrationComplete = false;
        bool settled = false;
        std::set<LiveBarrierKey> pending;
    };
    struct LivePresentationWork;
    /** @brief Starts paired Live presentation; only Live work uses a worker. */
    bool startLivePresentation(SchedulerItem& item);
    void calculateLivePresentation();
    /** @brief Copies affected binding requests and resolves their incoming resource IDs. */
    [[nodiscard]] QVector<LiveCalculation> liveCalculationsForFrame(
        const GraphicsSourceBinding& source, const GraphicsFrame& root) const;
    /** @brief Rejects obsolete worker output or commits the paired image and results. */
    void finishLivePresentationCalculation(QVector<LiveCalculation> jobs);
    /** @brief Effective length unit of one tab page (customized tab wins, otherwise the host seed). */
    [[nodiscard]] GraphicsLengthDisplayUnit tabLengthDisplayUnit(const QString& tabId) const;
    /** @brief Finds a tab entry by opaque tab ID in any slot, or null. */
    [[nodiscard]] const PageEntry* tabEntryFor(const QString& tabId) const;
    [[nodiscard]] PageEntry* activeTabEntry();
    [[nodiscard]] const PageEntry* activeTabEntry() const;
    /** @brief Allocates the next shared fence token on the Authoritative Source Owner. */
    std::uint64_t allocateTargetFenceToken() noexcept;
    /** @brief Fences only the active tab's targets after its mode/channel/color/unit/reset edit. */
    void bumpActiveTabGeneration();
    /** @brief Validates one captured Live job against the binding's current freshness tokens. */
    [[nodiscard]] bool liveJobCurrent(const LiveCalculation& job, const LiveAnalysisBinding& binding,
                                      bool postCommit,
                                      const std::optional<GraphicsSourceRevision>& committed) const;
    /** @brief Builds the complete render-eligible committed target set for the pacing barrier. */
    [[nodiscard]] std::vector<std::tuple<LiveBarrierKey, GraphicsPresentationTarget, QPointer<GraphicsViewer>>>
        liveBarrierTargets(const GraphicsSourceRevision& committed,
                           const std::shared_ptr<const GraphicsFrame>& root) const;
    /** @brief Settles one barrier target idempotently; resumes only once registration completed. */
    void settleLiveBarrierTarget(const std::shared_ptr<LiveBarrierState>& barrier, std::uint64_t serial,
                                 const LiveBarrierKey& key);
    /** @brief Settles only one tab's pending barrier targets (switch, hide-all, retirement). */
    void settleLiveBarrierTargetsForTab(const QString& tabId);
    /** @brief Starts the adaptive resume slack once the barrier is complete, empty and unsettled. */
    void maybeResumeLiveBarrier(const std::shared_ptr<LiveBarrierState>& barrier, std::uint64_t serial);
    /** @brief Releases the active cycle, then wakes bounded ingress. */
    void finishLivePresentation(bool accepted);
    std::unique_ptr<LivePresentationWork> m_livePresentationWork;
    std::uint64_t m_livePresentationEpoch = 0;
    std::uint64_t m_livePresentationRevision = 0;
    std::uint64_t m_livePresentationSerial = 0;
    bool m_livePresentationCommitting = false;
    std::shared_ptr<const GraphicsPresentationRouteState> m_applyingRoute;
    QTimer* m_livePresentationResumeTimer = nullptr;
    GraphicsDiagnosticTiming m_diagnosticLivePresentation;
    qint64 m_livePresentationLastCostUs = 0;
    int m_livePresentationDelayMs = 0;
    QThreadPool m_liveAnalysisPool;
    QFutureWatcher<QVector<LiveCalculation>> m_liveAnalysisWatcher;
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
    std::shared_ptr<std::atomic_bool> m_rangeProjectionCancellation;
    std::function<void()> m_projectionWorkerHookForTest;
    /** Test-only: runs at the start of commitItem so a test can force its rejection path. */
    std::function<void(SchedulerItem&)> m_commitItemHookForTest;
    bool m_waitForProjectionWorkerForTest = false;
    int m_longTaskDepth = 0;
    bool m_longTaskOverlaySuppressed = false;
    QString m_longTaskOverlayText;
    QString m_saveOverlayText;
    QString m_viewportMessageText;
    ViewportMessageKind m_viewportMessageKind = ViewportMessageKind::Info;
    int m_pendingView3DRenderTasks = 0;
    /** Single-worker save admission; owns the immutable request until completion. */
    const GraphicsViewerFileService* const m_files;
    std::unique_ptr<GraphicsSaveCoordinator> m_saveCoordinator;

    // Range-derived Surface/PointCloud builds: one running job, one pending slot.
    // A build applies only while its generation is current; the previously
    // displayed geometry stays visible until then.
    std::optional<DerivedGeometryRequest> m_pendingDerivedBuild;
    DerivedGeometryKind m_runningDerivedKind = DerivedGeometryKind::PointCloud;
    std::shared_ptr<GraphicsViewerRangeTopology> m_cachedSurfaceTopology;
    std::uint64_t m_derivedBuildGeneration = 0;
    /** Live pacing observations parked until the latest derived geometry is rendered. */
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

    /** Latest Open request: at most one decoding operation and one replaceable pending request. */
    struct PendingOpen
    {
        QString path;
        bool offerRangeProjection = false;
    };
    std::optional<PendingOpen> m_pendingOpen;
    bool m_openDecoding = false;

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
};
