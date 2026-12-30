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
    // Slot 0 is the implicit source, which always exists.
    SourceEntry implicit;
    implicit.incarnation = ++m_nextIncarnation;
    m_sources.push_back(std::move(implicit));
}

PresentationScheduler::~PresentationScheduler()
{
    assert(m_shuttingDown);
}

bool PresentationScheduler::forcesOrderedLocked(const Request& request) const
{
    // A document transaction and a conditional request never coalesce.
    if (request.isDocument() || request.expectedRevision.has_value())
    {
        return true;
    }
    if (!request.routeToken.has_value() || request.routeToken->state == nullptr)
    {
        return false;
    }
    for (const SteppedRoute& route : m_steppedRoutes)
    {
        if (route.source == request.source && route.state == request.routeToken->state
            && route.generation == request.routeToken->generation
            && request.routeToken->isCurrent())
        {
            return true;
        }
    }
    return false;
}

GraphicsDisplayQueuePolicy PresentationScheduler::policyForLocked(
    const Mode mode, const Request& request) const
{
    switch (mode)
    {
    case Mode::ExplicitLatest:
        return GraphicsDisplayQueuePolicy::LatestOnly;
    case Mode::ExplicitOrdered:
        return GraphicsDisplayQueuePolicy::Ordered;
    case Mode::Configured:
        break;
    }
    if (forcesOrderedLocked(request))
    {
        return GraphicsDisplayQueuePolicy::Ordered;
    }
    return m_configRequested.policy;
}

GraphicsSubmitStatus PresentationScheduler::bindingStatusLocked(
    const GraphicsSourceBinding& binding) const
{
    if (binding.slot >= m_sources.size())
    {
        return GraphicsSubmitStatus::UnregisteredSource;
    }
    if (!binding.valid() || binding.incarnation != m_sources[binding.slot].incarnation)
    {
        return GraphicsSubmitStatus::StaleBinding;
    }
    return GraphicsSubmitStatus::Accepted;
}

GraphicsSubmitStatus PresentationScheduler::revisionStatusLocked(const Request& request) const
{
    if (!request.expectedRevision.has_value())
    {
        return GraphicsSubmitStatus::Accepted;
    }
    const GraphicsSourceRevision& expected = *request.expectedRevision;
    if (bindingStatusLocked(expected.source) != GraphicsSubmitStatus::Accepted)
    {
        return GraphicsSubmitStatus::StaleBinding;
    }
    if (!(expected.source == request.source))
    {
        return GraphicsSubmitStatus::RevisionConflict;
    }
    return m_sources[expected.source.slot].committedRevision == expected.revision
        ? GraphicsSubmitStatus::Accepted : GraphicsSubmitStatus::RevisionConflict;
}

GraphicsSubmitStatus PresentationScheduler::requestBindingStatusLocked(const Request& request) const
{
    if (request.isDocument() && request.adoptTopology.empty())
    {
        for (const DocumentRoot& root : request.document)
        {
            const GraphicsSubmitStatus status = bindingStatusLocked(root.source);
            if (status != GraphicsSubmitStatus::Accepted)
            {
                return status;
            }
        }
    }
    return bindingStatusLocked(request.source);
}

bool PresentationScheduler::requestPayloadValid(const Request& request)
{
    if (!request.isDocument())
    {
        return request.frame.isValid();
    }
    return std::all_of(request.document.begin(), request.document.end(),
                       [](const DocumentRoot& root) { return root.frame.isValid(); });
}

PresentationByteLedger::Storage PresentationScheduler::collectLocked(const Request& request)
{
    if (!request.isDocument())
    {
        return m_ledger.collect(request.frame);
    }
    PresentationByteLedger::Storage storage;
    for (const DocumentRoot& root : request.document)
    {
        m_ledger.collectInto(storage, root.frame);
    }
    return storage;
}

PresentationScheduler::Item PresentationScheduler::makeItemLocked(
    Request&& request,
    const GraphicsDisplayQueuePolicy policy,
    const std::uint64_t bytes)
{
    Item item;
    item.request = std::move(request);
    item.admissionSequence = ++m_admissionSequence;
    item.admittedAt = std::chrono::steady_clock::now();
    item.bytes = bytes;
    item.configEpoch = m_configEpoch;
    item.admittedAs = policy;
    item.sceneGeneration = m_sceneGeneration.load(std::memory_order_acquire);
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
        if (fifo.request.source.slot == item.request.source.slot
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
    Request& request,
    const GraphicsDisplayQueuePolicy policy,
    PresentationByteLedger::Storage& storage,
    const std::uint64_t totalBytes,
    const std::uint64_t distinctDelta)
{
    LatestAdmission result;
    const std::uint32_t sourceKey = request.source.slot;
    result.totalBytes = totalBytes;
    const GraphicsPresentationConfig& config = m_configRequested;
    // A frame above the pending cap is admitted only exclusively (nothing else
    // pending, or replacing this source's only slot); otherwise it is Oversize.
    const bool aboveCap = result.totalBytes > config.maxPendingBytes;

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
            Item item = makeItemLocked(std::move(request), policy, result.totalBytes);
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
    // it exclusively, without a per-frame ceiling.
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
    item.request = std::move(request);
    item.admissionSequence = sequence;
    item.admittedAt = admittedAt;
    item.bytes = result.totalBytes;
    item.configEpoch = m_configEpoch;
    item.admittedAs = policy;
    item.sceneGeneration = m_sceneGeneration.load(std::memory_order_acquire);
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

std::size_t PresentationScheduler::counterSlotLocked(const std::uint32_t slot)
{
    const std::uint32_t effective = (slot < m_sources.size()
            && (slot == 0U || m_sources[slot].incarnation != 0U))
        ? slot : 0U;
    SourceEntry& entry = m_sources[effective];
    if (entry.counterSlot == graphics::PresentationPaintCounters::kInvalidSlotIndex)
    {
        entry.counterSlot = m_paintCounters->ensureSlot(entry.id);
    }
    return entry.counterSlot;
}

GraphicsSourcePresentationStats& PresentationScheduler::sourceStatsLocked(const std::uint32_t slot)
{
    const std::uint32_t effective = (slot < m_sources.size()
            && (slot == 0U || m_sources[slot].incarnation != 0U))
        ? slot : 0U;
    SourceEntry& entry = m_sources[effective];
    (void)counterSlotLocked(slot);
    if (entry.statsIndex >= 0 && static_cast<std::size_t>(entry.statsIndex) < m_perSource.size())
    {
        return m_perSource[static_cast<std::size_t>(entry.statsIndex)];
    }
    for (std::size_t index = 0; index < m_perSource.size(); ++index)
    {
        if (m_perSource[index].sourceId == entry.id)
        {
            entry.statsIndex = static_cast<int>(index);
            return m_perSource[index];
        }
    }
    m_perSource.push_back({entry.id});
    entry.statsIndex = static_cast<int>(m_perSource.size() - 1U);
    return m_perSource.back();
}

void PresentationScheduler::retireSourceStatsLocked(std::string id)
{
    if (id.empty())
    {
        return;
    }
    m_retiredSourceIds.push_back(std::move(id));
    while (m_retiredSourceIds.size() > kRetiredSourceStatsLimit)
    {
        const std::string expired = std::move(m_retiredSourceIds.front());
        m_retiredSourceIds.pop_front();
        m_paintCounters->releaseSlot(expired);
        m_perSource.erase(
            std::remove_if(m_perSource.begin(), m_perSource.end(),
                           [&expired](const auto& source) { return source.sourceId == expired; }),
            m_perSource.end());
        // Later rows moved; every source finds its row again by ID.
        for (SourceEntry& entry : m_sources)
        {
            entry.statsIndex = -1;
        }
    }
}

void PresentationScheduler::keepSourceStatsLocked(const std::string& id)
{
    m_retiredSourceIds.erase(
        std::remove(m_retiredSourceIds.begin(), m_retiredSourceIds.end(), id), m_retiredSourceIds.end());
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
    for (const std::uint32_t key : m_latestOrder)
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
        m_paintCounters->noteSourceCancelled(counterSlotLocked(item.request.source.slot));
        cancelledOut.push_back(std::move(item));
        ++cancelled;
    }
    for (const std::uint32_t key : m_latestOrder)
    {
        const auto pending = m_latest.find(key);
        if (pending == m_latest.end())
        {
            continue;
        }
        m_ledger.removeFrame(pending->second.admissionSequence);
        m_paintCounters->noteSourceCancelled(
            counterSlotLocked(pending->second.request.source.slot));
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
    const bool fifo = fifoReady && !m_fifoWakePosted;
    const bool latest = latestReady && !m_latestWakePosted;
    if (fifo && latest)
    {
        if (m_preferLatestWake)
        {
            m_latestWakePosted = true;
            wakes.push_back(WakeClass::Latest);
        }
        else
        {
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
                                         const std::uint32_t slot,
                                         const GraphicsSubmitStatus status, const char* reason)
{
    bool stale = false;
    switch (status)
    {
    case GraphicsSubmitStatus::Oversize:
        ++m_stats.oversize;
        break;
    case GraphicsSubmitStatus::RejectedCapacity:
        ++m_stats.rejectedCapacity;
        break;
    case GraphicsSubmitStatus::StaleBinding:
    case GraphicsSubmitStatus::StaleRoute:
        ++m_stats.staleDiscarded;
        m_paintCounters->noteSourceStaleDiscarded(counterSlotLocked(slot));
        stale = true;
        break;
    case GraphicsSubmitStatus::RevisionConflict:
        ++m_stats.revisionConflict;
        break;
    case GraphicsSubmitStatus::WrongStorageDomain:
        ++m_stats.wrongStorageDomain;
        break;
    case GraphicsSubmitStatus::InvalidPayload:
        ++m_stats.invalidPayload;
        break;
    default:
        assert(false && "rejectLocked: not a counted refusal");
        break;
    }
    ++source.rejected;
    result.submission.status = status;
    result.submission.ticket.reset();
    result.outcome = stale ? kStaleDiscarded : kRejected;
    result.reason = reason;
}

template <class Result>
void PresentationScheduler::finishLatestLocked(Result& result, LatestAdmission&& admission,
                                               GraphicsSourcePresentationStats& source,
                                               const std::uint32_t slot,
                                               std::vector<WakeClass>& wakes, const bool rearmAll)
{
    result.submission.status = admission.status;
    result.replaced = std::move(admission.replaced);
    if (!result.submission.admitted())
    {
        rejectLocked(result, source, slot, admission.status,
                     admission.status == GraphicsSubmitStatus::Oversize ? "oversize" : "capacity");
        return;
    }
    result.submission.ticket = GraphicsFrameTicket{bindingForSlotLocked(slot), admission.sequence};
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
    Request&& request,
    const Mode mode)
{
    WorkerResult result;
    result.submission.status = GraphicsSubmitStatus::ShuttingDown;
    std::vector<WakeClass> wakes;
    {
        Lock lock(*this);
        do
        {
            // A null source selects the implicit source: resolve it to the current binding.
            if (!request.source.valid() && request.source.slot == 0U)
            {
                request.source = bindingForSlotLocked(0U);
            }
            const GraphicsSubmitStatus binding = requestBindingStatusLocked(request);
            if (binding != GraphicsSubmitStatus::Accepted)
            {
                // An unknown or retired binding is refused before input counting.
                if (binding == GraphicsSubmitStatus::UnregisteredSource)
                {
                    ++m_stats.unregisteredSource;
                }
                result.submission.status = binding;
                result.outcome = binding == GraphicsSubmitStatus::UnregisteredSource
                    ? kRejected : kStaleDiscarded;
                result.reason = binding == GraphicsSubmitStatus::UnregisteredSource
                    ? "source-not-registered" : "stale-source-binding";
                break;
            }
            const GraphicsDisplayQueuePolicy policy = policyForLocked(mode, request);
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
            const GraphicsSourceBinding sourceBinding = request.source;
            const std::uint32_t slot = sourceBinding.slot;
            GraphicsSourcePresentationStats& source = sourceStatsLocked(slot);
            ++source.input;

            if (!request.isRouteCurrent())
            {
                rejectLocked(result, source, slot, GraphicsSubmitStatus::StaleRoute,
                             "route-invalidated-before-admission");
                break;
            }
            if (const GraphicsSubmitStatus revision = revisionStatusLocked(request);
                revision != GraphicsSubmitStatus::Accepted)
            {
                rejectLocked(result, source, slot, revision,
                             revision == GraphicsSubmitStatus::RevisionConflict
                                 ? "revision-conflict-before-admission" : "stale-source-binding");
                break;
            }
            if (mode == Mode::Configured && !requestPayloadValid(request))
            {
                rejectLocked(result, source, slot, GraphicsSubmitStatus::InvalidPayload, "invalid-payload");
                break;
            }

            PresentationByteLedger::Storage storage = collectLocked(request);
            if (m_managedDomain != 0U && !m_ledger.belongsToDomain(storage, m_managedDomain))
            {
                rejectLocked(result, source, slot, GraphicsSubmitStatus::WrongStorageDomain, "wrong-storage-domain");
                break;
            }
            const std::uint64_t total = m_ledger.frameBytes(storage);
            const std::uint64_t delta = m_ledger.distinctDelta(storage);
            m_lastFrameBytes = total;

            if (policy == GraphicsDisplayQueuePolicy::LatestOnly)
            {
                finishLatestLocked(result,
                    admitLatestLocked(request, policy, storage, total, delta),
                    source, slot, wakes, false);
                break;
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
                Item item = makeItemLocked(std::move(request), policy, total);
                result.submission.ticket = GraphicsFrameTicket{sourceBinding, item.admissionSequence};
                result.submission.configEpoch = item.configEpoch;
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
                        m_paintCounters->noteSourceCancelled(counterSlotLocked(slot));
                        popTicketLocked(ticket);
                        result.submission.status = GraphicsSubmitStatus::ShuttingDown;
                        result.outcome = kCancelled;
                        result.reason = "shutdown-during-ordered-wait";
                        break;
                    }
                    // Re-evaluate every fence after each wake: the binding may
                    // have been re-registered, the route retired or the source
                    // advanced while this worker waited for credit.
                    if (const GraphicsSubmitStatus current = requestBindingStatusLocked(request);
                        current != GraphicsSubmitStatus::Accepted)
                    {
                        popTicketLocked(ticket);
                        rejectLocked(result, sourceStatsLocked(slot), slot, GraphicsSubmitStatus::StaleBinding,
                                     "source-reregistered-during-ordered-wait");
                        break;
                    }
                    // The route can end at any time, without this lock. Read what it forces
                    // before the check below: a route that ends in between is refused there
                    // and is not mistaken for a frame that the LatestOnly policy may take.
                    const bool forcedOrdered = forcesOrderedLocked(request);
                    if (!request.isRouteCurrent())
                    {
                        popTicketLocked(ticket);
                        rejectLocked(result, sourceStatsLocked(slot), slot, GraphicsSubmitStatus::StaleRoute,
                                     "route-invalidated-during-ordered-wait");
                        break;
                    }
                    if (const GraphicsSubmitStatus revision = revisionStatusLocked(request);
                        revision != GraphicsSubmitStatus::Accepted)
                    {
                        popTicketLocked(ticket);
                        rejectLocked(result, sourceStatsLocked(slot), slot, revision,
                                     "revision-conflict-during-ordered-wait");
                        break;
                    }
                    if (mode == Mode::Configured && !forcedOrdered
                        && m_configRequested.policy == GraphicsDisplayQueuePolicy::LatestOnly)
                    {
                        // The configured policy changed while this worker waited:
                        // re-evaluate as LatestOnly instead of waiting for a FIFO
                        // credit the new policy no longer needs.
                        popTicketLocked(ticket);
                        switchedToLatest = true;
                        break;
                    }

                    const std::uint64_t currentDelta = m_ledger.distinctDelta(storage);
                    const GraphicsSubmitStatus currentStatus = fifoStatusLocked(currentDelta, total);
                    if (currentStatus == GraphicsSubmitStatus::Oversize)
                    {
                        popTicketLocked(ticket);
                        rejectLocked(result, sourceStatsLocked(slot), slot, GraphicsSubmitStatus::Oversize, "oversize");
                        break;
                    }
                    if (!m_tickets.empty() && m_tickets.front() == ticket
                        && currentStatus == GraphicsSubmitStatus::Accepted)
                    {
                        popTicketLocked(ticket);
                        Item item = makeItemLocked(std::move(request), policy, total);
                        result.submission.ticket = GraphicsFrameTicket{sourceBinding, item.admissionSequence};
                        result.submission.configEpoch = item.configEpoch;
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
                    auto& latestSource = sourceStatsLocked(slot);
                    finishLatestLocked(result,
                        admitLatestLocked(request, GraphicsDisplayQueuePolicy::LatestOnly, storage, total,
                                          m_ledger.distinctDelta(storage)),
                        latestSource, slot, wakes, false);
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
            }
        } while (false);
    }

    for (const WakeClass cls : wakes)
    {
        m_wake(cls);
    }
    return result;
}

PresentationScheduler::GuiResult PresentationScheduler::submitGui(
    Request&& request,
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
            // A null source selects the implicit source: resolve it to the current binding.
            if (!request.source.valid() && request.source.slot == 0U)
            {
                request.source = bindingForSlotLocked(0U);
            }
            const GraphicsSubmitStatus binding = requestBindingStatusLocked(request);
            if (binding != GraphicsSubmitStatus::Accepted)
            {
                if (binding == GraphicsSubmitStatus::UnregisteredSource)
                {
                    ++m_stats.unregisteredSource;
                }
                result.submission.status = binding;
                result.outcome = binding == GraphicsSubmitStatus::UnregisteredSource
                    ? kRejected : kStaleDiscarded;
                result.reason = binding == GraphicsSubmitStatus::UnregisteredSource
                    ? "source-not-registered" : "stale-source-binding";
                break;
            }
            const GraphicsDisplayQueuePolicy policy = policyForLocked(mode, request);
            if (m_shuttingDown)
            {
                result.outcome = kRejected;
                result.reason = policy == GraphicsDisplayQueuePolicy::LatestOnly
                    ? "shutdown-or-no-application" : "ordered-shutdown";
                break;
            }

            result.submission.admittedAs = policy;
            result.submission.configEpoch = m_configEpoch;

            // Preserve the existing GUI rule: a full paused slot refuses without
            // counting an admitted input. Other GUI capacity refusals are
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
            const GraphicsSourceBinding sourceBinding = request.source;
            const std::uint32_t slot = sourceBinding.slot;
            GraphicsSourcePresentationStats& source = sourceStatsLocked(slot);
            ++source.input;
            if (!request.isRouteCurrent())
            {
                rejectLocked(result, source, slot, GraphicsSubmitStatus::StaleRoute,
                             "ordered-route-invalidated-before-admission");
                break;
            }
            if (const GraphicsSubmitStatus revision = revisionStatusLocked(request);
                revision != GraphicsSubmitStatus::Accepted)
            {
                rejectLocked(result, source, slot, revision,
                             revision == GraphicsSubmitStatus::RevisionConflict
                                 ? "revision-conflict-before-admission" : "stale-source-binding");
                break;
            }
            if (mode == Mode::Configured && !requestPayloadValid(request))
            {
                rejectLocked(result, source, slot, GraphicsSubmitStatus::InvalidPayload, "invalid-payload");
                break;
            }

            const bool configured = mode == Mode::Configured;
            PresentationByteLedger::Storage storage = collectLocked(request);
            if (m_managedDomain != 0U && !m_ledger.belongsToDomain(storage, m_managedDomain))
            {
                rejectLocked(result, source, slot, GraphicsSubmitStatus::WrongStorageDomain, "wrong-storage-domain");
                break;
            }
            const std::uint64_t total = m_ledger.frameBytes(storage);
            const std::uint64_t delta = m_ledger.distinctDelta(storage);
            m_lastFrameBytes = total;

            if (configured)
            {
                // Not paused: apply before return. The backlog snapshot and this
                // frame leave the pending set, so no FIFO credit is taken from a
                // waiting worker and no pending credit is consumed.
                const bool syncGui = !m_paused;
                if (syncGui)
                {
                    if (policy == GraphicsDisplayQueuePolicy::LatestOnly)
                    {
                        // The new frame supersedes this source's pending slot.
                        const auto pending = m_latest.find(slot);
                        if (pending != m_latest.end())
                        {
                            m_ledger.removeFrame(pending->second.admissionSequence);
                            result.replaced = retireLatestSlotLocked(pending->second, source);
                            m_latest.erase(pending);
                            m_latestOrder.erase(
                                std::remove(m_latestOrder.begin(), m_latestOrder.end(), slot),
                                m_latestOrder.end());
                        }
                    }
                    // Snapshot only: frames admitted during the synchronous
                    // apply wait for the next wake.
                    result.applyNow = drainPendingForGuiLocked();
                    Item item = makeItemLocked(std::move(request), policy, total);
                    m_ledger.addDirectInFlight(item.admissionSequence, std::move(storage));
                    result.submission.ticket = GraphicsFrameTicket{sourceBinding, item.admissionSequence};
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
                    // Paused: the frame waits in its slot.
                    finishLatestLocked(result,
                        admitLatestLocked(request, policy, storage, total, delta),
                        source, slot, wakes, true);
                    break;
                }
                // Paused Ordered falls through to the shared GUI Ordered
                // admission below.
            }
            else if (policy == GraphicsDisplayQueuePolicy::LatestOnly)
            {
                finishLatestLocked(result,
                    admitLatestLocked(request, policy, storage, total, delta),
                    source, slot, wakes, false);
                break;
            }

            // GUI Ordered.
            if (total > m_configRequested.maxPendingBytes
                && m_ledger.pendingCount() > 0U)
            {
                rejectLocked(result, source, slot, GraphicsSubmitStatus::Oversize, "oversize");
                break;
            }

            if (m_paused)
            {
                if (m_ledger.pendingBytes() + delta
                    > m_configRequested.maxPendingBytes)
                {
                    rejectLocked(result, source, slot, GraphicsSubmitStatus::RejectedCapacity, "capacity");
                    break;
                }
                Item item = makeItemLocked(std::move(request), GraphicsDisplayQueuePolicy::Ordered, total);
                m_ledger.addFrame(item.admissionSequence, std::move(storage));
                result.submission.ticket = GraphicsFrameTicket{sourceBinding, item.admissionSequence};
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
                rejectLocked(result, source, slot, GraphicsSubmitStatus::RejectedCapacity, "earlier-worker-ticket");
                break;
            }

            if (m_ordered.size() >= m_configRequested.maxPendingFrames)
            {
                rejectLocked(result, source, slot, GraphicsSubmitStatus::RejectedCapacity, "gui-ordered-slot-full");
                break;
            }

            while (!m_ordered.empty())
            {
                Item earlier = std::move(m_ordered.front());
                m_ordered.pop_front();
                m_ledger.markTaken(earlier.admissionSequence);
                result.applyNow.push_back(std::move(earlier));
            }
            Item item = makeItemLocked(std::move(request), GraphicsDisplayQueuePolicy::Ordered, total);
            m_ledger.addDirectInFlight(item.admissionSequence, std::move(storage));
            result.submission.ticket = GraphicsFrameTicket{sourceBinding, item.admissionSequence};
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
                    const std::uint32_t key = m_latestOrder[*index];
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
    const std::vector<std::string>& ids,
    std::vector<Item>& cancelledOut)
{
    std::vector<Item> cancelled;
    {
        Lock lock(*this);
        cancelLocked(cancelled);
        ++m_topologyGeneration;
        m_ledger.releaseCurrent();
        m_steppedRoutes.clear();
        std::vector<std::string> departing;
        for (SourceEntry& entry : m_sources)
        {
            if (entry.incarnation != 0U && std::find(ids.begin(), ids.end(), entry.id) == ids.end())
            {
                departing.push_back(std::move(entry.id));
            }
        }
        m_sources.clear();
        m_sources.resize(ids.size() + 1U);
        for (std::size_t index = 0; index < m_sources.size(); ++index)
        {
            SourceEntry& entry = m_sources[index];
            entry.id = index == 0U ? std::string{} : ids[index - 1U];
            // A fresh incarnation retires every older binding, even for an identical ID.
            entry.incarnation = ++m_nextIncarnation;
            if (index != 0U)
            {
                keepSourceStatsLocked(entry.id);
                entry.counterSlot = m_paintCounters->ensureSlot(entry.id);
            }
        }
        // After the new sources have their slots, so none of them takes over a
        // slot whose last conversions the views have not settled yet.
        for (std::string& id : departing)
        {
            retireSourceStatsLocked(std::move(id));
        }
        updateConfigStateLocked();
    }
    for (Item& item : cancelled)
    {
        cancelledOut.push_back(std::move(item));
    }
    m_queueChanged.notify_all();
}

std::optional<GraphicsSourceBinding> PresentationScheduler::addRegisteredSource(const std::string& id)
{
    Lock lock(*this);
    if (m_shuttingDown || id.empty())
    {
        return std::nullopt;
    }
    for (std::size_t index = 1; index < m_sources.size(); ++index)
    {
        if (m_sources[index].incarnation != 0U && m_sources[index].id == id)
        {
            return std::nullopt;
        }
    }
    std::size_t slot = m_sources.size();
    for (std::size_t index = 1; index < m_sources.size(); ++index)
    {
        if (m_sources[index].incarnation == 0U)
        {
            slot = index;
            break;
        }
    }
    if (slot == m_sources.size())
    {
        m_sources.emplace_back();
    }
    SourceEntry& entry = m_sources[slot];
    entry.id = id;
    entry.incarnation = ++m_nextIncarnation;
    entry.committedRevision = 0;
    entry.statsIndex = -1;
    keepSourceStatsLocked(entry.id);
    entry.counterSlot = m_paintCounters
        ? m_paintCounters->ensureSlot(entry.id)
        : graphics::PresentationPaintCounters::kInvalidSlotIndex;
    updateQueueStatsLocked();
    updateConfigStateLocked();
    return GraphicsSourceBinding{static_cast<std::uint32_t>(slot), entry.incarnation};
}

bool PresentationScheduler::removeRegisteredSource(const GraphicsSourceBinding binding,
                                                   std::vector<Item>& cancelledOut)
{
    std::vector<Item> cancelled;
    {
        Lock lock(*this);
        if (binding.slot == 0U || binding.slot >= m_sources.size()
            || binding.incarnation == 0U
            || m_sources[binding.slot].incarnation != binding.incarnation)
        {
            return false;
        }
        SourceEntry& entry = m_sources[binding.slot];
        const std::size_t counterSlot = entry.counterSlot
            != graphics::PresentationPaintCounters::kInvalidSlotIndex
            ? entry.counterSlot : counterSlotLocked(binding.slot);
        GraphicsSourcePresentationStats& source = sourceStatsLocked(binding.slot);
        std::uint64_t cancelledCount = 0;
        const auto cancelItem = [&](Item& item)
        {
            if (item.configEpoch < m_configEpoch && m_oldEpochItems > 0U)
            {
                --m_oldEpochItems;
            }
            m_ledger.removeFrame(item.admissionSequence);
            m_paintCounters->noteSourceCancelled(counterSlot);
            cancelled.push_back(std::move(item));
            ++cancelledCount;
        };
        for (auto it = m_ordered.begin(); it != m_ordered.end();)
        {
            if (it->request.source.slot != binding.slot)
            {
                ++it;
                continue;
            }
            Item item = std::move(*it);
            it = m_ordered.erase(it);
            cancelItem(item);
        }
        const auto latest = m_latest.find(binding.slot);
        if (latest != m_latest.end())
        {
            Item item = std::move(latest->second);
            m_latest.erase(latest);
            cancelItem(item);
        }
        m_latestOrder.erase(
            std::remove(m_latestOrder.begin(), m_latestOrder.end(), binding.slot),
            m_latestOrder.end());
        if (cancelledCount > 0U)
        {
            m_stats.cancelled += cancelledCount;
            source.cancelled += cancelledCount;
        }
        m_steppedRoutes.erase(
            std::remove_if(m_steppedRoutes.begin(), m_steppedRoutes.end(),
                           [&binding](const SteppedRoute& route) {
                               return route.source.slot == binding.slot;
                           }),
            m_steppedRoutes.end());
        m_ledger.releaseCurrentSource(entry.id);
        std::string departing = std::exchange(entry.id, {});
        entry.incarnation = 0;
        entry.committedRevision = 0;
        entry.statsIndex = -1;
        entry.counterSlot = graphics::PresentationPaintCounters::kInvalidSlotIndex;
        retireSourceStatsLocked(std::move(departing));
        updateQueueStatsLocked();
        updateConfigStateLocked();
    }
    for (Item& item : cancelled)
    {
        cancelledOut.push_back(std::move(item));
    }
    m_queueChanged.notify_all();
    return true;
}

GraphicsSourceBinding PresentationScheduler::bindingForSlotLocked(const std::uint32_t slot) const
{
    if (slot >= m_sources.size())
    {
        return {};
    }
    return {slot, m_sources[slot].incarnation};
}

GraphicsSourceBinding PresentationScheduler::bindingForSlot(const std::uint32_t slot) const
{
    Lock lock(*this);
    return bindingForSlotLocked(slot);
}

std::optional<GraphicsSourceBinding> PresentationScheduler::bindingForId(const std::string& id) const
{
    Lock lock(*this);
    for (std::size_t index = 0; index < m_sources.size(); ++index)
    {
        if (m_sources[index].id == id && (index != 0U || id.empty()))
        {
            if (index != 0U && m_sources[index].incarnation == 0U)
            {
                continue;
            }
            return GraphicsSourceBinding{static_cast<std::uint32_t>(index), m_sources[index].incarnation};
        }
    }
    return std::nullopt;
}

std::size_t PresentationScheduler::registeredSourceCount() const
{
    Lock lock(*this);
    std::size_t count = 0;
    for (std::size_t index = 1; index < m_sources.size(); ++index)
    {
        if (m_sources[index].incarnation != 0U)
        {
            ++count;
        }
    }
    return count;
}

void PresentationScheduler::setSteppedRoute(const GraphicsSourceBinding source,
                                            const GraphicsPresentationRouteToken& token,
                                            const bool active)
{
    std::vector<WakeClass> wakes;
    {
        Lock lock(*this);
        m_steppedRoutes.erase(
            std::remove_if(m_steppedRoutes.begin(), m_steppedRoutes.end(),
                           [&source](const SteppedRoute& route) { return route.source == source; }),
            m_steppedRoutes.end());
        if (active && token.state != nullptr && bindingStatusLocked(source) == GraphicsSubmitStatus::Accepted)
        {
            m_steppedRoutes.push_back({source, token.state, token.generation});
        }
    }
    m_queueChanged.notify_all();
}

void PresentationScheduler::noteCommitted(const GraphicsSourceBinding source, const std::uint64_t revision)
{
    Lock lock(*this);
    if (bindingStatusLocked(source) == GraphicsSubmitStatus::Accepted)
    {
        m_sources[source.slot].committedRevision = revision;
    }
}

void PresentationScheduler::resetCommittedRevisions()
{
    Lock lock(*this);
    for (SourceEntry& entry : m_sources)
    {
        entry.committedRevision = 0;
    }
}

void PresentationScheduler::resetCommittedRevisionsExcept(
    const std::vector<GraphicsSourceBinding>& preserved)
{
    Lock lock(*this);
    for (std::size_t index = 0; index < m_sources.size(); ++index)
    {
        const GraphicsSourceBinding binding{static_cast<std::uint32_t>(index),
                                           m_sources[index].incarnation};
        if (std::any_of(preserved.begin(), preserved.end(),
                        [&binding](const GraphicsSourceBinding& candidate) {
                            return candidate == binding;
                        }))
        {
            continue;
        }
        m_sources[index].committedRevision = 0;
    }
}

std::uint64_t PresentationScheduler::sceneGeneration() const
{
    return m_sceneGeneration.load(std::memory_order_acquire);
}

std::uint64_t PresentationScheduler::latestAdmissionSequence() const
{
    const Lock lock(*this);
    return m_admissionSequence;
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
    // LatestOnly holds one slot per source: every active registered source plus
    // the unnamed source, which is always admissible. Old-epoch FIFO frames stay
    // bounded by the frame cap, and two more leases cover in-flight and current.
    std::uint32_t activeSlots = 1U;
    for (std::size_t index = 1; index < m_sources.size(); ++index)
    {
        if (m_sources[index].incarnation != 0U)
        {
            ++activeSlots;
        }
    }
    const std::uint32_t latestSlots = m_configRequested.policy == GraphicsDisplayQueuePolicy::LatestOnly
        ? activeSlots : 0U;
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
        // Clear invalidates work already claimed by the GUI with a separate
        // scene barrier, and leaves no committed revision behind.
        m_sceneGeneration.fetch_add(1U, std::memory_order_acq_rel);
        for (SourceEntry& entry : m_sources)
        {
            entry.committedRevision = 0;
        }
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
    result.perSource = m_perSource;
    std::vector<graphics::PresentationPaintCounters::SourceSnapshot> slotSnapshots;
    m_paintCounters->snapshotSources(slotSnapshots);
    for (const auto& slot : slotSnapshots)
    {
        auto it = std::find_if(result.perSource.begin(), result.perSource.end(),
            [&](const auto& source) { return source.sourceId == slot.sourceId; });
        if (it == result.perSource.end())
        {
            if (!(slot.painted || slot.rendered || slot.superseded || slot.cancelled || slot.staleDiscarded))
                continue;
            result.perSource.push_back({slot.sourceId});
            it = std::prev(result.perSource.end());
        }
        it->painted = slot.painted;
        it->rendered = slot.rendered;
        it->superseded = slot.superseded;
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
    for (SourceEntry& entry : m_sources)
    {
        entry.statsIndex = -1;
    }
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

void PresentationScheduler::recordSuperseded(const std::uint32_t slot)
{
    Lock lock(*this);
    ++m_stats.coalesced;
    ++sourceStatsLocked(slot).coalesced;
}

void PresentationScheduler::recordStaleDiscarded(const std::uint32_t slot)
{
    Lock lock(*this);
    ++m_stats.staleDiscarded;
    m_paintCounters->noteSourceStaleDiscarded(counterSlotLocked(slot));
}

void PresentationScheduler::recordCancelled(const std::uint32_t slot)
{
    Lock lock(*this);
    ++m_stats.cancelled;
    m_paintCounters->noteSourceCancelled(counterSlotLocked(slot));
}

void PresentationScheduler::recordRevisionConflict(const std::uint32_t slot)
{
    Lock lock(*this);
    ++m_stats.revisionConflict;
    ++sourceStatsLocked(slot).rejected;
}

void PresentationScheduler::markApplied(const Item& item)
{
    if (item.request.isDocument())
    {
        markAppliedDocument(item.admissionSequence, item);
        return;
    }
    markApplied(item.admissionSequence, item.request.source.slot);
}

void PresentationScheduler::markApplied(
    const std::uint64_t admissionSequence, const std::uint32_t slot)
{
    Lock lock(*this);
    if (admissionSequence == 0U)
    {
        return;
    }
    m_ledger.markApplied(admissionSequence, m_sources[slot < m_sources.size() ? slot : 0U].id);
    GraphicsSourcePresentationStats& source = sourceStatsLocked(slot);
    ++source.presented;
}

PresentationByteLedger::Storage PresentationScheduler::retireAppliedSource(
    const std::uint64_t admissionSequence, const std::uint32_t slot)
{
    Lock lock(*this);
    if (admissionSequence == 0U) return {};
    // Do not replace the current attribution with a commit that has already
    // been cleared or superseded. Move its owners back to the caller.
    auto storage = m_ledger.takeInFlight(admissionSequence);
    ++sourceStatsLocked(slot).presented;
    return storage;
}

void PresentationScheduler::markAppliedDocument(
    const std::uint64_t admissionSequence, const Item& item)
{
    Lock lock(*this);
    if (admissionSequence == 0U)
    {
        return;
    }
    std::vector<std::pair<std::string, PresentationByteLedger::Storage>> roots;
    roots.reserve(item.request.document.size());
    for (const DocumentRoot& root : item.request.document)
    {
        PresentationByteLedger::Storage storage;
        m_ledger.collectInto(storage, root.frame);
        roots.emplace_back(m_sources[root.source.slot < m_sources.size() ? root.source.slot : 0U].id,
                           std::move(storage));
    }
    m_ledger.markAppliedScene(admissionSequence, std::move(roots));
    ++sourceStatsLocked(item.request.source.slot).presented;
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

std::size_t PresentationScheduler::steppedRouteCount() const
{
    Lock lock(*this);
    return m_steppedRoutes.size();
}
#endif

}
