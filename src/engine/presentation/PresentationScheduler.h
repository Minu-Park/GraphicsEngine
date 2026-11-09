#pragma once

/**
 * @file PresentationScheduler.h
 * @brief Qt-free admission state owner for GraphicsEngine presentation ingress.
 *
 * GraphicsEngine is the Qt adapter: it marshals wake events, decides thread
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
 * Threading: worker submissions may block for FIFO capacity; GUI submissions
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
        ExplicitStrict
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
    };

    struct WorkerResult
    {
        /** Final result returned to the producer (Strict may complete false). */
        bool admitted = false;
        /** Log outcome for a rejected input, or null when it was admitted. */
        const char* outcome = nullptr;
        /** Log reason for a rejected input, or null when it was admitted. */
        const char* reason = nullptr;
        /** Strict waiter that completed before this result was returned. */
        std::shared_ptr<GraphicsPresentationWaiter> waiter;
        /** LatestOnly frame replaced by this input; destroy it after return. */
        std::optional<Item> replaced;
    };

    struct GuiResult
    {
        bool admitted = false;
        const char* outcome = nullptr;
        const char* reason = nullptr;
        /** Frames to apply synchronously, in admission order. */
        std::vector<Item> applyNow;
        /** Older Strict frame claimed by a paused GUI Ordered call. */
        std::optional<Item> strictClaim;
        /** The input stayed pending in the FIFO until Strict completes. */
        bool deferred = false;
        /** LatestOnly frame replaced by this input; destroy it after return. */
        std::optional<Item> replaced;
    };

    explicit PresentationScheduler(WakeFn wake);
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
    bool isPaused() const;
    bool isShuttingDown() const;
    /** True when no frame is pending and shutdown has not started. */
    bool isIdle() const;

    /** Records one GUI application outcome in the shared statistics. */
    void recordApplied(bool presented);
    /** Records a Producer route invalidated before GUI application. */
    void recordStaleDiscarded();
    /** Records an in-flight (already dequeued) frame invalidated by clear/shutdown. */
    void recordCancelled();

#ifdef GRAPHICSENGINE_TESTING
    /** Test-only observer for callback and frame-destruction placement. */
    bool lockHeldByCurrentThread() const;
#endif

private:
    static constexpr std::size_t kFifoCapacity = 1;

    /**
     * RAII lock that also records the owning thread when
     * `GRAPHICSENGINE_TESTING` is defined, for the test-only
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

    [[nodiscard]] bool sourceRegisteredLocked(const GraphicsPresentationFrame& frame) const;
    [[nodiscard]] Item makeItemLocked(GraphicsPresentationFrame&& frame,
                                      std::shared_ptr<GraphicsPresentationWaiter> waiter);
    void updateQueueStatsLocked();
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
    GraphicsPresentationStats m_stats;
    std::uint64_t m_admissionSequence = 0;
    bool m_orderedWakePosted = false;
    bool m_latestWakePosted = false;
    bool m_paused = false;
    bool m_preferLatestWake = false;
    bool m_shuttingDown = false;
    /**
     * Lock owner used by the test-only `lockHeldByCurrentThread()` observer.
     * The member is always present so the layout does not depend on the test
     * macro; the stores are compiled only in test builds.
     */
    mutable std::atomic<std::thread::id> m_lockOwner{};
};

}
