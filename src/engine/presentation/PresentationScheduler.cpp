#include "engine/presentation/PresentationScheduler.h"

#include <algorithm>
#include <cassert>
#include <utility>

namespace graphics::presentation
{
namespace
{
using namespace std::chrono_literals;

constexpr const char* kRejected = "rejected";
constexpr const char* kStaleDiscarded = "stale-discarded";
constexpr const char* kCancelled = "cancelled";
}

PresentationScheduler::Lock::Lock(const PresentationScheduler& scheduler)
    : m_scheduler(scheduler)
    , m_lock(scheduler.m_mutex)
{
#ifdef GRAPHICSENGINE_TESTING
    m_scheduler.m_lockOwner.store(std::this_thread::get_id(), std::memory_order_relaxed);
#endif
}

PresentationScheduler::Lock::~Lock()
{
#ifdef GRAPHICSENGINE_TESTING
    m_scheduler.m_lockOwner.store(std::thread::id{}, std::memory_order_relaxed);
#endif
}

void PresentationScheduler::Lock::waitFor(const std::chrono::milliseconds timeout)
{
    m_scheduler.m_queueChanged.wait_for(m_lock, timeout);
#ifdef GRAPHICSENGINE_TESTING
    // The wait released and reacquired the mutex; restore this thread as owner.
    m_scheduler.m_lockOwner.store(std::this_thread::get_id(), std::memory_order_relaxed);
#endif
}

PresentationScheduler::PresentationScheduler(WakeFn wake)
    : m_wake(std::move(wake))
{
}

PresentationScheduler::~PresentationScheduler()
{
    assert(m_shuttingDown);
}

bool PresentationScheduler::sourceRegisteredLocked(const GraphicsPresentationFrame& frame) const
{
    if (frame.sourceId.empty())
    {
        return true;
    }
    return !m_registeredSources.empty()
        && m_registeredSources.find(frame.sourceId) != m_registeredSources.end();
}

PresentationScheduler::Item PresentationScheduler::makeItemLocked(
    GraphicsPresentationFrame&& frame,
    std::shared_ptr<GraphicsPresentationWaiter> waiter)
{
    Item item;
    item.frame = std::move(frame);
    item.waiter = std::move(waiter);
    item.admissionSequence = ++m_admissionSequence;
    item.admittedAt = std::chrono::steady_clock::now();
    return item;
}

void PresentationScheduler::updateQueueStatsLocked()
{
    const std::uint64_t queueDepth =
        static_cast<std::uint64_t>(m_ordered.size())
        + static_cast<std::uint64_t>(m_latest.size());
    m_stats.queueDepth = queueDepth;
    m_stats.maxQueueDepth = std::max(m_stats.maxQueueDepth, queueDepth);
}

PresentationScheduler::WorkerResult PresentationScheduler::submitWorker(
    GraphicsPresentationFrame&& frame,
    const Mode mode)
{
    if (mode == Mode::ExplicitLatest)
    {
        std::optional<Item> replaced;
        bool postWake = false;
        {
            Lock lock(*this);
            if (!sourceRegisteredLocked(frame))
            {
                return {false, kRejected, "source-not-registered", nullptr, std::nullopt};
            }
            if (m_shuttingDown)
            {
                return {false, kRejected, "shutdown-or-no-application", nullptr, std::nullopt};
            }

            ++m_stats.input;
            if (!frame.isRouteCurrent())
            {
                ++m_stats.staleDiscarded;
                return {false, kStaleDiscarded, "route-invalidated-before-admission",
                        nullptr, std::nullopt};
            }

            const std::string sourceKey = frame.sourceId;
            const auto pending = m_latest.find(sourceKey);
            if (pending != m_latest.end())
            {
                // Replace in place: the source keeps its FIFO position, so a
                // fast source cannot jump ahead of sources already waiting.
                // Reuse the source's admission metadata instead of reading the
                // clock again on every coalesced input.
                ++m_stats.coalesced;
                const std::uint64_t admissionSequence = pending->second.admissionSequence;
                const auto admittedAt = pending->second.admittedAt;
                replaced = std::move(pending->second);
                pending->second.frame = std::move(frame);
                pending->second.admissionSequence = admissionSequence;
                pending->second.admittedAt = admittedAt;
            }
            else
            {
                m_latest.emplace(sourceKey, makeItemLocked(std::move(frame), nullptr));
                m_latestOrder.push_back(sourceKey);
            }
            updateQueueStatsLocked();
            if (!m_paused && !m_latestWakePosted)
            {
                m_latestWakePosted = true;
                postWake = true;
            }
        }
        if (postWake)
        {
            m_wake(WakeClass::Latest);
        }

        WorkerResult result;
        result.admitted = true;
        result.replaced = std::move(replaced);
        return result;
    }

    // Worker Ordered and worker Strict share the same bounded FIFO slot.
    bool postWake = false;
    std::shared_ptr<GraphicsPresentationWaiter> waiter;
    {
        Lock lock(*this);
        if (!sourceRegisteredLocked(frame))
        {
            return {false, kRejected, "source-not-registered", nullptr, std::nullopt};
        }
        if (m_shuttingDown)
        {
            return {false, kRejected, "ordered-shutdown-or-no-application",
                    nullptr, std::nullopt};
        }

        ++m_stats.input;
        while (!m_shuttingDown
               && frame.isRouteCurrent()
               && m_ordered.size() >= kFifoCapacity)
        {
            // Producer generations are lock-free. Periodic rechecking releases
            // an Unload-blocked producer without a GUI callback.
            lock.waitFor(10ms);
        }
        if (m_shuttingDown)
        {
            ++m_stats.cancelled;
            return {false, kCancelled, "shutdown-during-ordered-wait",
                    nullptr, std::nullopt};
        }
        if (!frame.isRouteCurrent())
        {
            ++m_stats.staleDiscarded;
            return {false, kStaleDiscarded, "route-invalidated-during-ordered-wait",
                    nullptr, std::nullopt};
        }

        if (mode == Mode::ExplicitStrict)
        {
            waiter = std::make_shared<GraphicsPresentationWaiter>();
        }
        m_ordered.push_back(makeItemLocked(std::move(frame), waiter));
        if (waiter)
        {
            m_activeWaiters.insert(waiter.get());
        }
        updateQueueStatsLocked();
        if (!m_paused && !m_orderedWakePosted)
        {
            m_orderedWakePosted = true;
            postWake = true;
        }
    }
    if (postWake)
    {
        m_wake(WakeClass::Fifo);
    }
    if (!waiter)
    {
        WorkerResult result;
        result.admitted = true;
        return result;
    }

    const bool presented = waiter->wait();
    {
        Lock lock(*this);
        m_activeWaiters.erase(waiter.get());
    }

    WorkerResult result;
    result.admitted = presented;
    result.waiter = std::move(waiter);
    return result;
}

PresentationScheduler::GuiResult PresentationScheduler::submitGui(
    GraphicsPresentationFrame&& frame,
    const Mode mode)
{
    if (mode == Mode::ExplicitLatest)
    {
        std::optional<Item> replaced;
        bool postWake = false;
        {
            Lock lock(*this);
            if (!sourceRegisteredLocked(frame))
            {
                return {false, kRejected, "source-not-registered", {}, std::nullopt, false, std::nullopt};
            }
            if (m_shuttingDown)
            {
                return {false, kRejected, "shutdown-or-no-application", {}, std::nullopt, false, std::nullopt};
            }

            ++m_stats.input;
            if (!frame.isRouteCurrent())
            {
                ++m_stats.staleDiscarded;
                return {false, kStaleDiscarded, "route-invalidated-before-admission",
                        {}, std::nullopt, false, std::nullopt};
            }

            const std::string sourceKey = frame.sourceId;
            const auto pending = m_latest.find(sourceKey);
            if (pending != m_latest.end())
            {
                ++m_stats.coalesced;
                const std::uint64_t admissionSequence = pending->second.admissionSequence;
                const auto admittedAt = pending->second.admittedAt;
                replaced = std::move(pending->second);
                pending->second.frame = std::move(frame);
                pending->second.admissionSequence = admissionSequence;
                pending->second.admittedAt = admittedAt;
            }
            else
            {
                m_latest.emplace(sourceKey, makeItemLocked(std::move(frame), nullptr));
                m_latestOrder.push_back(sourceKey);
            }
            updateQueueStatsLocked();
            if (!m_paused && !m_latestWakePosted)
            {
                m_latestWakePosted = true;
                postWake = true;
            }
        }
        if (postWake)
        {
            m_wake(WakeClass::Latest);
        }

        GuiResult result;
        result.admitted = true;
        result.replaced = std::move(replaced);
        return result;
    }

    if (mode == Mode::ExplicitStrict)
    {
        Lock lock(*this);
        if (!sourceRegisteredLocked(frame))
        {
            return {false, kRejected, "source-not-registered", {}, std::nullopt, false, std::nullopt};
        }
        if (m_shuttingDown)
        {
            return {false, kRejected, "strict-shutdown", {}, std::nullopt, false, std::nullopt};
        }

        ++m_stats.input;
        if (!frame.isRouteCurrent())
        {
            ++m_stats.staleDiscarded;
            return {false, kStaleDiscarded, "strict-route-invalidated-before-admission",
                    {}, std::nullopt, false, std::nullopt};
        }

        GuiResult result;
        result.admitted = true;
        result.applyNow.push_back(makeItemLocked(std::move(frame), nullptr));
        return result;
    }

    std::vector<Item> applyNow;
    std::optional<Item> strictClaim;
    bool deferred = false;
    bool notifyQueue = false;
    {
        Lock lock(*this);
        if (!sourceRegisteredLocked(frame))
        {
            return {false, kRejected, "source-not-registered", {}, std::nullopt, false, std::nullopt};
        }
        if (m_shuttingDown)
        {
            return {false, kRejected, "ordered-shutdown", {}, std::nullopt, false, std::nullopt};
        }
        if (!frame.isRouteCurrent())
        {
            ++m_stats.input;
            ++m_stats.staleDiscarded;
            return {false, kStaleDiscarded, "ordered-route-invalidated-before-admission",
                    {}, std::nullopt, false, std::nullopt};
        }

        if (m_paused)
        {
            if (m_ordered.size() >= kFifoCapacity)
            {
                // A GUI caller cannot block for capacity or overwrite an admitted frame.
                return {false, kRejected, "gui-ordered-slot-full",
                        {}, std::nullopt, false, std::nullopt};
            }
            m_ordered.push_back(makeItemLocked(std::move(frame), nullptr));
            deferred = true;
        }
        else if (!m_ordered.empty() && m_ordered.front().waiter)
        {
            // Claim the older Strict frame and reserve its successor in the same
            // slot. Keep ingress paused through its analysis and paint.
            strictClaim = std::move(m_ordered.front());
            m_ordered.pop_front();
            m_ordered.push_back(makeItemLocked(std::move(frame), nullptr));
            m_paused = true;
            m_preferLatestWake = true;
            deferred = true;
        }
        else
        {
            // Take earlier non-Strict frames. The old wake event clears its flag.
            while (!m_ordered.empty())
            {
                applyNow.push_back(std::move(m_ordered.front()));
                m_ordered.pop_front();
            }
            applyNow.push_back(makeItemLocked(std::move(frame), nullptr));
        }
        ++m_stats.input;
        updateQueueStatsLocked();
        notifyQueue = true;
    }
    if (notifyQueue)
    {
        m_queueChanged.notify_all();
    }

    GuiResult result;
    result.admitted = true;
    result.applyNow = std::move(applyNow);
    result.strictClaim = std::move(strictClaim);
    result.deferred = deferred;
    return result;
}

std::optional<PresentationScheduler::Item> PresentationScheduler::take(const WakeClass cls)
{
    std::optional<Item> item;
    bool notifyQueue = false;
    {
        Lock lock(*this);
        if (cls == WakeClass::Fifo)
        {
            m_orderedWakePosted = false;
            if (!m_shuttingDown && !m_paused && !m_ordered.empty())
            {
                item = std::move(m_ordered.front());
                m_ordered.pop_front();
                m_preferLatestWake = true;
            }
        }
        else
        {
            m_latestWakePosted = false;
            if (!m_shuttingDown && !m_paused && !m_latestOrder.empty())
            {
                const std::string key = std::move(m_latestOrder.front());
                m_latestOrder.pop_front();
                const auto pending = m_latest.find(key);
                if (pending != m_latest.end())
                {
                    item = std::move(pending->second);
                    m_latest.erase(pending);
                    m_preferLatestWake = false;
                }
            }
        }
        updateQueueStatsLocked();
        notifyQueue = !m_shuttingDown && !m_paused;
    }
    if (notifyQueue)
    {
        m_queueChanged.notify_all();
    }
    return item;
}

void PresentationScheduler::setRegisteredSources(
    std::set<std::string> ids,
    std::vector<Item>& cancelledOut)
{
    std::vector<Item> cancelled;
    {
        Lock lock(*this);
        cancelLocked(cancelled);
        m_registeredSources = std::move(ids);
        updateQueueStatsLocked();
    }
    for (Item& item : cancelled)
    {
        cancelledOut.push_back(std::move(item));
    }
    m_queueChanged.notify_all();
}

void PresentationScheduler::pause()
{
    Lock lock(*this);
    m_paused = true;
}

void PresentationScheduler::resume()
{
    std::vector<WakeClass> wakes;
    {
        Lock lock(*this);
        if (m_shuttingDown)
        {
            return;
        }
        m_paused = false;
        rearmLocked(wakes);
    }
    for (const WakeClass cls : wakes)
    {
        m_wake(cls);
    }
}

void PresentationScheduler::rearm()
{
    std::vector<WakeClass> wakes;
    {
        Lock lock(*this);
        rearmLocked(wakes);
    }
    for (const WakeClass cls : wakes)
    {
        m_wake(cls);
    }
}

void PresentationScheduler::rearmLocked(std::vector<WakeClass>& wakes)
{
    if (m_shuttingDown || m_paused)
    {
        return;
    }
    if (!m_ordered.empty() && !m_latest.empty()
        && !m_orderedWakePosted && !m_latestWakePosted)
    {
        // Alternate admission classes so a continuously full FIFO cannot starve
        // LatestOnly, and vice versa.
        if (m_preferLatestWake)
        {
            m_latestWakePosted = true;
            wakes.push_back(WakeClass::Latest);
        }
        else
        {
            m_orderedWakePosted = true;
            wakes.push_back(WakeClass::Fifo);
        }
        return;
    }
    if (!m_ordered.empty() && !m_orderedWakePosted)
    {
        m_orderedWakePosted = true;
        wakes.push_back(WakeClass::Fifo);
    }
    if (!m_latest.empty() && !m_latestWakePosted)
    {
        m_latestWakePosted = true;
        wakes.push_back(WakeClass::Latest);
    }
}

void PresentationScheduler::cancelLocked(std::vector<Item>& cancelledOut)
{
    std::uint64_t cancelled = 0;
    for (Item& item : m_ordered)
    {
        if (item.waiter)
        {
            item.waiter->complete(false);
        }
        cancelledOut.push_back(std::move(item));
        ++cancelled;
    }
    for (const std::string& key : m_latestOrder)
    {
        const auto pending = m_latest.find(key);
        if (pending == m_latest.end())
        {
            continue;
        }
        // LatestOnly items never carry a waiter; Strict waiters stay in the FIFO
        // or in m_activeWaiters after take().
        cancelledOut.push_back(std::move(pending->second));
        ++cancelled;
    }
    m_ordered.clear();
    m_latest.clear();
    m_latestOrder.clear();
    m_stats.cancelled += cancelled;
    updateQueueStatsLocked();
}

void PresentationScheduler::cancelAll(const char* /*reason*/, std::vector<Item>& cancelledOut)
{
    std::vector<Item> cancelled;
    {
        Lock lock(*this);
        cancelLocked(cancelled);
    }
    for (Item& item : cancelled)
    {
        cancelledOut.push_back(std::move(item));
    }
    m_queueChanged.notify_all();
}

void PresentationScheduler::shutdown(std::vector<Item>& cancelledOut)
{
    std::vector<Item> cancelled;
    {
        Lock lock(*this);
        if (m_shuttingDown)
        {
            return;
        }
        m_shuttingDown = true;
        cancelLocked(cancelled);
        for (GraphicsPresentationWaiter* waiter : m_activeWaiters)
        {
            if (waiter != nullptr)
            {
                waiter->complete(false);
            }
        }
    }
    for (Item& item : cancelled)
    {
        cancelledOut.push_back(std::move(item));
    }
    m_queueChanged.notify_all();
}

GraphicsPresentationStats PresentationScheduler::stats() const
{
    Lock lock(*this);
    return m_stats;
}

void PresentationScheduler::resetStats()
{
    Lock lock(*this);
    m_stats = {};
    updateQueueStatsLocked();
}

bool PresentationScheduler::isPaused() const
{
    Lock lock(*this);
    return m_paused;
}

bool PresentationScheduler::isShuttingDown() const
{
    Lock lock(*this);
    return m_shuttingDown;
}

bool PresentationScheduler::isIdle() const
{
    Lock lock(*this);
    return !m_shuttingDown && m_ordered.empty() && m_latest.empty();
}

void PresentationScheduler::recordApplied(const bool presented)
{
    Lock lock(*this);
    ++(presented ? m_stats.presented : m_stats.skipped);
}

void PresentationScheduler::recordStaleDiscarded()
{
    Lock lock(*this);
    ++m_stats.staleDiscarded;
}

void PresentationScheduler::recordCancelled()
{
    Lock lock(*this);
    ++m_stats.cancelled;
}

#ifdef GRAPHICSENGINE_TESTING
bool PresentationScheduler::lockHeldByCurrentThread() const
{
    return m_lockOwner.load(std::memory_order_relaxed) == std::this_thread::get_id();
}
#endif

}
