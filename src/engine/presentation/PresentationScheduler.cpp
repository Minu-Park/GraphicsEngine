#include "engine/presentation/PresentationScheduler.h"

#include <algorithm>
#include <cassert>
#include <limits>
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

PresentationScheduler::PresentationScheduler(
    WakeFn wake, std::shared_ptr<graphics::PresentationPaintCounters> paintCounters,
    const std::uint64_t managedDomain)
    : m_wake(std::move(wake))
    , m_managedDomain(managedDomain)
    , m_paintCounters(paintCounters ? std::move(paintCounters)
                                    : std::make_shared<graphics::PresentationPaintCounters>())
{
}

PresentationScheduler::~PresentationScheduler()
{
    assert(m_shuttingDown);
}

GraphicsDisplayQueuePolicy PresentationScheduler::policyForLocked(const Mode mode) const
{
    switch (mode)
    {
    case Mode::ExplicitLatest:
        return GraphicsDisplayQueuePolicy::LatestOnly;
    case Mode::ExplicitOrdered:
    case Mode::ExplicitStrict:
        return GraphicsDisplayQueuePolicy::Ordered;
    case Mode::Configured:
        break;
    }
    return m_configRequested.policy;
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
    std::shared_ptr<GraphicsPresentationWaiter> waiter,
    const GraphicsDisplayQueuePolicy policy,
    const std::uint64_t bytes)
{
    Item item;
    item.frame = std::move(frame);
    item.waiter = std::move(waiter);
    item.admissionSequence = ++m_admissionSequence;
    item.admittedAt = std::chrono::steady_clock::now();
    item.bytes = bytes;
    item.configEpoch = m_configEpoch;
    item.admittedAs = policy;
    item.sourceId = item.frame.sourceId;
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

bool PresentationScheduler::hasOldEpochLocked() const
{
    return m_oldEpochItems > 0U;
}

void PresentationScheduler::updateConfigStateLocked()
{
    m_oldEpochItems = 0;
    for (const auto& item : m_ordered) if (item.configEpoch < m_configEpoch) ++m_oldEpochItems;
    for (const auto& item : m_latest) if (item.second.configEpoch < m_configEpoch) ++m_oldEpochItems;
    const bool pending = hasOldEpochLocked();
    m_configPending = pending;
    if (!pending)
    {
        m_configEffective = m_configRequested;
        m_configPendingReason.clear();
    }
}

std::uint64_t PresentationScheduler::minEpochLocked() const
{
    std::uint64_t minimum = (std::numeric_limits<std::uint64_t>::max)();
    for (const Item& item : m_ordered)
    {
        minimum = std::min(minimum, item.configEpoch);
    }
    for (const auto& entry : m_latest)
    {
        minimum = std::min(minimum, entry.second.configEpoch);
    }
    return minimum;
}

bool PresentationScheduler::fifoEligibleLocked() const
{
    if (m_ordered.empty())
    {
        return false;
    }
    return m_ordered.front().configEpoch == minEpochLocked();
}

bool PresentationScheduler::latestSourceBlockedLocked(const Item& item) const
{
    for (const Item& fifo : m_ordered)
    {
        if (fifo.sourceId == item.sourceId
            && fifo.admissionSequence < item.admissionSequence)
        {
            return true;
        }
    }
    return false;
}

std::optional<std::size_t> PresentationScheduler::latestEligibleIndexLocked() const
{
    if (m_latestOrder.empty())
    {
        return std::nullopt;
    }
    const std::uint64_t minimum = minEpochLocked();
    for (std::size_t index = 0; index < m_latestOrder.size(); ++index)
    {
        const auto item = m_latest.find(m_latestOrder[index]);
        if (item == m_latest.end() || item->second.configEpoch != minimum)
        {
            continue;
        }
        if (latestSourceBlockedLocked(item->second))
        {
            continue;
        }
        return index;
    }
    return std::nullopt;
}

GraphicsSubmitStatus PresentationScheduler::fifoStatusLocked(
    const std::uint64_t distinctDelta, const std::uint64_t totalBytes) const
{
    const GraphicsPresentationConfig& config = m_configRequested;
    if (config.exceedsFrameCeiling(totalBytes))
    {
        return GraphicsSubmitStatus::Oversize;
    }
    const std::uint64_t pending = m_ledger.pendingBytes();
    if (totalBytes > config.maxPendingBytes && m_ledger.pendingCount() > 0U)
    {
        // A worker with an oversize frame never waits for an exclusive view,
        // even when the FIFO slot count is also full.
        return GraphicsSubmitStatus::Oversize;
    }
    if (m_ordered.size() >= config.maxPendingFrames)
    {
        return GraphicsSubmitStatus::RejectedCapacity;
    }
    if (pending + distinctDelta <= config.maxPendingBytes)
    {
        return GraphicsSubmitStatus::Accepted;
    }
    if (totalBytes > config.maxPendingBytes && m_ledger.pendingCount() == 0U)
    {
        return GraphicsSubmitStatus::Accepted;
    }
    return GraphicsSubmitStatus::RejectedCapacity;
}

PresentationScheduler::LatestAdmission PresentationScheduler::admitLatestLocked(
    GraphicsPresentationFrame& frame,
    const std::string& sourceId,
    const GraphicsDisplayQueuePolicy policy,
    PresentationByteLedger::Storage& storage,
    const std::uint64_t totalBytes,
    const std::uint64_t distinctDelta)
{
    LatestAdmission result;
    // `frame` is moved on admission; keep the key alive for the map and stats.
    const std::string sourceKey = sourceId;
    result.totalBytes = totalBytes;
    const GraphicsPresentationConfig& config = m_configRequested;
    // A frame above the pending cap is admitted only exclusively (nothing else
    // pending, or replacing this source's only slot); otherwise it is Oversize.
    const bool aboveCap = result.totalBytes > config.maxPendingBytes;
    if (config.exceedsFrameCeiling(result.totalBytes))
    {
        result.status = GraphicsSubmitStatus::Oversize;
        return result;
    }

    const auto pending = m_latest.find(sourceKey);
    if (aboveCap && m_ledger.pendingCount() > (pending == m_latest.end() ? 0U : 1U))
    {
        result.status = GraphicsSubmitStatus::Oversize;
        return result;
    }
    if (pending == m_latest.end())
    {
        const std::uint64_t before = m_ledger.pendingBytes();
        if ((!aboveCap && before + distinctDelta <= config.maxPendingBytes)
            || (aboveCap && m_ledger.pendingCount() == 0U))
        {
            Item item = makeItemLocked(
                std::move(frame), nullptr, policy, result.totalBytes);
            result.sequence = item.admissionSequence;
            m_ledger.addFrame(item.admissionSequence, std::move(storage));
            m_latest.emplace(sourceKey, std::move(item));
            m_latestOrder.push_back(sourceKey);
            result.status = GraphicsSubmitStatus::Accepted;
            updateQueueStatsLocked();
            updateConfigStateLocked();
            return result;
        }
        result.status = aboveCap ? GraphicsSubmitStatus::Oversize
                                 : GraphicsSubmitStatus::RejectedCapacity;
        return result;
    }

    Item& old = pending->second;
    const std::uint64_t after = m_ledger.distinctAfterReplace(old.admissionSequence, storage);
    // This source being the only pending slot lets an above-cap frame replace
    // it exclusively, up to the hard ceiling.
    const bool exclusive = aboveCap && m_ledger.pendingCount() == 1U;
    if ((aboveCap && !exclusive) || (after > config.maxPendingBytes && !exclusive))
    {
        result.status = aboveCap ? GraphicsSubmitStatus::Oversize
                                 : GraphicsSubmitStatus::RejectedCapacity;
        return result;
    }
    m_stats.peakTransientPendingBytes = std::max(
        m_stats.peakTransientPendingBytes,
        m_ledger.pendingBytes() + distinctDelta);
    // A replacement is a newer admission: it takes a fresh sequence so the
    // per-source barrier keeps it behind older FIFO frames of the same source.
    // The slot keeps its round-robin position and its age.
    const std::uint64_t oldSequence = old.admissionSequence;
    const std::uint64_t sequence = ++m_admissionSequence;
    const auto admittedAt = old.admittedAt;
    result.replaced = retireLatestSlotLocked(old, sourceStatsLocked(sourceKey));
    result.coalesced = true;
    Item item;
    item.frame = std::move(frame);
    item.waiter = nullptr;
    item.admissionSequence = sequence;
    item.admittedAt = admittedAt;
    item.bytes = result.totalBytes;
    item.configEpoch = m_configEpoch;
    item.admittedAs = policy;
    item.sourceId = item.frame.sourceId;
    m_ledger.replaceFrame(oldSequence, sequence, std::move(storage));
    pending->second = std::move(item);
    result.sequence = sequence;
    result.status = GraphicsSubmitStatus::ReplacedPending;
    updateQueueStatsLocked();
    updateConfigStateLocked();
    return result;
}

PresentationScheduler::Item PresentationScheduler::retireLatestSlotLocked(
    Item& old, GraphicsSourcePresentationStats& source)
{
    if (old.configEpoch < m_configEpoch && m_oldEpochItems > 0U)
    {
        --m_oldEpochItems;
    }
    ++m_stats.coalesced;
    ++source.coalesced;
    return std::move(old);
}

GraphicsSourcePresentationStats& PresentationScheduler::sourceStatsLocked(
    const std::string& sourceId)
{
    (void)m_paintCounters->ensureSlot(sourceId);
    for (GraphicsSourcePresentationStats& stats : m_perSource)
    {
        if (stats.sourceId == sourceId)
        {
            return stats;
        }
    }
    m_perSource.push_back({sourceId});
    return m_perSource.back();
}

void PresentationScheduler::noteAdmissionWaitLocked(const std::chrono::nanoseconds wait)
{
    const auto count = wait.count() < 0 ? std::int64_t(0) : wait.count();
    const std::uint64_t nanoseconds = static_cast<std::uint64_t>(count);
    ++m_stats.admissionWaitCount;
    if (m_stats.admissionWaitTotalNs
        <= (std::numeric_limits<std::uint64_t>::max)() - nanoseconds)
    {
        m_stats.admissionWaitTotalNs += nanoseconds;
    }
    else
    {
        m_stats.admissionWaitTotalNs = (std::numeric_limits<std::uint64_t>::max)();
    }
    m_stats.admissionWaitMaxNs = std::max(m_stats.admissionWaitMaxNs, nanoseconds);
}

void PresentationScheduler::popTicketLocked(const std::uint64_t ticket)
{
    const auto found = std::find(m_tickets.begin(), m_tickets.end(), ticket);
    if (found != m_tickets.end())
    {
        m_tickets.erase(found);
    }
}

std::vector<PresentationScheduler::Item> PresentationScheduler::drainPendingForGuiLocked()
{
    std::vector<Item> items;
    items.reserve(m_ordered.size() + m_latest.size());
    for (Item& item : m_ordered)
    {
        if (item.configEpoch < m_configEpoch && m_oldEpochItems > 0U)
        {
            --m_oldEpochItems;
        }
        m_ledger.markTaken(item.admissionSequence);
        items.push_back(std::move(item));
    }
    m_ordered.clear();
    for (const std::string& key : m_latestOrder)
    {
        const auto found = m_latest.find(key);
        if (found == m_latest.end())
        {
            continue;
        }
        Item& item = found->second;
        if (item.configEpoch < m_configEpoch && m_oldEpochItems > 0U)
        {
            --m_oldEpochItems;
        }
        m_ledger.markTaken(item.admissionSequence);
        items.push_back(std::move(item));
    }
    m_latest.clear();
    m_latestOrder.clear();
    std::sort(items.begin(), items.end(), [](const Item& left, const Item& right)
    {
        return left.admissionSequence < right.admissionSequence;
    });
    updateQueueStatsLocked();
    updateConfigStateLocked();
    return items;
}

void PresentationScheduler::cancelLocked(std::vector<Item>& cancelledOut)
{
    std::uint64_t cancelled = 0;
    for (Item& item : m_ordered)
    {
        m_ledger.removeFrame(item.admissionSequence);
        m_paintCounters->noteSourceCancelled(m_paintCounters->ensureSlot(item.sourceId));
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
        m_ledger.removeFrame(pending->second.admissionSequence);
        m_paintCounters->noteSourceCancelled(
            m_paintCounters->ensureSlot(pending->second.sourceId));
        if (pending->second.waiter)
        {
            pending->second.waiter->complete(false);
        }
        cancelledOut.push_back(std::move(pending->second));
        ++cancelled;
    }
    m_ordered.clear();
    m_latest.clear();
    m_latestOrder.clear();
    m_oldEpochItems = 0;
    m_stats.cancelled += cancelled;
    updateQueueStatsLocked();
    updateConfigStateLocked();
}

void PresentationScheduler::rearmLocked(std::vector<WakeClass>& wakes)
{
    if (m_shuttingDown || m_paused)
    {
        return;
    }
    const bool fifoReady = fifoEligibleLocked();
    const bool latestReady = latestEligibleIndexLocked().has_value();
    bool fifo = fifoReady && !m_fifoWakePosted;
    bool latest = latestReady && !m_latestWakePosted;
    if (fifo && latest)
    {
        if (m_preferLatestWake)
        {
            latest = false;
            m_latestWakePosted = true;
            wakes.push_back(WakeClass::Latest);
        }
        else
        {
            fifo = false;
            m_fifoWakePosted = true;
            wakes.push_back(WakeClass::Fifo);
        }
        return;
    }
    if (fifo)
    {
        m_fifoWakePosted = true;
        wakes.push_back(WakeClass::Fifo);
    }
    if (latest)
    {
        m_latestWakePosted = true;
        wakes.push_back(WakeClass::Latest);
    }
}

template <class Result>
void PresentationScheduler::rejectLocked(Result& result, GraphicsSourcePresentationStats& source,
                                         const GraphicsSubmitStatus status, const char* reason)
{
    switch (status)
    {
    case GraphicsSubmitStatus::Oversize:
        ++m_stats.oversize;
        break;
    case GraphicsSubmitStatus::RejectedCapacity:
        ++m_stats.rejectedCapacity;
        break;
    case GraphicsSubmitStatus::Stale:
        ++m_stats.staleDiscarded;
        m_paintCounters->noteSourceStaleDiscarded(m_paintCounters->ensureSlot(source.sourceId));
        break;
    case GraphicsSubmitStatus::WrongStorageDomain:
        ++m_stats.wrongStorageDomain;
        break;
    case GraphicsSubmitStatus::InvalidPayload:
        ++m_stats.invalidPayload;
        break;
    default:
        assert(false && "rejectLocked: not a counted rejection");
        break;
    }
    ++source.rejected;
    result.submission.status = status;
    result.outcome = status == GraphicsSubmitStatus::Stale ? kStaleDiscarded : kRejected;
    result.reason = reason;
}

template <class Result>
void PresentationScheduler::finishLatestLocked(Result& result, LatestAdmission&& admission,
                                               GraphicsSourcePresentationStats& source,
                                               std::vector<WakeClass>& wakes, const bool rearmAll)
{
    result.submission.status = admission.status;
    result.submission.admissionSequence = admission.sequence;
    result.replaced = std::move(admission.replaced);
    if (!result.submission.admitted())
    {
        rejectLocked(result, source, admission.status,
                     admission.status == GraphicsSubmitStatus::Oversize ? "oversize" : "capacity");
        return;
    }
    result.submission.configEpoch = m_configEpoch;
    if (rearmAll)
    {
        rearmLocked(wakes);
    }
    else if (!m_paused && !m_latestWakePosted)
    {
        m_latestWakePosted = true;
        wakes.push_back(WakeClass::Latest);
    }
}

PresentationScheduler::WorkerResult PresentationScheduler::submitWorker(
    GraphicsPresentationFrame&& frame,
    const Mode mode)
{
    WorkerResult result;
    result.submission.status = GraphicsSubmitStatus::ShuttingDown;
    std::vector<WakeClass> wakes;
    {
        Lock lock(*this);
        do
        {
            if (!sourceRegisteredLocked(frame))
            {
                ++m_stats.unregisteredSource;
                result.submission.status = GraphicsSubmitStatus::UnregisteredSource;
                result.outcome = kRejected;
                result.reason = "source-not-registered";
                break;
            }
            const GraphicsDisplayQueuePolicy policy = policyForLocked(mode);
            if (m_shuttingDown)
            {
                result.outcome = kRejected;
                result.reason = policy == GraphicsDisplayQueuePolicy::LatestOnly
                    ? "shutdown-or-no-application" : "ordered-shutdown-or-no-application";
                break;
            }

            result.submission.admittedAs = policy;
            result.submission.configEpoch = m_configEpoch;
            ++m_stats.input;
            const std::string& sourceId = frame.sourceId;
            const std::uint64_t sourceGeneration = m_sourceGeneration;
            GraphicsSourcePresentationStats& source = sourceStatsLocked(sourceId);
            ++source.input;

            if (!frame.isRouteCurrent())
            {
                rejectLocked(result, source, GraphicsSubmitStatus::Stale, "route-invalidated-before-admission");
                break;
            }
            if (mode == Mode::Configured && !frame.payload.isValid())
            {
                rejectLocked(result, source, GraphicsSubmitStatus::InvalidPayload, "invalid-payload");
                break;
            }

            PresentationByteLedger::Storage storage;
            std::uint64_t total = 0;
            std::uint64_t delta = 0;
            storage = m_ledger.collect(frame.payload);
            if (m_managedDomain != 0U && !m_ledger.belongsToDomain(storage, m_managedDomain))
            {
                rejectLocked(result, source, GraphicsSubmitStatus::WrongStorageDomain, "wrong-storage-domain");
                break;
            }
            total = m_ledger.frameBytes(storage);
            delta = m_ledger.distinctDelta(storage);
            m_lastFrameBytes = total;
            if (m_configRequested.exceedsFrameCeiling(total))
            {
                rejectLocked(result, source, GraphicsSubmitStatus::Oversize, "oversize");
                break;
            }

            if (policy == GraphicsDisplayQueuePolicy::LatestOnly)
            {
                finishLatestLocked(result,
                    admitLatestLocked(frame, frame.sourceId, policy, storage, total, delta),
                    source, wakes, false);
                break;
            }

            std::shared_ptr<GraphicsPresentationWaiter> waiter;
            if (mode == Mode::ExplicitStrict)
            {
                waiter = std::make_shared<GraphicsPresentationWaiter>();
            }
            GraphicsSubmitStatus status = fifoStatusLocked(delta, total);
            if (status == GraphicsSubmitStatus::Oversize)
            {
                ++m_stats.oversize;
                ++source.rejected;
                result.submission.status = status;
                result.outcome = kRejected;
                result.reason = "oversize";
                break;
            }

            bool admitted = false;
            if (status == GraphicsSubmitStatus::Accepted && m_tickets.empty())
            {
                Item item = makeItemLocked(std::move(frame), waiter, policy, total);
                result.submission.admissionSequence = item.admissionSequence;
                result.submission.configEpoch = item.configEpoch;
                if (waiter)
                {
                    m_activeWaiters.insert(waiter.get());
                }
                m_ledger.addFrame(item.admissionSequence, std::move(storage));
                m_ordered.push_back(std::move(item));
                result.submission.status = GraphicsSubmitStatus::Accepted;
                admitted = true;
            }
            else
            {
                const std::uint64_t ticket = ++m_nextTicket;
                m_tickets.push_back(ticket);
                const auto waitStart = std::chrono::steady_clock::now();
                bool switchedToLatest = false;
                while (true)
                {
                    if (m_shuttingDown)
                    {
                        ++m_stats.cancelled;
                        m_paintCounters->noteSourceCancelled(
                            m_paintCounters->ensureSlot(sourceId));
                        popTicketLocked(ticket);
                        result.submission.status = GraphicsSubmitStatus::ShuttingDown;
                        result.outcome = kCancelled;
                        result.reason = "shutdown-during-ordered-wait";
                        break;
                    }
                    if (sourceGeneration != m_sourceGeneration)
                    {
                        popTicketLocked(ticket);
                        rejectLocked(result, sourceStatsLocked(sourceId), GraphicsSubmitStatus::Stale, "source-reregistered-during-ordered-wait");
                        break;
                    }
                    if (!frame.isRouteCurrent())
                    {
                        popTicketLocked(ticket);
                        rejectLocked(result, sourceStatsLocked(sourceId), GraphicsSubmitStatus::Stale, "route-invalidated-during-ordered-wait");
                        break;
                    }
                    if (mode == Mode::Configured
                        && m_configRequested.policy == GraphicsDisplayQueuePolicy::LatestOnly)
                    {
                        // The configured policy changed while this worker waited:
                        // re-evaluate as LatestOnly instead of waiting for a FIFO
                        // credit the new policy no longer needs.
                        popTicketLocked(ticket);
                        switchedToLatest = true;
                        break;
                    }

                    const std::uint64_t currentDelta =
                        m_ledger.distinctDelta(storage);
                    const GraphicsSubmitStatus currentStatus =
                        fifoStatusLocked(currentDelta, total);
                    if (currentStatus == GraphicsSubmitStatus::Oversize)
                    {
                        popTicketLocked(ticket);
                        rejectLocked(result, sourceStatsLocked(sourceId), GraphicsSubmitStatus::Oversize, "oversize");
                        break;
                    }
                    if (!m_tickets.empty() && m_tickets.front() == ticket
                        && currentStatus == GraphicsSubmitStatus::Accepted)
                    {
                        popTicketLocked(ticket);
                        Item item = makeItemLocked(std::move(frame), waiter, policy, total);
                        result.submission.admissionSequence = item.admissionSequence;
                        result.submission.configEpoch = item.configEpoch;
                        if (waiter)
                        {
                            m_activeWaiters.insert(waiter.get());
                        }
                        m_ledger.addFrame(item.admissionSequence, std::move(storage));
                        m_ordered.push_back(std::move(item));
                        result.submission.status = GraphicsSubmitStatus::Accepted;
                        admitted = true;
                        break;
                    }
                    lock.waitFor(10ms);
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - waitStart);
                noteAdmissionWaitLocked(elapsed);
                result.submission.admissionWait = elapsed;
                if (switchedToLatest)
                {
                    result.submission.admittedAs = GraphicsDisplayQueuePolicy::LatestOnly;
                    auto& latestSource = sourceStatsLocked(sourceId);
                    finishLatestLocked(result,
                        admitLatestLocked(frame, frame.sourceId,
                                          GraphicsDisplayQueuePolicy::LatestOnly, storage, total,
                                          m_ledger.distinctDelta(storage)),
                        latestSource, wakes, false);
                    break;
                }
            }

            if (admitted)
            {
                updateQueueStatsLocked();
                updateConfigStateLocked();
                if (!m_paused && !m_fifoWakePosted)
                {
                    m_fifoWakePosted = true;
                    wakes.push_back(WakeClass::Fifo);
                }
                result.waiter = waiter;
            }
        } while (false);
    }

    for (const WakeClass cls : wakes)
    {
        m_wake(cls);
    }
    if (result.waiter)
    {
        result.completed = result.waiter->wait();
        Lock lock(*this);
        m_activeWaiters.erase(result.waiter.get());
    }
    return result;
}

PresentationScheduler::GuiResult PresentationScheduler::submitGui(
    GraphicsPresentationFrame&& frame,
    const Mode mode)
{
    GuiResult result;
    result.submission.status = GraphicsSubmitStatus::ShuttingDown;
    std::vector<WakeClass> wakes;
    bool notifyQueue = false;
    {
        Lock lock(*this);
        do
        {
            if (!sourceRegisteredLocked(frame))
            {
                ++m_stats.unregisteredSource;
                result.submission.status = GraphicsSubmitStatus::UnregisteredSource;
                result.outcome = kRejected;
                result.reason = "source-not-registered";
                break;
            }
            const GraphicsDisplayQueuePolicy policy = policyForLocked(mode);
            if (m_shuttingDown)
            {
                result.outcome = kRejected;
                if (mode == Mode::ExplicitStrict)
                {
                    result.reason = "strict-shutdown";
                }
                else
                {
                    result.reason = policy == GraphicsDisplayQueuePolicy::LatestOnly
                        ? "shutdown-or-no-application" : "ordered-shutdown";
                }
                break;
            }

            result.submission.admittedAs = policy;
            result.submission.configEpoch = m_configEpoch;

            // Preserve the existing GUI rule: a full paused slot rejects without
            // counting an admitted input. Other GUI capacity rejections are
            // still terminal submissions.
            if (policy == GraphicsDisplayQueuePolicy::Ordered && m_paused
                && m_ordered.size() >= m_configRequested.maxPendingFrames)
            {
                result.submission.status = GraphicsSubmitStatus::RejectedCapacity;
                result.outcome = kRejected;
                result.reason = "gui-ordered-slot-full";
                break;
            }

            ++m_stats.input;
            GraphicsSourcePresentationStats& source = sourceStatsLocked(frame.sourceId);
            ++source.input;
            if (!frame.isRouteCurrent())
            {
                rejectLocked(result, source, GraphicsSubmitStatus::Stale, "ordered-route-invalidated-before-admission");
                break;
            }
            if (mode == Mode::Configured && !frame.payload.isValid())
            {
                rejectLocked(result, source, GraphicsSubmitStatus::InvalidPayload, "invalid-payload");
                break;
            }

            const bool configured = mode == Mode::Configured;
            PresentationByteLedger::Storage storage;
            std::uint64_t total = 0;
            std::uint64_t delta = 0;
            storage = m_ledger.collect(frame.payload);
            if (m_managedDomain != 0U && !m_ledger.belongsToDomain(storage, m_managedDomain))
            {
                rejectLocked(result, source, GraphicsSubmitStatus::WrongStorageDomain, "wrong-storage-domain");
                break;
            }
            total = m_ledger.frameBytes(storage);
            delta = m_ledger.distinctDelta(storage);
            m_lastFrameBytes = total;
            if (m_configRequested.exceedsFrameCeiling(total))
            {
                rejectLocked(result, source, GraphicsSubmitStatus::Oversize, "oversize");
                break;
            }

            // A queued Strict item fences the view like a pause: nothing may be
            // applied past it before its paint completes.
            const bool hasWaiter = std::any_of(
                m_ordered.cbegin(), m_ordered.cend(),
                [](const Item& item) { return item.waiter != nullptr; });
            if (configured)
            {
                // Not paused and no Strict fence: apply before return. The
                // backlog snapshot and this frame leave the pending set, so no
                // FIFO credit is taken from a waiting worker and only the hard
                // frame ceiling checked above can reject the frame.
                const bool syncGui = !m_paused && !hasWaiter;
                if (syncGui)
                {
                    if (policy == GraphicsDisplayQueuePolicy::LatestOnly)
                    {
                        // The new frame supersedes this source's pending slot.
                        const auto pending = m_latest.find(frame.sourceId);
                        if (pending != m_latest.end())
                        {
                            m_ledger.removeFrame(pending->second.admissionSequence);
                            result.replaced = retireLatestSlotLocked(pending->second, source);
                            m_latest.erase(pending);
                            m_latestOrder.erase(
                                std::remove(m_latestOrder.begin(), m_latestOrder.end(),
                                            frame.sourceId),
                                m_latestOrder.end());
                        }
                    }
                    // Snapshot only: frames admitted during the synchronous
                    // apply wait for the next wake.
                    result.applyNow = drainPendingForGuiLocked();
                    Item item = makeItemLocked(std::move(frame), nullptr, policy, total);
                    m_ledger.addDirectInFlight(item.admissionSequence, std::move(storage));
                    result.submission.admissionSequence = item.admissionSequence;
                    // Applied before return: the superseded slot is reported
                    // through `replaced`, not as a pending replacement.
                    result.submission.status = GraphicsSubmitStatus::Accepted;
                    result.applyNow.push_back(std::move(item));
                    updateQueueStatsLocked();
                    updateConfigStateLocked();
                    notifyQueue = true;
                    break;
                }
                if (policy == GraphicsDisplayQueuePolicy::LatestOnly)
                {
                    // Paused or fenced: the frame waits in its slot.
                    finishLatestLocked(result,
                        admitLatestLocked(frame, frame.sourceId, policy, storage, total, delta),
                        source, wakes, true);
                    break;
                }
                // Paused or fenced Ordered falls through to the shared GUI
                // Ordered admission below.
            }
            else if (policy == GraphicsDisplayQueuePolicy::LatestOnly)
            {
                finishLatestLocked(result,
                    admitLatestLocked(frame, frame.sourceId, policy, storage, total, delta),
                    source, wakes, false);
                break;
            }

            if (mode == Mode::ExplicitStrict)
            {
                if (total > m_configRequested.maxPendingBytes
                    && m_ledger.pendingCount() > 0U)
                {
                    rejectLocked(result, source, GraphicsSubmitStatus::Oversize, "oversize");
                    break;
                }
                Item item = makeItemLocked(
                    std::move(frame), nullptr, GraphicsDisplayQueuePolicy::Ordered, total);
                m_ledger.addDirectInFlight(item.admissionSequence, std::move(storage));
                result.submission.admissionSequence = item.admissionSequence;
                result.submission.status = GraphicsSubmitStatus::Accepted;
                result.applyNow.push_back(std::move(item));
                break;
            }

            // GUI Ordered.
            if (total > m_configRequested.maxPendingBytes
                && m_ledger.pendingCount() > 0U)
            {
                rejectLocked(result, source, GraphicsSubmitStatus::Oversize, "oversize");
                break;
            }

            if (m_paused)
            {
                if (m_ledger.pendingBytes() + delta
                    > m_configRequested.maxPendingBytes)
                {
                    rejectLocked(result, source, GraphicsSubmitStatus::RejectedCapacity, "capacity");
                    break;
                }
                Item item = makeItemLocked(
                    std::move(frame), nullptr, GraphicsDisplayQueuePolicy::Ordered, total);
                m_ledger.addFrame(item.admissionSequence, std::move(storage));
                result.submission.admissionSequence = item.admissionSequence;
                m_ordered.push_back(std::move(item));
                result.submission.status = GraphicsSubmitStatus::Accepted;
                result.deferred = true;
                updateQueueStatsLocked();
                updateConfigStateLocked();
                notifyQueue = true;
                break;
            }

            if (!m_tickets.empty())
            {
                rejectLocked(result, source, GraphicsSubmitStatus::RejectedCapacity, "earlier-worker-ticket");
                break;
            }

            if (!m_ordered.empty() && m_ordered.front().waiter)
            {
                if (total > m_configRequested.maxPendingBytes
                    && m_ledger.pendingCount() > 1U)
                {
                    rejectLocked(result, source, GraphicsSubmitStatus::Oversize, "oversize");
                    break;
                }
                result.strictClaim = std::move(m_ordered.front());
                m_ordered.pop_front();
                m_ledger.markTaken(result.strictClaim->admissionSequence);
                Item item = makeItemLocked(
                    std::move(frame), nullptr, GraphicsDisplayQueuePolicy::Ordered, total);
                m_ledger.addFrame(item.admissionSequence, std::move(storage));
                result.submission.admissionSequence = item.admissionSequence;
                m_ordered.push_back(std::move(item));
                m_paused = true;
                m_preferLatestWake = true;
                result.submission.status = GraphicsSubmitStatus::Accepted;
                result.deferred = true;
                updateQueueStatsLocked();
                updateConfigStateLocked();
                notifyQueue = true;
                break;
            }

            if (m_ordered.size() >= m_configRequested.maxPendingFrames)
            {
                rejectLocked(result, source, GraphicsSubmitStatus::RejectedCapacity, "gui-ordered-slot-full");
                break;
            }

            if (hasWaiter)
            {
                // A Strict frame queued behind the head is a fence: nothing
                // may be applied past it before its paint. Defer this frame
                // behind it with the free FIFO credit.
                if (m_ledger.pendingBytes() + delta
                    > m_configRequested.maxPendingBytes)
                {
                    rejectLocked(result, source, GraphicsSubmitStatus::RejectedCapacity, "capacity");
                    break;
                }
                Item item = makeItemLocked(
                    std::move(frame), nullptr, GraphicsDisplayQueuePolicy::Ordered, total);
                m_ledger.addFrame(item.admissionSequence, std::move(storage));
                result.submission.admissionSequence = item.admissionSequence;
                m_ordered.push_back(std::move(item));
                result.submission.status = GraphicsSubmitStatus::Accepted;
                result.deferred = true;
                updateQueueStatsLocked();
                updateConfigStateLocked();
                rearmLocked(wakes);
                notifyQueue = true;
                break;
            }

            while (!m_ordered.empty())
            {
                Item earlier = std::move(m_ordered.front());
                assert(!earlier.waiter);
                m_ordered.pop_front();
                m_ledger.markTaken(earlier.admissionSequence);
                result.applyNow.push_back(std::move(earlier));
            }
            Item item = makeItemLocked(
                std::move(frame), nullptr, GraphicsDisplayQueuePolicy::Ordered, total);
            m_ledger.addDirectInFlight(item.admissionSequence, std::move(storage));
            result.submission.admissionSequence = item.admissionSequence;
            result.applyNow.push_back(std::move(item));
            result.submission.status = GraphicsSubmitStatus::Accepted;
            updateQueueStatsLocked();
            updateConfigStateLocked();
            notifyQueue = true;
        } while (false);
    }

    if (notifyQueue)
    {
        m_queueChanged.notify_all();
    }
    for (const WakeClass cls : wakes)
    {
        m_wake(cls);
    }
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
            m_fifoWakePosted = false;
            if (!m_shuttingDown && !m_paused && fifoEligibleLocked())
            {
                item = std::move(m_ordered.front());
                m_ordered.pop_front();
                m_preferLatestWake = true;
                if (item->configEpoch < m_configEpoch && m_oldEpochItems > 0U)
                {
                    --m_oldEpochItems;
                }
                m_ledger.markTaken(item->admissionSequence);
                updateQueueStatsLocked();
                updateConfigStateLocked();
            }
        }
        else
        {
            m_latestWakePosted = false;
            if (!m_shuttingDown && !m_paused)
            {
                const auto index = latestEligibleIndexLocked();
                if (index.has_value())
                {
                    const std::string key = std::move(m_latestOrder[*index]);
                    m_latestOrder.erase(m_latestOrder.begin()
                        + static_cast<std::ptrdiff_t>(*index));
                    const auto pending = m_latest.find(key);
                    if (pending != m_latest.end())
                    {
                        item = std::move(pending->second);
                        m_latest.erase(pending);
                    }
                    m_preferLatestWake = false;
                    if (item)
                    {
                        if (item->configEpoch < m_configEpoch && m_oldEpochItems > 0U)
                        {
                            --m_oldEpochItems;
                        }
                        m_ledger.markTaken(item->admissionSequence);
                        updateQueueStatsLocked();
                        updateConfigStateLocked();
                    }
                }
            }
        }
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
        ++m_sourceGeneration;
        m_ledger.releaseCurrent();
        for (const auto& id : ids) (void)m_paintCounters->ensureSlot(id);
        m_registeredSources = std::move(ids);
        updateConfigStateLocked();
    }
    for (Item& item : cancelled)
    {
        cancelledOut.push_back(std::move(item));
    }
    m_queueChanged.notify_all();
}

bool PresentationScheduler::setConfig(const GraphicsPresentationConfig& config)
{
    if (!config.isValid())
    {
        return false;
    }
    std::vector<WakeClass> wakes;
    {
        Lock lock(*this);
        if (m_shuttingDown)
        {
            return false;
        }
        m_configRequested = config;
        ++m_configEpoch;
        m_oldEpochItems = static_cast<std::uint64_t>(m_ordered.size() + m_latest.size());
        updateConfigStateLocked();
        if (m_configPending)
        {
            const bool orderedOld = std::any_of(
                m_ordered.cbegin(), m_ordered.cend(),
                [this](const Item& item) { return item.configEpoch < m_configEpoch; });
            const bool latestOld = std::any_of(
                m_latest.cbegin(), m_latest.cend(),
                [this](const auto& entry) { return entry.second.configEpoch < m_configEpoch; });
            if (config.policy == GraphicsDisplayQueuePolicy::LatestOnly && orderedOld)
            {
                m_configPendingReason = "ordered-drain";
            }
            else if (config.policy == GraphicsDisplayQueuePolicy::Ordered && latestOld)
            {
                m_configPendingReason = "latest-drain";
            }
            else
            {
                m_configPendingReason.clear();
            }
        }
        else
        {
            m_configEffective = m_configRequested;
            m_configPendingReason.clear();
        }
        rearmLocked(wakes);
    }
    m_queueChanged.notify_all();
    for (const WakeClass cls : wakes)
    {
        m_wake(cls);
    }
    return true;
}

GraphicsPresentationConfigState PresentationScheduler::configState() const
{
    Lock lock(*this);
    GraphicsPresentationConfigState state;
    state.requested = m_configRequested;
    state.effective = m_configEffective;
    state.configEpoch = m_configEpoch;
    state.pending = m_configPending;
    state.pendingReason = m_configPendingReason;
    state.lastFrameBytes = m_lastFrameBytes;
    state.effectiveDepthForLastFrame = graphicsEffectiveDepth(m_configRequested, m_lastFrameBytes);
    state.worstCaseRetainedBytes = graphicsWorstCaseRetainedBytes(m_configRequested, m_lastFrameBytes);
    // LatestOnly holds one slot per source: every registered source plus the
    // unnamed source, which is always admissible. Old-epoch FIFO frames stay
    // bounded by the frame cap, and two more leases cover in-flight and current.
    const std::uint32_t latestSlots = m_configRequested.policy == GraphicsDisplayQueuePolicy::LatestOnly
        ? static_cast<std::uint32_t>(m_registeredSources.size()) + 1U : 0U;
    state.worstCaseProducerLeases = m_configRequested.maxPendingFrames + latestSlots + 2U;
    return state;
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
        m_activeWaiters.clear();
        m_tickets.clear();
        m_ledger.releaseAll();
        m_configPending = false;
        m_configEffective = m_configRequested;
        m_configPendingReason.clear();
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
    GraphicsPresentationStats result = m_stats;
    result.pendingBytes = m_ledger.pendingBytes();
    result.pendingOverCap = result.pendingBytes > m_configRequested.maxPendingBytes;
    result.peakPendingBytes = m_ledger.peakPendingBytes();
    result.retainedBytes = m_ledger.retainedBytes();
    result.physicalBytes = m_ledger.physicalBytes();
    result.peakRetainedBytes = m_ledger.peakRetainedBytes();
    result.oldestPendingAgeNs = oldestPendingAgeLocked();
    result.superseded = m_paintCounters->supersededFrames();
    result.skippedHidden = m_paintCounters->skippedHiddenFrames();
    result.perSource = m_perSource;
    std::vector<graphics::PresentationPaintCounters::SourceSnapshot> slotSnapshots;
    m_paintCounters->snapshotSources(slotSnapshots);
    for (const auto& slot : slotSnapshots)
    {
        auto it = std::find_if(result.perSource.begin(), result.perSource.end(),
            [&](const auto& source) { return source.sourceId == slot.sourceId; });
        if (it == result.perSource.end())
        {
            if (!(slot.painted || slot.rendered || slot.superseded || slot.skippedHidden || slot.cancelled || slot.staleDiscarded))
                continue;
            result.perSource.push_back({slot.sourceId});
            it = std::prev(result.perSource.end());
        }
        it->painted = slot.painted;
        it->rendered = slot.rendered;
        it->superseded = slot.superseded;
        it->skippedHidden = slot.skippedHidden;
        it->cancelled = slot.cancelled;
        it->staleDiscarded = slot.staleDiscarded;
    }
    return result;
}

std::uint64_t PresentationScheduler::oldestPendingAgeLocked() const
{
    std::chrono::steady_clock::time_point oldest{};
    bool found = false;
    const auto consider = [&](const Item& item)
    {
        if (!found || item.admittedAt < oldest)
        {
            oldest = item.admittedAt;
            found = true;
        }
    };
    for (const Item& item : m_ordered)
    {
        consider(item);
    }
    for (const auto& entry : m_latest)
    {
        consider(entry.second);
    }
    if (!found)
    {
        return 0U;
    }
    const auto age = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - oldest);
    return age.count() < 0 ? 0U : static_cast<std::uint64_t>(age.count());
}

void PresentationScheduler::resetStats()
{
    Lock lock(*this);
    m_stats = {};
    m_perSource.clear();
    m_paintCounters->resetCounts();
    m_ledger.resetPeaks();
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

void PresentationScheduler::recordSkippedHidden(const std::string& sourceId)
{
    Lock lock(*this);
    m_paintCounters->noteSourceSkippedHidden(m_paintCounters->ensureSlot(sourceId));
}

void PresentationScheduler::recordStaleDiscarded(const std::string& sourceId)
{
    Lock lock(*this);
    ++m_stats.staleDiscarded;
    m_paintCounters->noteSourceStaleDiscarded(m_paintCounters->ensureSlot(sourceId));
}

void PresentationScheduler::recordCancelled(const std::string& sourceId)
{
    Lock lock(*this);
    ++m_stats.cancelled;
    m_paintCounters->noteSourceCancelled(m_paintCounters->ensureSlot(sourceId));
}

void PresentationScheduler::markApplied(const Item& item)
{
    markApplied(item.admissionSequence, item.sourceId);
}

void PresentationScheduler::markApplied(
    const std::uint64_t admissionSequence, const std::string& sourceId)
{
    Lock lock(*this);
    if (admissionSequence == 0U)
    {
        return;
    }
    m_ledger.markApplied(admissionSequence, sourceId);
    GraphicsSourcePresentationStats& source = sourceStatsLocked(sourceId);
    ++source.presented;
}

void PresentationScheduler::releaseInFlight(const Item& item)
{
    releaseInFlight(item.admissionSequence);
}

void PresentationScheduler::releaseInFlight(const std::uint64_t admissionSequence)
{
    Lock lock(*this);
    if (admissionSequence != 0U)
    {
        m_ledger.releaseInFlight(admissionSequence);
    }
}

void PresentationScheduler::releaseCurrent()
{
    Lock lock(*this);
    m_ledger.releaseCurrent();
}

void PresentationScheduler::retainAnalysis(
    const GraphicsFrame& frame, const std::uint64_t admissionSequence)
{
    Lock lock(*this);
    m_ledger.retainAnalysis(frame, admissionSequence);
}

void PresentationScheduler::releaseAnalysis(const GraphicsFrame& frame)
{
    Lock lock(*this);
    m_ledger.releaseAnalysis(frame);
}

#ifdef GRAPHICSENGINE_TESTING
bool PresentationScheduler::lockHeldByCurrentThread() const
{
    return m_lockOwner.load(std::memory_order_relaxed) == std::this_thread::get_id();
}

std::size_t PresentationScheduler::waitingTicketCount() const
{
    Lock lock(*this);
    return m_tickets.size();
}
#endif

}
