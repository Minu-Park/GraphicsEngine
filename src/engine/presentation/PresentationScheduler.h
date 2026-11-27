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

/** Shared completion state for one Strict worker submission. */
struct GraphicsPresentationWaiter
{
    std::mutex mutex;
    std::condition_variable condition;
    bool completed = false;
    bool presented = false;

    void complete(const bool success)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (completed)
            {
                return;
            }
            completed = true;
            presented = success;
        }
        condition.notify_one();
    }

    bool wait()
    {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [this]() { return completed; });
        return presented;
    }
};

namespace graphics::presentation
{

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
    enum class Mode
    {
        ExplicitOrdered,
        ExplicitLatest,
        ExplicitStrict,
        Configured
    };

    enum class WakeClass
    {
        Fifo,
        Latest
    };

    /** Posts one wake for `cls`; always invoked without the scheduler lock. */
    using WakeFn = std::function<void(WakeClass)>;

    struct Item
    {
        GraphicsPresentationFrame frame;
        std::shared_ptr<GraphicsPresentationWaiter> waiter;
        std::uint64_t admissionSequence = 0;
        std::chrono::steady_clock::time_point admittedAt{};
        std::uint64_t bytes = 0;
        std::uint64_t configEpoch = 0;
        GraphicsDisplayQueuePolicy admittedAs = GraphicsDisplayQueuePolicy::LatestOnly;
        std::string sourceId;
    };

    struct WorkerResult
    {
        GraphicsSubmitResult submission;
        std::shared_ptr<GraphicsPresentationWaiter> waiter;
        /** LatestOnly frame replaced by this input; destroy it after return. */
        std::optional<Item> replaced;
        /** Log outcome/reason for a rejected input. */
        const char* outcome = nullptr;
        const char* reason = nullptr;
        /** False when an admitted Strict frame was cancelled before paint. */
        bool completed = true;
    };

    struct GuiResult
    {
        GraphicsSubmitResult submission;
        /** Frames to apply synchronously, in admission order. */
        std::vector<Item> applyNow;
        /** Older Strict frame claimed by a paused GUI Ordered call. */
        std::optional<Item> strictClaim;
        /** The input stayed pending in the FIFO until Strict completes. */
        bool deferred = false;
        /** LatestOnly frame replaced by this input; destroy it after return. */
        std::optional<Item> replaced;
        const char* outcome = nullptr;
        const char* reason = nullptr;
    };

    explicit PresentationScheduler(
        WakeFn wake,
        std::shared_ptr<graphics::PresentationPaintCounters> paintCounters = nullptr);
    ~PresentationScheduler();

    PresentationScheduler(const PresentationScheduler&) = delete;
    PresentationScheduler& operator=(const PresentationScheduler&) = delete;
    PresentationScheduler(PresentationScheduler&&) = delete;
    PresentationScheduler& operator=(PresentationScheduler&&) = delete;

    /** Worker thread; may block for FIFO credit with a 10 ms route recheck. */
    WorkerResult submitWorker(GraphicsPresentationFrame&& frame, Mode mode);

    /** GUI thread; never blocks. */
    GuiResult submitGui(GraphicsPresentationFrame&& frame, Mode mode);

    /** Pops one pending item for the handled wake class. GUI thread. */
    std::optional<Item> take(WakeClass cls);

    /** Replaces the registered source id set and cancels pending frames. */
    void setRegisteredSources(std::set<std::string> ids, std::vector<Item>& cancelledOut);

    /** Validates and applies a new capacity/policy configuration. */
    bool setConfig(const GraphicsPresentationConfig& config);
    [[nodiscard]] GraphicsPresentationConfigState configState() const;

    /** Stops posting wakes until `resume()`; queued frames stay pending. */
    void pause();
    /** Clears the pause and re-arms both wake classes. */
    void resume();
    /** Re-posts pending wakes without changing the pause state. */
    void rearm();

    /** Drops pending frames and completes their waiters. */
    void cancelAll(const char* reason, std::vector<Item>& cancelledOut);
    /** Rejects further input, drops pending frames and wakes every waiter. */
    void shutdown(std::vector<Item>& cancelledOut);

    GraphicsPresentationStats stats() const;
    void resetStats();
    /** Stable until scheduler destruction; acquire on source registration or first use. */
    std::atomic<std::uint64_t>* sourcePaintCounter(const std::string& sourceId);
    /** Cold path: registers or resolves a source's observation slot index. */
    std::size_t ensureSourceSlot(const std::string& sourceId);
    [[nodiscard]] const std::shared_ptr<graphics::PresentationPaintCounters>& paintCounters() const noexcept
    {
        return m_paintCounters;
    }
    bool isPaused() const;
    bool isShuttingDown() const;
    /** True when no frame is pending and shutdown has not started. */
    bool isIdle() const;

    /** Records one GUI application outcome in the shared statistics. */
    void recordApplied(bool presented);
    /** Records an admission skipped at GUI application because the viewer target is hidden. */
    void recordSkippedHidden(const std::string& sourceId = {});
    /** Records a Producer route invalidated before GUI application. */
    void recordStaleDiscarded(const std::string& sourceId = {});
    /** Records an in-flight (already dequeued) frame invalidated by clear/shutdown. */
    void recordCancelled(const std::string& sourceId = {});

    /** Moves one in-flight item to the current retained frame. */
    void markApplied(const Item& item);
    /** Moves one in-flight sequence to current, recording its source. */
    void markApplied(std::uint64_t admissionSequence, const std::string& sourceId);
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

    [[nodiscard]] GraphicsDisplayQueuePolicy policyForLocked(Mode mode) const;
    /**
     * Moves every pending item into admission order for a synchronous GUI
     * apply. The caller must ensure no item owns a completion waiter.
     */
    std::vector<Item> drainPendingForGuiLocked();
    [[nodiscard]] bool sourceRegisteredLocked(const GraphicsPresentationFrame& frame) const;
    [[nodiscard]] Item makeItemLocked(GraphicsPresentationFrame&& frame,
                                      std::shared_ptr<GraphicsPresentationWaiter> waiter,
                                      GraphicsDisplayQueuePolicy policy,
                                      std::uint64_t bytes);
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
        GraphicsPresentationFrame& frame,
        const std::string& sourceId,
        GraphicsDisplayQueuePolicy policy,
        PresentationByteLedger::Storage& storage,
        std::uint64_t totalBytes,
        std::uint64_t distinctDelta);
    /**
     * Records one rejected input: the status counter, the source rejection
     * and the log outcome/reason on `result`.
     */
    template <class Result>
    void rejectLocked(Result& result, GraphicsSourcePresentationStats& source,
                      GraphicsSubmitStatus status, const char* reason);
    /**
     * Applies a LatestOnly admission to `result`. An admitted frame posts its
     * wake (or re-arms both classes when `rearmAll`); a rejected one is counted.
     */
    template <class Result>
    void finishLatestLocked(Result& result, LatestAdmission&& admission,
                            GraphicsSourcePresentationStats& source,
                            std::vector<WakeClass>& wakes, bool rearmAll);
    [[nodiscard]] GraphicsSourcePresentationStats& sourceStatsLocked(
        const std::string& sourceId);
    void noteAdmissionWaitLocked(std::chrono::nanoseconds wait);
    void popTicketLocked(std::uint64_t ticket);
    void cancelLocked(std::vector<Item>& cancelledOut);
    void rearmLocked(std::vector<WakeClass>& wakes);

    WakeFn m_wake;
    mutable std::mutex m_mutex;
    mutable std::condition_variable m_queueChanged;
    std::deque<Item> m_ordered;
    std::unordered_map<std::string, Item> m_latest;
    std::deque<std::string> m_latestOrder;
    std::set<std::string> m_registeredSources;
    std::unordered_set<GraphicsPresentationWaiter*> m_activeWaiters;
    std::deque<std::uint64_t> m_tickets;
    std::uint64_t m_nextTicket = 0;
    GraphicsPresentationStats m_stats;
    GraphicsPresentationConfig m_configRequested;
    GraphicsPresentationConfig m_configEffective;
    std::uint64_t m_configEpoch = 1;
    std::uint64_t m_oldEpochItems = 0;
    bool m_configPending = false;
    std::string m_configPendingReason;
    std::uint64_t m_lastFrameBytes = 0;
    PresentationByteLedger m_ledger;
    std::vector<GraphicsSourcePresentationStats> m_perSource;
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
