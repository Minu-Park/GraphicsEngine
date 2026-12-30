#pragma once

/**
 * @file PresentationScheduler.h
 * @brief Qt-free admission state owner for GraphicsViewer presentation ingress.
 *
 * GraphicsViewer is the Qt adapter: it marshals wake events, decides thread
 * affinity and applies accepted frames on the GUI thread. This class owns the
 * bounded queue state, wake flags, pause state and presentation statistics so
 * that admission can be exercised without a widget or an event loop.
 *
 * The class is internal. It is not installed and not part of the public API.
 * Callbacks (`WakeFn`) never run while the scheduler mutex is held, and
 * cancelled or replaced items are handed back so the caller can destroy them
 * after the lock is released.
 */

#include "engine/GraphicsPresentation.h"
#include "engine/GraphicsPresentationConfig.h"
#include "engine/GraphicsViewerTypes.h"
#include "engine/presentation/PresentationByteLedger.h"
#include "graphics/PresentationPaintCounters.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace graphics::presentation
{

/** One root of a full-scene document replacement. */
struct PresentationDocumentRoot
{
    GraphicsSourceBinding source;
    GraphicsFrame frame;
};

/**
 * Payload and fences of one admission. Exactly one of `frame` (a single
 * source revision) or `document` (a full-scene replacement) is populated.
 */
struct PresentationRequest
{
    GraphicsFrame frame;
    GraphicsSourceBinding source;
    std::optional<GraphicsSourceRevision> expectedRevision;
    std::optional<GraphicsPresentationRouteToken> routeToken;
    std::function<void(const GraphicsFrameEvent&)> onOutcome;
    /** Non-empty: one transaction replacing the visible scene with these roots. */
    std::vector<PresentationDocumentRoot> document;
    /** Viewer-private document metadata, opaque to the scheduler. */
    std::shared_ptr<void> documentContext;
    /**
     * Non-empty: the document adopts this topology (source IDs in slot order) when it commits.
     * The roots then name their future slots (`slot = index + 1`, incarnation zero) and only the
     * request source, which must be the current implicit source, is validated at admission.
     */
    std::vector<std::string> adoptTopology;

    [[nodiscard]] bool isDocument() const noexcept { return !document.empty(); }
    [[nodiscard]] bool isRouteCurrent() const noexcept
    {
        return !routeToken.has_value() || routeToken->isCurrent();
    }
};

struct PresentationItem
{
    PresentationRequest request;
    std::uint64_t admissionSequence = 0;
    std::chrono::steady_clock::time_point admittedAt{};
    std::uint64_t bytes = 0;
    std::uint64_t configEpoch = 0;
    GraphicsDisplayQueuePolicy admittedAs = GraphicsDisplayQueuePolicy::LatestOnly;
    /** Scene barrier at admission; a clear after it makes this item obsolete. */
    std::uint64_t sceneGeneration = 0;
};

/**
 * Owns the bounded presentation admission state.
 *
 * Threading: worker submissions may block for FIFO credit; GUI submissions
 * never block. `take()` and `rearm()` run on the GUI thread. Every wake is
 * delivered through `WakeFn` outside the internal mutex.
 */
class PresentationScheduler final
{
public:
    /**
     * Internal lane selection. Public ingress always uses `Configured`; a
     * conditional, document or finite stepped-route request is routed to the
     * Ordered lane by the viewer. The explicit modes also serve scheduler tests.
     */
    enum class Mode
    {
        ExplicitOrdered,
        ExplicitLatest,
        Configured
    };

    enum class WakeClass
    {
        Fifo,
        Latest
    };

    /** Posts one wake for `cls`; always invoked without the scheduler lock. */
    using WakeFn = std::function<void(WakeClass)>;

    using DocumentRoot = PresentationDocumentRoot;
    using Request = PresentationRequest;
    using Item = PresentationItem;

    struct WorkerResult
    {
        GraphicsSubmitResult submission;
        /** LatestOnly frame replaced by this input; deliver its Superseded event after return. */
        std::optional<Item> replaced;
        /** Log outcome/reason for a refused input. */
        const char* outcome = nullptr;
        const char* reason = nullptr;
    };

    struct GuiResult
    {
        GraphicsSubmitResult submission;
        /** Frames to apply synchronously, in admission order. */
        std::vector<Item> applyNow;
        /** The input stayed pending in the FIFO. */
        bool deferred = false;
        /** LatestOnly frame replaced by this input; deliver its Superseded event after return. */
        std::optional<Item> replaced;
        const char* outcome = nullptr;
        const char* reason = nullptr;
    };

    explicit PresentationScheduler(
        WakeFn wake,
        std::shared_ptr<graphics::PresentationPaintCounters> paintCounters = nullptr,
        std::uint64_t managedDomain = 0);
    ~PresentationScheduler();

    PresentationScheduler(const PresentationScheduler&) = delete;
    PresentationScheduler& operator=(const PresentationScheduler&) = delete;
    PresentationScheduler(PresentationScheduler&&) = delete;
    PresentationScheduler& operator=(PresentationScheduler&&) = delete;

    /**
     * Worker thread; may block for FIFO credit. A waiting worker rechecks
     * shutdown, its binding incarnation, its route and its expected revision on
     * every wake and at least every 10 ms.
     */
    WorkerResult submitWorker(Request&& request, Mode mode = Mode::Configured);

    /** GUI thread; never blocks. */
    GuiResult submitGui(Request&& request, Mode mode = Mode::Configured);

    /** Pops one pending item for the handled wake class. GUI thread. */
    std::optional<Item> take(WakeClass cls);

    /**
     * Replaces the registered topology and cancels pending frames. Registered
     * source `i` takes slot `i + 1`; slot 0 is the implicit source. Every slot
     * receives a fresh incarnation, so every older binding becomes stale even
     * when its source ID is registered again.
     */
    void setRegisteredSources(const std::vector<std::string>& ids, std::vector<Item>& cancelledOut);
    /**
     * Registers one additional source in the first inactive registered slot or a
     * new slot, giving it a fresh incarnation. Returns nullopt while shutting
     * down, for an empty ID, or when the ID is already active.
     */
    [[nodiscard]] std::optional<GraphicsSourceBinding> addRegisteredSource(const std::string& id);
    /**
     * Retires one exact source incarnation: cancels only its pending items, removes
     * its stepped routes, releases its current ledger attribution and clears the
     * slot as reusable. Returns false for an invalid or stale binding.
     */
    bool removeRegisteredSource(GraphicsSourceBinding binding, std::vector<Item>& cancelledOut);
    /** Current binding of slot `slot`, or an invalid binding for an unknown slot. */
    [[nodiscard]] GraphicsSourceBinding bindingForSlot(std::uint32_t slot) const;
    /** Resolves a registered source ID (empty selects the implicit source) to its current binding. */
    [[nodiscard]] std::optional<GraphicsSourceBinding> bindingForId(const std::string& id) const;
    /** Active registered topology size, excluding the implicit slot. */
    [[nodiscard]] std::size_t registeredSourceCount() const;
    /**
     * Activates or retires the finite stepped route of `source`. While active, a
     * request whose route token matches takes the Ordered lane. Scheduler lock.
     */
    void setSteppedRoute(GraphicsSourceBinding source,
                         const GraphicsPresentationRouteToken& token, bool active);
    /** Records the revision the viewer committed for a source, for admission-time compare-and-set. */
    void noteCommitted(GraphicsSourceBinding source, std::uint64_t revision);
    /** Resets every committed revision to zero after a clear or a document replacement. */
    void resetCommittedRevisions();
    /** Resets every committed revision except the exact preserved bindings. */
    void resetCommittedRevisionsExcept(const std::vector<GraphicsSourceBinding>& preserved);
    /** Scene barrier: advanced by clear, observed by the viewer when it claims an item. */
    [[nodiscard]] std::uint64_t sceneGeneration() const;
    /** Latest admission sequence handed out so far (0 before the first admission); lock-ordered with admission. */
    [[nodiscard]] std::uint64_t latestAdmissionSequence() const;

    /** Validates and applies a new capacity/policy configuration. */
    bool setConfig(const GraphicsPresentationConfig& config);
    [[nodiscard]] GraphicsPresentationConfigState configState() const;

    /** Stops posting wakes until `resume()`; queued frames stay pending. */
    void pause();
    /** Clears the pause and re-arms both wake classes. */
    void resume();
    /** Re-posts pending wakes without changing the pause state. */
    void rearm();

    /**
     * Clear barrier: drops queued and pending frames, advances the scene
     * generation so claimed work becomes obsolete, and resets committed
     * revisions. A worker blocked on credit is admitted in the post-clear epoch.
     */
    void cancelAll(const char* reason, std::vector<Item>& cancelledOut);
    /** Rejects further input, drops pending frames and wakes every waiter. */
    void shutdown(std::vector<Item>& cancelledOut);

    GraphicsPresentationStats stats() const;
    void resetStats();
    bool isPaused() const;
    bool isShuttingDown() const;
    /** True when no frame is pending and shutdown has not started. */
    bool isIdle() const;

    /** Records one GUI application outcome in the shared statistics. */
    void recordApplied(bool presented);
    /** Records one already-admitted frame superseded by a newer commit before it applied. */
    void recordSuperseded(std::uint32_t slot = 0);
    /** Records a binding or route invalidated before GUI application. */
    void recordStaleDiscarded(std::uint32_t slot = 0);
    /** Records an in-flight (already dequeued) frame invalidated by clear/shutdown. */
    void recordCancelled(std::uint32_t slot = 0);
    /** Records a conditional frame dropped at the commit point by a revision conflict. */
    void recordRevisionConflict(std::uint32_t slot = 0);

    /** Moves one in-flight item to the current retained frame. */
    void markApplied(const Item& item);
    /** Moves one in-flight sequence to current, recording its source. */
    void markApplied(std::uint64_t admissionSequence, std::uint32_t slot);
    /** A source commit applied but is no longer current after a synchronous callback. Its owners are
     * returned so the GUI transaction releases them outside the scheduler lock. The Applied count stays. */
    [[nodiscard]] PresentationByteLedger::Storage retireAppliedSource(std::uint64_t admissionSequence,
                                                                      std::uint32_t slot);
    /**
     * Moves one in-flight document to current: every previous current entry is
     * released and each document root is attributed to its own source.
     */
    void markAppliedDocument(std::uint64_t admissionSequence, const Item& item);
    /** Releases one in-flight item without making it current. */
    void releaseInFlight(const Item& item);
    /** Releases one in-flight sequence without making it current. */
    void releaseInFlight(std::uint64_t admissionSequence);
    /** Releases the current applied frame. */
    void releaseCurrent();
    /**
     * Retains one frame for Live analysis. When `admissionSequence` names the
     * in-flight frame, the ledger reuses that frame's storage identities.
     */
    void retainAnalysis(const GraphicsFrame& frame, std::uint64_t admissionSequence = 0);
    /** Releases one Live-analysis retention. */
    void releaseAnalysis(const GraphicsFrame& frame);

#ifdef GRAPHICSENGINE_TESTING
    /** Test-only observer for callback and frame-destruction placement. */
    bool lockHeldByCurrentThread() const;
    /** Test-only count of FIFO waiters holding a ticket. */
    std::size_t waitingTicketCount() const;
    /** Test-only count of active stepped routes. */
    std::size_t steppedRouteCount() const;
#endif

private:
    /**
     * RAII lock that also records the owning thread for the test-only
     * `lockHeldByCurrentThread()` assertion. The condition wait temporarily
     * leaves the mutex, so ownership is refreshed after reacquisition.
     */
    class Lock final
    {
    public:
        explicit Lock(const PresentationScheduler& scheduler);
        ~Lock();
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;
        void waitFor(std::chrono::milliseconds timeout);

    private:
        const PresentationScheduler& m_scheduler;
        std::unique_lock<std::mutex> m_lock;
    };

    struct LatestAdmission
    {
        GraphicsSubmitStatus status = GraphicsSubmitStatus::ShuttingDown;
        std::uint64_t sequence = 0;
        std::uint64_t totalBytes = 0;
        std::optional<Item> replaced;
        bool coalesced = false;
    };

    /** Registered or implicit source state, indexed by slot. */
    struct SourceEntry
    {
        std::string id;
        std::uint64_t incarnation = 0;
        std::size_t counterSlot = graphics::PresentationPaintCounters::kInvalidSlotIndex;
        std::uint64_t committedRevision = 0;
        /** Index into `m_perSource`, or -1 before the first counted input. */
        int statsIndex = -1;
    };

    struct SteppedRoute
    {
        GraphicsSourceBinding source;
        std::shared_ptr<const GraphicsPresentationRouteState> state;
        std::uint64_t generation = 0;
    };

    [[nodiscard]] GraphicsDisplayQueuePolicy policyForLocked(Mode mode, const Request& request) const;
    /** True for a conditional, document or active stepped-route request. */
    [[nodiscard]] bool forcesOrderedLocked(const Request& request) const;
    /** Classifies one binding: Accepted for a current binding. */
    [[nodiscard]] GraphicsSubmitStatus bindingStatusLocked(const GraphicsSourceBinding& binding) const;
    /** Classifies the request source and, for a document, every root source. */
    [[nodiscard]] GraphicsSubmitStatus requestBindingStatusLocked(const Request& request) const;
    [[nodiscard]] static bool requestPayloadValid(const Request& request);
    [[nodiscard]] GraphicsSourceBinding bindingForSlotLocked(std::uint32_t slot) const;
    /** Accepted when the expected revision (if any) matches the committed one. */
    [[nodiscard]] GraphicsSubmitStatus revisionStatusLocked(const Request& request) const;
    /**
     * Moves every pending item into admission order for a synchronous GUI apply.
     */
    std::vector<Item> drainPendingForGuiLocked();
    [[nodiscard]] Item makeItemLocked(Request&& request,
                                      GraphicsDisplayQueuePolicy policy,
                                      std::uint64_t bytes);
    /** Collects the distinct storage of a single frame or of every document root. */
    [[nodiscard]] PresentationByteLedger::Storage collectLocked(const Request& request);
    void updateQueueStatsLocked();
    void updateConfigStateLocked();
    [[nodiscard]] bool hasOldEpochLocked() const;
    [[nodiscard]] std::uint64_t oldestPendingAgeLocked() const;
    [[nodiscard]] std::uint64_t minEpochLocked() const;
    [[nodiscard]] bool fifoEligibleLocked() const;
    [[nodiscard]] std::optional<std::size_t> latestEligibleIndexLocked() const;
    [[nodiscard]] bool latestSourceBlockedLocked(const Item& item) const;
    [[nodiscard]] GraphicsSubmitStatus fifoStatusLocked(
        std::uint64_t distinctDelta, std::uint64_t totalBytes) const;
    /**
     * Retires one superseded LatestOnly slot: releases its old-epoch count and
     * records the coalesced input. The caller updates the ledger and the slot
     * map, then destroys the returned item outside the lock.
     */
    [[nodiscard]] Item retireLatestSlotLocked(Item& old, GraphicsSourcePresentationStats& source);
    [[nodiscard]] LatestAdmission admitLatestLocked(
        Request& request,
        GraphicsDisplayQueuePolicy policy,
        PresentationByteLedger::Storage& storage,
        std::uint64_t totalBytes,
        std::uint64_t distinctDelta);
    /**
     * Records one refused input: the status counter, the source rejection and the
     * log outcome/reason on `result`.
     */
    template <class Result>
    void rejectLocked(Result& result, GraphicsSourcePresentationStats& source,
                      std::uint32_t slot, GraphicsSubmitStatus status, const char* reason);
    /**
     * Applies a LatestOnly admission to `result`. An admitted frame posts its
     * wake (or re-arms both classes when `rearmAll`); a refused one is counted.
     */
    template <class Result>
    void finishLatestLocked(Result& result, LatestAdmission&& admission,
                            GraphicsSourcePresentationStats& source, std::uint32_t slot,
                            std::vector<WakeClass>& wakes, bool rearmAll);
    [[nodiscard]] GraphicsSourcePresentationStats& sourceStatsLocked(std::uint32_t slot);
    /** Keeps a removed source's counts until kRetiredSourceStatsLimit later removals. */
    void retireSourceStatsLocked(std::string id);
    /** A registered source continues the counts it had under the same ID. */
    void keepSourceStatsLocked(const std::string& id);
    void noteAdmissionWaitLocked(std::chrono::nanoseconds wait);
    void popTicketLocked(std::uint64_t ticket);
    void cancelLocked(std::vector<Item>& cancelledOut);
    void rearmLocked(std::vector<WakeClass>& wakes);
    [[nodiscard]] std::size_t counterSlotLocked(std::uint32_t slot);

    WakeFn m_wake;
    const std::uint64_t m_managedDomain;
    mutable std::mutex m_mutex;
    mutable std::condition_variable m_queueChanged;
    std::deque<Item> m_ordered;
    /** One replaceable pending slot per source slot. */
    std::unordered_map<std::uint32_t, Item> m_latest;
    std::deque<std::uint32_t> m_latestOrder;
    std::vector<SourceEntry> m_sources;
    std::vector<SteppedRoute> m_steppedRoutes;
    std::uint64_t m_nextIncarnation = 0;
    std::deque<std::uint64_t> m_tickets;
    std::uint64_t m_nextTicket = 0;
    std::uint64_t m_topologyGeneration = 0;
    std::atomic<std::uint64_t> m_sceneGeneration{0};
    GraphicsPresentationStats m_stats;
    GraphicsPresentationConfig m_configRequested;
    GraphicsPresentationConfig m_configEffective;
    std::uint64_t m_configEpoch = 1;
    std::uint64_t m_oldEpochItems = 0;
    bool m_configPending = false;
    std::string m_configPendingReason;
    std::uint64_t m_lastFrameBytes = 0;
    PresentationByteLedger m_ledger;
    static constexpr std::size_t kRetiredSourceStatsLimit = 64U;
    std::vector<GraphicsSourcePresentationStats> m_perSource;
    /** Removed sources whose counts are still reported, oldest first. */
    std::deque<std::string> m_retiredSourceIds;
    std::shared_ptr<graphics::PresentationPaintCounters> m_paintCounters;
    std::uint64_t m_admissionSequence = 0;
    bool m_fifoWakePosted = false;
    bool m_latestWakePosted = false;
    bool m_paused = false;
    bool m_preferLatestWake = false;
    bool m_shuttingDown = false;
    /** Test-only lock owner used by `lockHeldByCurrentThread()`. */
    mutable std::atomic<std::thread::id> m_lockOwner{};
};

}
