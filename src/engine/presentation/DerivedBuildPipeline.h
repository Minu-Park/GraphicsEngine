#pragma once

/**
 * @file DerivedBuildPipeline.h
 * @brief GUI-thread lifecycle owner of one range-derived geometry build for GraphicsViewer.
 *
 * The pipeline owns the single-worker pool, the future watcher, the running
 * build (kind, conversion revision, cancelled flag and stop flag), the one
 * pending request, the generation counter and the parked completion
 * observations. It keeps at most one running and one pending build, latest
 * wins, and settles every conversion revision that never reaches the
 * renderer exactly once: a replaced pending request, a cancelled pending
 * request, a refused pending request, a stale running result and a worker
 * exception reported as an empty result.
 *
 * The pipeline is internal. It knows no viewer, widget, tab, slot or
 * backend type: tab and source identities travel as opaque fence values in
 * the request and result. Everything it needs from GraphicsViewer arrives
 * through the callbacks fixed at construction, plus the build callback that
 * runs the geometry derivation on the pool worker. Running stays true from
 * dispatch until the finished signal is handled on the GUI thread.
 *
 * Threading: the pipeline and all of its Qt objects are affine to the GUI
 * thread that constructs it. Only the dispatched build runs on the pool, and
 * it must be self-contained: captured by value, touching no widget or
 * engine state. A callback may destroy the owner (and therefore this
 * pipeline) while it runs; the pipeline copies each callback before calling
 * it and never touches itself afterwards without a QPointer guard. A
 * callback may also submit or cancel again: every conversion revision still
 * settles exactly once and at most one build runs.
 */

#include "engine/GraphicsAllocation.h"
#include "graphics/data/GraphicsData.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "engine/GraphicsImage.h"

#include <QFutureWatcher>
#include <QObject>
#include <QThreadPool>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

struct GraphicsViewerPreparedDrawPayload;
struct GraphicsViewerPreparedRange;
struct GraphicsViewerRangeTopology;
class GraphicsFrameContext;

namespace graphics::presentation
{

/** Geometry flavour of one build. */
enum class DerivedBuildKind
{
    /** Derived from the request's range frame. */
    PointCloud,
    Surface,
    /** Supplied directly by the frame; the build only packs it for the RHI renderer. */
    DirectPointCloud,
    DirectSurfaceMesh,
    DirectScalarImage
};

/** Immutable geometry that a frame supplies directly; empty for a range-derived build. */
struct DirectGeometry
{
    std::variant<std::monostate, std::shared_ptr<const PointCloudData>, std::shared_ptr<const SurfaceMeshData>,
                 std::shared_ptr<const GraphicsImage>> value;

    [[nodiscard]] bool isEmpty() const noexcept { return value.index() == 0; }
    /** True for the same resource of the same frame, not for equal samples. */
    [[nodiscard]] friend bool operator==(const DirectGeometry& left, const DirectGeometry& right)
    {
        return left.value == right.value;
    }
};

/** Settlement outcome of a conversion revision that never reaches the renderer. */
enum class DerivedBuildDiscardOutcome
{
    Superseded,
    Cancelled,
    StaleDiscarded
};

/**
 * Opaque tab/source fence of one build. The pipeline only carries these
 * values from request to result; which tab or source is current is decided
 * by the owner through the callbacks.
 */
struct DerivedBuildFence
{
    QString tabId;
    std::uint64_t tabGeneration = 0;
    std::uint64_t hostBindingGeneration = 0;
    std::uint32_t sourceSlot = 0;
    std::uint64_t sourceIncarnation = 0;
    std::uint64_t sourceRevision = 0;

    [[nodiscard]] friend bool operator==(const DerivedBuildFence& left, const DerivedBuildFence& right)
    {
        return left.tabId == right.tabId && left.tabGeneration == right.tabGeneration
            && left.hostBindingGeneration == right.hostBindingGeneration
            && left.sourceSlot == right.sourceSlot && left.sourceIncarnation == right.sourceIncarnation
            && left.sourceRevision == right.sourceRevision;
    }
};

/** One derived geometry request; shared source and topology are immutable. */
struct DerivedBuildRequest
{
    std::shared_ptr<const RangeFrame> source;
    /** Set instead of `source` for the Direct kinds. */
    DirectGeometry direct;
    std::shared_ptr<GraphicsViewerRangeTopology> topology;
    DerivedBuildKind kind = DerivedBuildKind::PointCloud;
    /** Color settings at submit time; they only decide which scalar field the build packs. */
    ColorMappingSettings colors;
    std::uint64_t conversionRevision = 0;
    /** Stamped by the pipeline at submit time from its generation counter. */
    std::uint64_t generation = 0;
    DerivedBuildFence fence;

    DerivedBuildRequest() = default;
    DerivedBuildRequest(const DerivedBuildRequest&) = default;
    DerivedBuildRequest(DerivedBuildRequest&&) = default;
    DerivedBuildRequest& operator=(const DerivedBuildRequest&) = default;
    DerivedBuildRequest& operator=(DerivedBuildRequest&&) = default;
    ~DerivedBuildRequest();
};

/**
 * Output of one derived build, produced on the worker thread. The build
 * callback fills the payload fields; the pipeline stamps kind, generation,
 * conversion revision, fence and source from the request, also when the
 * build failed. `workerFailed` marks a build whose worker threw: the
 * payload then stays empty so the result takes the failed-build path.
 */
struct DerivedBuildResult
{
    PointCloudData cloud;
    GraphicsFrameError cloudError = GraphicsFrameError::None;
    std::shared_ptr<GraphicsViewerPreparedRange> surface;
    /** Worker-packed RHI payload; null unless the RHI backend packed this build. */
    std::shared_ptr<GraphicsViewerPreparedDrawPayload> drawPayload;
    std::vector<std::size_t> rowPointStarts;
    std::shared_ptr<const RangeFrame> source;
    DirectGeometry direct;
    DerivedBuildKind kind = DerivedBuildKind::PointCloud;
    std::uint64_t generation = 0;
    std::uint64_t conversionRevision = 0;
    DerivedBuildFence fence;
    bool workerFailed = false;

    DerivedBuildResult() = default;
    DerivedBuildResult(const DerivedBuildResult&) = default;
    DerivedBuildResult(DerivedBuildResult&&) = default;
    DerivedBuildResult& operator=(const DerivedBuildResult&) = default;
    DerivedBuildResult& operator=(DerivedBuildResult&&) = default;
    ~DerivedBuildResult();
};

/** One finished build handed to the owner on the GUI thread. */
struct DerivedBuildFinished
{
    DerivedBuildResult result;
    /** The running build was cancelled or deferred before it finished. */
    bool cancelled = false;

    DerivedBuildFinished() = default;
    DerivedBuildFinished(const DerivedBuildFinished&) = default;
    DerivedBuildFinished(DerivedBuildFinished&&) = default;
    DerivedBuildFinished& operator=(const DerivedBuildFinished&) = default;
    DerivedBuildFinished& operator=(DerivedBuildFinished&&) = default;
    ~DerivedBuildFinished();
};

/**
 * Owner verdict for one delivered result. `settled` is true when the owner
 * consumed the conversion revision itself (installed it, or discarded it as
 * the failed newest build); an unsettled result is discarded by the
 * pipeline as cancelled or stale, exactly once.
 */
struct DerivedBuildDelivery
{
    /** The owner applied this result, or reported the newest build as failed. */
    bool current = false;
    bool settled = false;
};

/** Owner verdict for the pending build that follows a finished one. */
struct DerivedBuildPreparation
{
    bool forActiveTab = false;
    /** Current cached topology, applied to a pending Surface build before it starts. */
    std::shared_ptr<GraphicsViewerRangeTopology> topology;
};

/**
 * Builds one derived geometry on the calling (worker) thread. The request
 * carries the shared source and topology stamped at dispatch time; the stop
 * flag is pipeline-owned and only ever observed by the build.
 */
[[nodiscard]] DerivedBuildResult buildDerivedGeometry(const DerivedBuildRequest& request,
                                                      const std::atomic<bool>* cancelled,
                                                      const GraphicsFrameContext& context);

class DerivedBuildPipeline final : public QObject
{
    Q_OBJECT

public:
    /** Callbacks into the owning viewer, fixed at construction. */
    struct Callbacks
    {
        /** Settles one conversion revision that never reaches the renderer. */
        std::function<void(std::uint64_t conversionRevision, DerivedBuildDiscardOutcome outcome)> discardConversion;
        /** Applies one finished result on the GUI thread and reports its verdict. */
        std::function<DerivedBuildDelivery(DerivedBuildFinished finished)> deliverFinished;
        /** Decides whether the next pending build belongs to the active tab. */
        std::function<DerivedBuildPreparation(const DerivedBuildFence& fence, DerivedBuildKind kind)> prepareNext;
        /** Runs one build on the pool worker; production wraps buildDerivedGeometry(). */
        std::function<DerivedBuildResult(const DerivedBuildRequest& request, const std::atomic<bool>& stop)> build;
        /** Shows or hides the long-task indicator for derived builds. */
        std::function<void(bool active, DerivedBuildKind kind)> longTask;
        /** Refreshes the status bar after a current result was applied. */
        std::function<void()> refreshStatus;
    };

    explicit DerivedBuildPipeline(Callbacks callbacks, QObject* parent = nullptr);
    ~DerivedBuildPipeline() override;

    DerivedBuildPipeline(const DerivedBuildPipeline&) = delete;
    DerivedBuildPipeline& operator=(const DerivedBuildPipeline&) = delete;
    DerivedBuildPipeline(DerivedBuildPipeline&&) = delete;
    DerivedBuildPipeline& operator=(DerivedBuildPipeline&&) = delete;

    /** True while a build runs or one waits pending. */
    [[nodiscard]] bool inFlight() const noexcept { return m_running || m_pending.has_value(); }
    /** True from dispatch until the finished handling runs on the GUI thread. */
    [[nodiscard]] bool isRunning() const noexcept { return m_running; }
    /** Kind of the running build; only meaningful while isRunning(). */
    [[nodiscard]] DerivedBuildKind runningKind() const noexcept { return m_runningKind; }
    /** True when a request waits pending. */
    [[nodiscard]] bool hasPending() const noexcept { return m_pending.has_value(); }
    /** True when the pending request carries this opaque tab identity. */
    [[nodiscard]] bool hasPendingForTab(const QString& tabId) const
    {
        return m_pending.has_value() && m_pending->fence.tabId == tabId;
    }
    /** Current generation counter; submit, cancel and defer each advance it. */
    [[nodiscard]] std::uint64_t generation() const noexcept { return m_generation; }

    /**
     * Submits one build: stamps its generation, shows the long-task
     * indicator through the callback, then either parks it as the one
     * pending build (discarding a replaced pending request) or starts it.
     * Returns false when a callback destroyed the pipeline, or submitted or
     * cancelled again; the request is settled in the latter two cases.
     */
    bool submit(DerivedBuildRequest request);
    /**
     * Drops the pending build (settled as superseded) ahead of a newer
     * submit(); a running build continues. The owner calls this before it
     * registers the newer conversion revision: the renderer tracks only two
     * unfinished revisions, and the running one must stay among them, because
     * its result may still be displayed. Returns false when the settlement
     * callback destroyed the pipeline, or submitted or cancelled again; the
     * owner must then not submit its own, older request.
     */
    bool supersedePending();
    /**
     * Drops the pending build (settled as cancelled) and makes any running
     * build stale and stopped. The generation always advances.
     */
    void cancel();
    /**
     * Like cancel(), but only when a build is in flight, and keeps the
     * pending-drop log reason of a hidden viewer. Returns false without
     * touching the generation when nothing is in flight.
     */
    bool deferWhileHidden();
    /** Parks one completion until no build is running or pending. */
    void parkCompletion(std::function<void()> completion);

#ifdef GRAPHICSENGINE_TESTING
    /** Test-only: the single-threaded build pool, for worker gating. */
    [[nodiscard]] QThreadPool& poolForTest() noexcept { return m_pool; }
    /** Test-only: stop flag of the running build, or null when none runs. */
    [[nodiscard]] std::shared_ptr<std::atomic<bool>> cancellationForTest() const { return m_stop; }
    /** Test-only: source of the pending request, or null when none waits. */
    [[nodiscard]] std::shared_ptr<const RangeFrame> pendingSourceForTest() const
    {
        return m_pending ? m_pending->source : nullptr;
    }
#endif

private:
    void startBuild(DerivedBuildRequest request);
    /** Settles a request that a callback of its own submit() made outdated. */
    void refuseOutdated(const DerivedBuildRequest& request);
    void onBuildFinished();
    void releaseCompletions();

    Callbacks m_callbacks;
    std::optional<DerivedBuildRequest> m_pending;
    DerivedBuildKind m_runningKind = DerivedBuildKind::PointCloud;
    std::uint64_t m_generation = 0;
    /** Generation of the latest submit; tells a newer submit from a cancel. */
    std::uint64_t m_submittedGeneration = 0;
    std::deque<std::function<void()>> m_completions;
    bool m_running = false;
    bool m_cancelled = false;
    std::shared_ptr<std::atomic<bool>> m_stop;
    // Declared pool before watcher: the watcher is destroyed first, so no
    // finished signal reaches the owner; the pool destructor then joins.
    QThreadPool m_pool;
    QFutureWatcher<DerivedBuildResult> m_watcher;
};

} // namespace graphics::presentation
