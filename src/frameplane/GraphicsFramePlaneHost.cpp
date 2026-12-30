#include "frameplane/GraphicsFramePlaneHost.h"

#include "frameplane/GraphicsFramePlaneOutbox.h"
#include "frameplane/GraphicsFramePlaneStorage.h"
#include "backend/GraphicsFramePlaneTestProbe.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/ManagedArenaBlock.h"
#include "frameplane/GraphicsFrameWire.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

namespace GraphicsFramePlane {

namespace {

// Receive slice of the I/O loop. close() and wakeDuplex() wake a blocked pumpDuplex at once, so this only bounds idle wakeups.
constexpr int kReceiveSliceMs = 60000;
// Longest a cold demand for an undeclared shape waits for its class control before the cause-less answer.
constexpr auto kParkedDemandDeadline = std::chrono::milliseconds(2000);
/** New backings (grants that need an Install) one Host I/O turn may allocate across all classes and callers. */
constexpr std::size_t kNewBackingsPerTurn = 4U;
// High-bit namespace so host-assigned session domainIds never collide across hosts or with GraphicsEngine's domainIds.
std::atomic<std::uint64_t> gNextSessionDomainId{1U};

[[nodiscard]] PlaneText leaseErrorText(const GraphicsLeaseError error)
{
    return detail::formatText("broker error %1", static_cast<int>(error));
}

[[nodiscard]] PlaneText failureText(const PlaneChannel::IpcFailure& failure)
{
    if (!failure.operation) return {};
    if (failure.nativeCode == 0U) return detail::textFromUtf8(failure.operation);
    return detail::formatText("%1 (%2)", detail::textFromUtf8(failure.operation), failure.nativeCode);
}

GraphicsPeerAcceptResult rejectAndClose(
    PlaneChannel* channel,
    const GraphicsPeerRejectReason reason,
    const PlaneText& detail)
{
    if (channel != nullptr && !channel->isClosed()) {
        PlaneText ignored;
        (void)channel->send(encodeReject(RejectMessage{reason, detail::textToUtf8(detail)}), &ignored);
        channel->close();
    }
    return GraphicsPeerAcceptResult{nullptr, reason, detail};
}

} // namespace

// ---------------------------------------------------------------------------
// Shared host state
// ---------------------------------------------------------------------------

struct HostShared
{
    using SessionList = std::vector<std::shared_ptr<GraphicsFramePlaneHostSession>>;

    HostShared(GraphicsSharedBroker& brokerRef, GraphicsFramePlaneHostCallbacks callbacksIn)
        : broker(brokerRef)
        , callbacks(std::move(callbacksIn))
    {
    }

    /**
     * The sessions at one moment. It keeps the list alive while a loop walks it: a handshake on another
     * thread replaces the published list, and a loop over the pointed-to list of a temporary shared_ptr
     * would then read freed memory. For that reason the pointer itself is not handed out.
     */
    class Roster
    {
    public:
        explicit Roster(std::shared_ptr<const SessionList> sessions) noexcept
            : m_sessions(std::move(sessions))
        {
        }
        [[nodiscard]] SessionList::const_iterator begin() const noexcept { return m_sessions->begin(); }
        [[nodiscard]] SessionList::const_iterator end() const noexcept { return m_sessions->end(); }
        [[nodiscard]] std::size_t size() const noexcept { return m_sessions->size(); }
        [[nodiscard]] SessionList copy() const { return *m_sessions; }

    private:
        std::shared_ptr<const SessionList> m_sessions;
    };

    [[nodiscard]] Roster roster() const noexcept
    {
        FRAMEPLANE_TEST_PROBE(Roster);
        return Roster(std::atomic_load_explicit(&m_roster, std::memory_order_acquire));
    }

    /** Tells every peer that had the freed backing installed to drop its mapping. Runs on any thread, lock-free of the broker. */
    static void onBackingFreedThunk(void* ctx, GraphicsFreedBacking freed) noexcept;
    void onBackingFreed(const GraphicsFreedBacking& freed) const noexcept;
    static void onCapacityAvailableThunk(void* ctx) noexcept;
    void onCapacityAvailable() const noexcept;
    static void onReclaimNeededThunk(void* ctx, GraphicsReclaimRequest request) noexcept;
    void onReclaimNeeded(const GraphicsReclaimRequest& request) const noexcept;

    static void onBudgetEventThunk(void* ctx, const graphics_backend_detail::BrokerBudgetEvent& event) noexcept;
    void onBudgetEvent(const graphics_backend_detail::BrokerBudgetEvent& event) noexcept;
    static void onFixedSlotReturnedThunk(void* ctx, GraphicsBufferSetReturnedSlot returned) noexcept;
    void onFixedSlotReturned(const GraphicsBufferSetReturnedSlot& returned) const noexcept;
    /**
     * Clears pressure when the arena excess has settled to zero against a positive reclaim
     * target, waking every session to refill up to that target. Returns the resulting
     * pressure state. The excess query runs before any host lock is taken (arena lock only,
     * never nested under budgetEventMutex, in session locks or in broker locks).
     */
    bool refreshPressureActive() noexcept;
    mutable std::atomic<std::uint64_t> capacityRevision{0};
    std::mutex budgetEventMutex;
    std::uint64_t budgetRevision = 0;
    graphics_backend_detail::BrokerBudgetEvent lastBudgetEvent; // budgetEventMutex
    std::atomic<bool> pressureActive{false};
    GraphicsSharedBroker& broker;
    const GraphicsFramePlaneHostCallbacks callbacks;
    std::atomic<bool> stopping{false};
    std::atomic<std::size_t> starvedSessions{0};
    mutable std::mutex mutex;
    const std::shared_ptr<const SessionList> emptyRoster = std::make_shared<const SessionList>();
    std::shared_ptr<const SessionList> m_roster = emptyRoster;
};

// ---------------------------------------------------------------------------
// Targeted offer: the unique storage of the offered frames
// ---------------------------------------------------------------------------

namespace {

/** The byte range [begin, end) of one backing, in payload offsets, that an offer carried for one Reader lease. */
struct OfferExtent final
{
    std::uint64_t begin = 0;
    std::uint64_t end = (std::numeric_limits<std::uint64_t>::max)();
};

/**
 * A Published allocation that exists only to validate a frame body's structure: it has an address range and a capacity but no
 * bytes, and nothing ever reads through it. It lets the host check a whole transaction (indices, extents, alignment,
 * layout) before it seals a single writer backing.
 */
class ProbeAllocation final : public GraphicsAllocation
{
public:
    [[nodiscard]] static GraphicsAllocationRef create(const std::uintptr_t baseAddress, const std::size_t capacity) noexcept
    {
        auto* const probe = new (std::nothrow) ProbeAllocation(reinterpret_cast<std::byte*>(baseAddress), capacity);
        return GraphicsAllocationRef::adoptNew(probe);
    }

protected:
    void destroy() noexcept override { delete this; }

private:
    ProbeAllocation(std::byte* const base, const std::size_t capacity) noexcept
        : GraphicsAllocation(base, capacity, GraphicsAllocationOrigin::Managed, 1U, GraphicsAllocationState::Published)
    {
    }
    ~ProbeAllocation() override = default;
};

/** One distinct backing the offered frames reference, with the byte range its spans cover. */
struct OfferEntry final
{
    const GraphicsAllocationRef* ref = nullptr;
    /** Referenced address range [first, last) over every span of this backing, and the largest element alignment. */
    std::uintptr_t first = 0;
    std::uintptr_t last = 0;
    std::size_t alignment = 1U;
    /** True when the backing is already broker-visible Shared and is offered as it is. */
    bool direct = false;
    GraphicsAllocationId allocationId = 0;
    std::uint32_t generation = 0;
    /** Materialized only: the source address that maps to destination offset zero (first rounded down to the alignment). */
    std::uintptr_t origin = 0;
};

struct OfferTable final
{
    std::array<OfferEntry, kGraphicsImportMaxBackings> entries;
    std::size_t count = 0;

    [[nodiscard]] OfferEntry* find(const GraphicsAllocation* const allocation) noexcept
    {
        for (std::size_t index = 0; index < count; ++index) {
            if (entries[index].ref->get() == allocation) return &entries[index];
        }
        return nullptr;
    }
};

/** Builds the table of unique backings of the frames; Enqueued in `error` means no error. */
struct OfferCollect final
{
    OfferTable* table = nullptr;
    GraphicsOfferStatus error = GraphicsOfferStatus::Enqueued;

    template <typename T>
    void operator()(const GraphicsSpan<T>& span, const std::size_t alignment, std::size_t) noexcept
    {
        if (span.empty() || error != GraphicsOfferStatus::Enqueued) return;
        const GraphicsAllocationRef& allocation = span.allocation();
        if (!allocation || allocation->base() == nullptr) {
            error = GraphicsOfferStatus::InvalidFrame;
            return;
        }
        const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(span.data());
        const std::uintptr_t end = begin + span.sizeBytes();
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(allocation->base());
        if (begin < base || end < begin || end - base > allocation->capacity()) {
            error = GraphicsOfferStatus::InvalidFrame;
            return;
        }
        OfferEntry* entry = table->find(allocation.get());
        if (entry == nullptr) {
            if (table->count == table->entries.size()) {
                error = GraphicsOfferStatus::InvalidFrame;
                return;
            }
            entry = &table->entries[table->count++];
            entry->ref = &allocation;
            entry->first = begin;
            entry->last = end;
        }
        if (begin < entry->first) entry->first = begin;
        if (end > entry->last) entry->last = end;
        if (alignment > entry->alignment) entry->alignment = alignment;
    }
};

/** Maps a span of an offered frame to its storage index (the entry's position, which is its lease's position) and offset. */
class OfferLocator final : public GraphicsSampleLocator
{
public:
    explicit OfferLocator(const OfferTable* const table) noexcept
        : m_table(table)
    {
    }

    GraphicsResult<GraphicsStoragePlace> locate(
        const void* const data, const std::size_t bytes, const std::size_t alignment) const noexcept override
    {
        const auto address = reinterpret_cast<std::uintptr_t>(data);
        if (alignment == 0U || (address % alignment) != 0U || address + bytes < address) return GraphicsFrameError::InvalidInput;
        for (std::size_t index = 0; index < m_table->count; ++index) {
            const OfferEntry& entry = m_table->entries[index];
            if (address < entry.first || address + bytes > entry.last) continue;
            // A direct backing is addressed from its payload base, a materialized one from its destination origin.
            const std::uintptr_t base = entry.direct ? reinterpret_cast<std::uintptr_t>(entry.ref->get()->base()) : entry.origin;
            return GraphicsStoragePlace{static_cast<std::uint32_t>(index), static_cast<std::uint64_t>(address - base)};
        }
        return GraphicsFrameError::InvalidInput;
    }

private:
    const OfferTable* m_table = nullptr;
};

} // namespace

/** Stands in for the real storage with the same bounds, extents and alignment. Its samples cannot be read. */
class PrevalidationProvider final : public GraphicsSampleProvider
{
public:
    struct Entry final
    {
        GraphicsAllocationRef probe;
        std::uintptr_t base = 0;
        std::size_t capacity = 0;
        bool reader = false;
        OfferExtent extent;
    };

    PrevalidationProvider(const Entry* const entries, const std::size_t count) noexcept
        : m_entries(entries)
        , m_count(count)
    {
    }

    [[nodiscard]] bool sawIndexOutOfRange() const noexcept { return m_outOfRange; }
    [[nodiscard]] bool sawOutsideOffer() const noexcept { return m_outsideOffer; }

    GraphicsResult<GraphicsSpan<std::uint8_t>> samples(
        const GraphicsStoragePlace& place, const std::uint64_t bytes, const std::size_t alignment) const noexcept override
    {
        if (m_entries == nullptr || place.storage >= m_count) {
            m_outOfRange = true;
            return GraphicsFrameError::InvalidInput;
        }
        const Entry& entry = m_entries[place.storage];
        constexpr auto kMax = static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)());
        if (place.offset >= kMax || bytes >= kMax || alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
            return GraphicsFrameError::InvalidInput;
        }
        if (place.offset > entry.capacity || bytes > entry.capacity - place.offset) return GraphicsFrameError::InvalidInput;
        if (entry.reader && (place.offset < entry.extent.begin || place.offset + bytes > entry.extent.end)) {
            m_outsideOffer = true;
            return GraphicsFrameError::InvalidInput;
        }
        const std::uintptr_t address = entry.base + static_cast<std::uintptr_t>(place.offset);
        if (address % alignment != 0U) return GraphicsFrameError::InvalidInput;
        return GraphicsFrameAssembler::importPublishedBytes(
            entry.probe, reinterpret_cast<const std::uint8_t*>(address), static_cast<std::size_t>(bytes));
    }

private:
    const Entry* m_entries = nullptr;
    std::size_t m_count = 0;
    mutable bool m_outOfRange = false;
    mutable bool m_outsideOffer = false;
};

// ---------------------------------------------------------------------------
// Host materializer
// ---------------------------------------------------------------------------

struct GraphicsHostMaterializer::Impl
{
    Impl(GraphicsSharedBroker& brokerIn, const GraphicsPeerId peer, const GraphicsConnectionEpoch epochIn,
         const std::uint64_t producer)
        : broker(brokerIn)
        , peerId(peer)
        , epoch(epochIn)
        , producerId(producer)
    {
    }

    /** One representation: the broker-visible copy of one extent of one source backing. */
    struct Entry final
    {
        // The source's identity, never dereferenced and never owning it: the cache must not keep a heap source alive after its
        // owner released it. `life` says whether the address still names that allocation; once it expired the entry is
        // gone, so a new allocation that reuses the address can never match it.
        const GraphicsAllocation* source = nullptr;
        GraphicsAllocationLifeRef life;
        std::uint32_t sourceGeneration = 0;
        std::size_t sourceCapacity = 0;
        std::size_t extentOffset = 0;
        std::size_t extentBytes = 0;
        std::size_t alignment = 0;
        GraphicsAllocationId destId = 0;
        std::uint32_t destGeneration = 0;
        // The Published writer lease is the representation's retaining holder until the entry is released.
        GraphicsLeaseId writerLease = 0;
        std::size_t chargedBytes = 0;
        std::uint64_t lastUse = 0;
    };

    struct Placed final
    {
        GraphicsAllocationId allocationId = 0;
        std::uint32_t generation = 0;
        bool created = false;
    };

    GraphicsSharedBroker& broker;
    const GraphicsPeerId peerId;
    const GraphicsConnectionEpoch epoch;
    const std::uint64_t producerId;

    mutable std::mutex mutex;
    std::vector<Entry> entries;
    std::uint64_t clock = 0;
    GraphicsMaterializeStats counters;

    void releaseEntryLocked(const std::size_t index) noexcept
    {
        Entry released = std::move(entries[index]);
        entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(index));
        (void)broker.releaseLease(released.writerLease, released.destGeneration, peerId, epoch);
        ++counters.evictions;
    }

    bool releaseByDestinationLocked(const GraphicsAllocationId allocationId) noexcept
    {
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].destId == allocationId) {
                releaseEntryLocked(i);
                return true;
            }
        }
        return false;
    }

    /** Releases the representations whose source no longer exists (or all of them) and returns how many. */
    std::size_t sweepLocked(const bool all) noexcept
    {
        std::size_t released = 0;
        for (std::size_t i = 0; i < entries.size();) {
            if (all || !entries[i].life.alive()) {
                releaseEntryLocked(i);
                ++released;
            } else {
                ++i;
            }
        }
        return released;
    }

    /** Releases the least recently used representation nothing remote holds, so the arena can take its bytes back. */
    bool evictLeastRecentlyUsedIdleLocked() noexcept
    {
        std::size_t victim = entries.size();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (broker.activeLeaseCount(entries[i].destId) != 1U) continue; // only our own writer lease holds it
            if (victim == entries.size() || entries[i].lastUse < entries[victim].lastUse) victim = i;
        }
        if (victim == entries.size()) return false;
        releaseEntryLocked(victim);
        return true;
    }

    [[nodiscard]] static GraphicsOfferStatus statusOfGrantError(const GraphicsLeaseError error) noexcept
    {
        switch (error) {
        case GraphicsLeaseError::Capacity:
        case GraphicsLeaseError::BackingStoreCapacity: return GraphicsOfferStatus::MaterializationCapacity;
        case GraphicsLeaseError::Allocation: return GraphicsOfferStatus::MaterializationAllocation;
        default: return GraphicsOfferStatus::MaterializationRegistration;
        }
    }

    void countRefusal(const GraphicsOfferStatus status) noexcept
    {
        switch (status) {
        case GraphicsOfferStatus::MaterializationCapacity: ++counters.capacityRefusals; break;
        case GraphicsOfferStatus::MaterializationAllocation: ++counters.allocationRefusals; break;
        case GraphicsOfferStatus::MaterializationRegistration: ++counters.registrationRefusals; break;
        default: ++counters.copyRefusals; break;
        }
    }

    /**
     * Places the extent [first, last) of @p source into broker-visible storage and returns Enqueued (meaning ok) or the
     * typed refusal. Mutex held. The caller keeps @p source alive for the whole call.
     */
    [[nodiscard]] GraphicsOfferStatus materializeLocked(
        const GraphicsAllocationRef& source,
        const std::uintptr_t first,
        const std::uintptr_t last,
        const std::size_t alignment,
        Placed* const placed, GraphicsResourceEvidence* const evidence)
    {
        const GraphicsAllocation* const allocation = source.get();
        const std::size_t extentOffset = static_cast<std::size_t>(first - reinterpret_cast<std::uintptr_t>(allocation->base()));
        const std::size_t extentBytes = static_cast<std::size_t>(last - first);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            Entry& entry = entries[i];
            if (!entry.life.alive()) {
                // Its source is gone and the address may belong to another allocation now: forget the entry, never match it.
                releaseEntryLocked(i);
                --i;
                continue;
            }
            if (entry.source != allocation || entry.sourceGeneration != allocation->generation()
                || entry.sourceCapacity != allocation->capacity() || entry.extentOffset != extentOffset
                || entry.extentBytes != extentBytes || entry.alignment != alignment) {
                continue;
            }
            const auto state = broker.backingState(entry.destId);
            const auto generation = broker.backingGeneration(entry.destId);
            if (state && generation && generation.value() == entry.destGeneration
                && (state.value() == GraphicsBackingState::Published || state.value() == GraphicsBackingState::Shared)) {
                entry.lastUse = ++clock;
                ++counters.reuseHits;
                *placed = Placed{entry.destId, entry.destGeneration, false};
                return GraphicsOfferStatus::Enqueued;
            }
            // The destination is gone (its epoch ended or was quarantined): forget it and copy again.
            ++counters.rematerialized;
            releaseEntryLocked(i);
            break;
        }

        const std::uintptr_t origin = first - first % alignment;
        const std::size_t pad = static_cast<std::size_t>(first - origin);
        if (extentBytes > (std::numeric_limits<std::size_t>::max)() - pad) {
            countRefusal(GraphicsOfferStatus::MaterializationCapacity);
            return GraphicsOfferStatus::MaterializationCapacity;
        }
        const std::size_t total = pad + extentBytes;

        auto grant = broker.grantWriterExact(peerId, epoch, total, alignment, evidence);
        // Giving back our idle representations can free arena capacity or shared backing storage.
        while (!grant && (grant.error() == GraphicsLeaseError::Capacity
                          || grant.error() == GraphicsLeaseError::BackingStoreCapacity)) {
            if (sweepLocked(false) == 0U && !evictLeastRecentlyUsedIdleLocked()) break;
            grant = broker.grantWriterExact(peerId, epoch, total, alignment, evidence);
        }
        if (!grant) {
            const GraphicsOfferStatus status = statusOfGrantError(grant.error());
            countRefusal(status);
            return status;
        }
        const GraphicsWriterGrant lease = grant.value();
        const auto failAfterGrant = [&](const GraphicsOfferStatus status) {
            if (evidence) *evidence = {GraphicsResourceComponent::Host, GraphicsResourceCause::InternalFailure};
            (void)broker.releaseLease(lease.leaseId, lease.generation, peerId, epoch);
            countRefusal(status);
            return status;
        };
        {
            auto view = broker.writableView(lease.leaseId, lease.generation, peerId, epoch);
            if (!view || view.value().data == nullptr || view.value().size < total) {
                return failAfterGrant(GraphicsOfferStatus::MaterializationCopy);
            }
            auto* const destination = reinterpret_cast<unsigned char*>(view.value().data);
            if (pad != 0U) std::memset(destination, 0, pad);
            std::memcpy(destination + pad, reinterpret_cast<const void*>(first), extentBytes);
        } // the writable view's reference ends before the backing is sealed
        if (!broker.publish(lease.leaseId, lease.generation, peerId, epoch)) {
            return failAfterGrant(GraphicsOfferStatus::MaterializationCopy);
        }

        Entry entry;
        entry.life = allocation->life();
        if (!entry.life) return failAfterGrant(GraphicsOfferStatus::MaterializationAllocation);
        entry.source = allocation;
        entry.sourceGeneration = allocation->generation();
        entry.sourceCapacity = allocation->capacity();
        entry.extentOffset = extentOffset;
        entry.extentBytes = extentBytes;
        entry.alignment = alignment;
        entry.destId = lease.allocationId;
        entry.destGeneration = lease.generation;
        entry.writerLease = lease.leaseId;
        entry.chargedBytes = total;
        entry.lastUse = ++clock;
        try {
            entries.push_back(std::move(entry));
        } catch (const std::bad_alloc&) {
            return failAfterGrant(GraphicsOfferStatus::MaterializationAllocation);
        }
        ++counters.materializedBackings;
        counters.copiedBytes += extentBytes;
        *placed = Placed{lease.allocationId, lease.generation, true};
        return GraphicsOfferStatus::Enqueued;
    }
};

GraphicsHostMaterializer::GraphicsHostMaterializer(std::unique_ptr<Impl> impl) noexcept
    : m_impl(std::move(impl))
{
}

GraphicsHostMaterializer::~GraphicsHostMaterializer()
{
    if (!m_impl) return;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        (void)m_impl->sweepLocked(true);
    }
    (void)m_impl->broker.closeEpoch(m_impl->peerId, m_impl->epoch);
}

GraphicsBrokerResult<std::unique_ptr<GraphicsHostMaterializer>> GraphicsHostMaterializer::create(
    GraphicsFramePlaneHost& host, const GraphicsProducer& hostProducer, const GraphicsPeerId peerId)
{
    if (peerId == 0U) return GraphicsLeaseError::InvalidInput;
    GraphicsSharedBroker& broker = host.broker();
    const std::uint64_t producerId = graphics_backend_detail::SharedArenaAccess::producerIdOf(hostProducer);
    if (producerId == 0U) return GraphicsLeaseError::Disconnected;
    const auto epoch = broker.allocateEpoch();
    if (!epoch) return epoch.error();
    // A writer peer with no class at all: it only ever takes exact grants, bounded by the budgets.
    const auto registered = broker.registerPeer(peerId, epoch.value(), hostProducer, {});
    if (!registered) return registered.error();
    try {
        return std::unique_ptr<GraphicsHostMaterializer>(new GraphicsHostMaterializer(
            std::make_unique<Impl>(broker, peerId, epoch.value(), producerId)));
    } catch (const std::bad_alloc&) {
        (void)broker.closeEpoch(peerId, epoch.value());
        return GraphicsLeaseError::Allocation;
    }
}

GraphicsPeerId GraphicsHostMaterializer::peerId() const noexcept { return m_impl->peerId; }
GraphicsConnectionEpoch GraphicsHostMaterializer::epoch() const noexcept { return m_impl->epoch; }
std::uint64_t GraphicsHostMaterializer::producerId() const noexcept { return m_impl->producerId; }

GraphicsMaterializeStats GraphicsHostMaterializer::stats() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    GraphicsMaterializeStats stats = m_impl->counters;
    stats.peerId = m_impl->peerId;
    stats.epoch = m_impl->epoch;
    stats.producerId = m_impl->producerId;
    stats.liveRepresentations = m_impl->entries.size();
    stats.liveChargedBytes = 0;
    for (const auto& entry : m_impl->entries) stats.liveChargedBytes += entry.chargedBytes;
    return stats;
}

std::vector<GraphicsMaterializedBacking> GraphicsHostMaterializer::representations() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::vector<const GraphicsHostMaterializer::Impl::Entry*> ordered;
    ordered.reserve(m_impl->entries.size());
    for (const auto& entry : m_impl->entries) ordered.push_back(&entry);
    std::sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) { return a->lastUse < b->lastUse; });
    std::vector<GraphicsMaterializedBacking> result;
    result.reserve(ordered.size());
    for (const auto* entry : ordered) {
        result.push_back(GraphicsMaterializedBacking{entry->destId, entry->destGeneration, entry->chargedBytes, entry->extentBytes});
    }
    return result;
}

std::size_t GraphicsHostMaterializer::trim()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->sweepLocked(false);
}

void GraphicsHostMaterializer::evictAll()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    (void)m_impl->sweepLocked(true);
}

// ---------------------------------------------------------------------------
// GraphicsPeerInvitation
// ---------------------------------------------------------------------------

GraphicsPeerInvitation::GraphicsPeerInvitation(
    std::unique_ptr<PlaneChannel> channel,
    const GraphicsPeerId peerId,
    const GraphicsPeerRole role,
    const GraphicsProducer* producer,
    std::vector<GraphicsBackingClass> classes,
    std::array<std::uint8_t, kNonceBytes> nonce,
    const bool broadcast) noexcept
    : m_channel(std::move(channel))
    , m_peerId(peerId)
    , m_role(role)
    , m_producer(producer)
    , m_classes(std::move(classes))
    , m_nonce(nonce)
    , m_broadcast(broadcast)
{
}

GraphicsPeerInvitation::~GraphicsPeerInvitation()
{
    consume();
}

GraphicsPeerInvitation::GraphicsPeerInvitation(GraphicsPeerInvitation&& other) noexcept
    : m_channel(std::move(other.m_channel))
    , m_peerId(other.m_peerId)
    , m_role(other.m_role)
    , m_producer(other.m_producer)
    , m_classes(std::move(other.m_classes))
    , m_nonce(other.m_nonce)
    , m_broadcast(other.m_broadcast)
    , m_consumed(other.m_consumed)
{
    other.consume();
}

GraphicsPeerInvitation& GraphicsPeerInvitation::operator=(GraphicsPeerInvitation&& other) noexcept
{
    if (this != &other) {
        consume();
        m_channel = std::move(other.m_channel);
        m_peerId = other.m_peerId;
        m_role = other.m_role;
        m_producer = other.m_producer;
        m_classes = std::move(other.m_classes);
        m_nonce = other.m_nonce;
        m_broadcast = other.m_broadcast;
        m_consumed = other.m_consumed;
        other.consume();
    }
    return *this;
}

PlaneText GraphicsPeerInvitation::childToken() const
{
    if (!m_channel) return {};
    return encodeInvitationToken(m_channel->childEndpoint(), m_nonce);
}

void GraphicsPeerInvitation::consume() noexcept
{
    m_consumed = true;
    volatile std::uint8_t* p = m_nonce.data();
    for (std::size_t i = 0; i < m_nonce.size(); ++i) {
        p[i] = 0U;
    }
}

// ---------------------------------------------------------------------------
// Host session
// ---------------------------------------------------------------------------

struct GraphicsFramePlaneHostSession::Impl
{
    Impl(std::shared_ptr<HostShared> sharedIn,
         const GraphicsPeerId peer,
         const GraphicsConnectionEpoch epochIn,
         const GraphicsPeerRole roleIn,
         std::vector<GraphicsBackingClass> classesIn,
         std::unique_ptr<PlaneChannel> channelIn,
         std::unique_ptr<GraphicsPeerProcess> processIn,
         const bool broadcastIn)
        : shared(std::move(sharedIn))
        , peerId(peer)
        , epoch(epochIn)
        , role(roleIn)
        , canWrite(roleCanWrite(roleIn))
        , canRead(roleCanRead(roleIn))
        , receivesBroadcast(broadcastIn && roleIn == GraphicsPeerRole::Reader)
        , classes(std::move(classesIn))
        , channel(std::move(channelIn))
        , process(std::move(processIn))
    {
        outbox.setHooks(Outbox::Hooks{&Impl::wakeThunk, this});
        if (canWrite) {
            parkedDemands.reserve(kMaxBackingClasses);
            std::vector<GraphicsBackingClass> sortedClasses = classes;
            std::sort(sortedClasses.begin(), sortedClasses.end(),
                [](const GraphicsBackingClass& a, const GraphicsBackingClass& b) {
                    return a.bytes != b.bytes ? a.bytes < b.bytes : a.alignment < b.alignment;
                });
            classStates.reserve(sortedClasses.size());
            drainedClassStates.reserve(2U * kMaxBackingClasses);
            declaredClasses.reserve(sortedClasses.size());
            classSnapshots.reserve(sortedClasses.size());
            for (const GraphicsBackingClass& sortedCls : sortedClasses) {
                declaredClasses.push_back(DeclaredClass{ShapeKey{sortedCls.bytes, sortedCls.alignment}, sortedCls.slotCount});
                declaredSlotTotal += sortedCls.slotCount;
                auto cls = std::make_unique<ClassGrantState>();
                cls->bytes = sortedCls.bytes;
                cls->alignment = sortedCls.alignment;
                cls->requested = sortedCls.slotCount;
                cls->target = sortedCls.slotCount;
                cls->requestedAggregate = sortedCls.slotCount;
                updateClassSnapshot(*cls);
                cls->reclaimLink.bind(&outbox, cls.get(), OutboundKind::HostReclaim);
                classStates.push_back(std::move(cls));
            }
            publishFramesScratch.reserve(GraphicsFrameWire::kMaxFrames);
            publishFrameSlicesScratch.reserve(GraphicsFrameWire::kMaxFrames);
        }
        if (canRead) {
            std::lock_guard<std::mutex> bufLock(readerBufferMutex);
            freeReaderFrameBuffers.reserve(16U);
            for (std::size_t i = 0; i < 4U; ++i) {
                std::vector<std::uint8_t> buf;
                buf.reserve(4096U);
                freeReaderFrameBuffers.push_back(std::move(buf));
            }
        }
        if (canRead) {
            std::lock_guard<std::mutex> readerLock(readerMutex);
            ensureReaderNodesLocked(16U);
        }
    }

    enum class InstallPhase : std::uint8_t { ColdPrepared = 0, Installed = 1, RetireQueued = 2, Retired = 3 };

    static void wakeThunk(void* const ctx) noexcept
    {
        static_cast<Impl*>(ctx)->channel->wakeDuplex();
    }

    std::shared_ptr<HostShared> shared;
    const GraphicsPeerId peerId;
    const GraphicsConnectionEpoch epoch;
    const GraphicsPeerRole role;
    const bool canWrite; // immutable capabilities; the access right of each Install, not these, decides a mapping
    const bool canRead;
    // Automatic broadcast of published batches reaches only plain Readers that did not ask to be offered frames instead.
    const bool receivesBroadcast;
    const std::vector<GraphicsBackingClass> classes;
    std::unique_ptr<PlaneChannel> channel;
    std::unique_ptr<GraphicsPeerProcess> process;

    std::thread ioThread;
    std::thread watcherThread;
    std::atomic<bool> localClose{false};
    std::atomic<bool> ended{false};
    std::atomic<bool> finished{false};
    std::atomic<bool> epochDead{false};

    // I/O thread only.
    bool endSet = false;
    GraphicsSessionEndReason endReason = GraphicsSessionEndReason::PeerClosed;
    GraphicsProtocolError protocolError = GraphicsProtocolError::None;
    PlaneText endDetail;

    struct InstalledBacking;
    struct OfferRecord;

    /** One broker Reader lease this session holds for one backing of one offered frame message. */
    struct ReaderLease final
    {
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        InstalledBacking* backing = nullptr;
        OfferRecord* offer = nullptr;
        /** The part of the backing this offer carried: the only bytes a Reader reference of this lease may reach. */
        OfferExtent extent;
    };

    /**
     * One offered Frame message and the leases it created, one per backing. Several offers of the same backing and
     * generation may be live at once, each with its own record and leases, over the one read-only mapping the backing has.
     * Records are pooled with their buffers, so a steady stream of offers allocates nothing, and address-stable
     * (offerRecords owns them) because the outbox links to the frame link.
     */
    struct OfferRecord final
    {
        GraphicsOfferId offerId = 0;
        bool targeted = false;
        bool unstartedAtReap = false;
        std::vector<std::uint8_t> encodedFrame;
        OutboundLink frameLink;
        std::vector<GraphicsLeaseId> leaseIds;
        std::size_t liveLeases = 0;
        OfferRecord* nextFree = nullptr;
    };

    struct PendingControlMessage final
    {
        std::vector<std::uint8_t> payload;
        OutboundLink link;
    };

    struct ShapeKey final
    {
        std::size_t bytes = 0;
        std::size_t alignment = 0;

        [[nodiscard]] bool operator==(const ShapeKey& other) const noexcept
        {
            return bytes == other.bytes && alignment == other.alignment;
        }
    };


    using ReaderLeaseIndex = std::unordered_map<GraphicsLeaseId, ReaderLease>;

    struct InstalledBacking final
    {
        GraphicsAllocationId allocationId = 0;
        // The access right this install gives the peer's mapping. A backing offered for reading to a peer that also holds
        // its writer grant is a second InstalledBacking, in installedRead, with its own descriptor, phase and Retire.
        GraphicsBackingAccess access = GraphicsBackingAccess::Writable;
        InstallPhase phase = InstallPhase::ColdPrepared;
        std::size_t activeDependents = 0;
        std::optional<Ipc::RegionDescriptor> descriptor;
        bool readOnlyDescriptor = false;
        std::uint64_t mappedBytes = 0;
        std::uint64_t payloadOffset = 0;
        std::uint64_t payloadCapacity = 0;
        std::uint64_t alignment = 0;
        OutboundLink installLink;
        OutboundLink retireLink;
    };

    static constexpr auto kResourceCauseCount = static_cast<std::size_t>(GraphicsResourceCause::InternalFailure) + 1U;
    static constexpr auto kResourceObservationInterval = std::chrono::milliseconds(250);

    struct ClassGrantState final
    {
        std::size_t bytes = 0;
        std::size_t alignment = 0;
        // Consumer baseline, independent of the effective grant target.
        std::size_t requested = 0;
        std::size_t target = 0;
        std::size_t requestedAggregate = 0;
        std::uint64_t controlRevision = 0;
        std::uint64_t demandCutoff = 0;
        bool active = true;
        bool declared = true;
        std::array<std::chrono::steady_clock::time_point, kResourceCauseCount> nextRefillObservation{};
        std::optional<GraphicsResourceCause> lastRefillSuppressed;
        // Slots demand growth added above the baseline (never more than target - requested). Only these wait out the
        // idle window; a consumer lowering its baseline drops the rest of the excess at once.
        std::size_t grown = 0;
        std::size_t outstanding = 0;
        // Credits a shrink already asked the peer to return whose Release has not arrived yet (I/O thread only).
        std::size_t shrinkReclaimRequested = 0;
        bool starved = false;
        bool retryEligible = false;
        std::uint64_t observedCapacityRevision = 0;
        std::chrono::steady_clock::time_point retryNotBefore{};
        std::chrono::milliseconds allocationBackoff{0};
        std::chrono::steady_clock::time_point lastDemand{};
        bool publishTopUpPending = false;
        bool warmUpPending = false;
        OutboundLink reclaimLink;
        std::uint64_t reclaimCount = 0;
        // One ClassRetire message is in flight; duplicate Retire ops wait for the same answer.
        bool retirePending = false;
        bool retireSuperseded = false;
        std::uint64_t retireRevision = 0;
        std::vector<std::uint64_t> retireQueuedRevisions;
    };

    struct ClassOp final
    {
        GraphicsClassControlOp op;
        std::uint64_t revision = 0;
    };

    struct GrantRecord final
    {
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        ClassGrantState* classState = nullptr;
        std::uint64_t classBytes = 0;
        std::uint64_t alignment = 0;
        std::uint64_t mappedBytes = 0;
        std::uint64_t payloadOffset = 0;
        std::uint64_t grantSequence = 0;
        bool active = false;
        bool published = false;
        OutboundLink grantLink;
        GrantRecord* nextFree = nullptr;
    };

    struct FixedSlotGrant final
    {
        GraphicsBufferSetId setId = 0;
        std::uint32_t slotIndex = 0;
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        std::uint64_t mappedBytes = 0;
        std::uint64_t payloadOffset = 0;
        std::uint64_t payloadCapacity = 0;
        std::uint64_t alignment = 0;
        std::uint64_t grantSequence = 0;
        bool active = false;
        bool published = false;
        OutboundLink grantLink;
    };

    struct HostBufferSetRecord final
    {
        GraphicsBufferSetId setId = 0;
        std::size_t bytes = 0;
        std::size_t alignment = 0;
        bool released = false;
        std::vector<std::unique_ptr<FixedSlotGrant>> slots;
    };

    struct MatchedWriter final
    {
        GrantRecord* cls = nullptr;
        FixedSlotGrant* fixed = nullptr;
    };

    struct PendingGrant final
    {
        GrantRecord* grantRec = nullptr;
        std::unique_ptr<InstalledBacking> newBacking;
        GraphicsAllocationId allocationId = 0;
    };

    // Lock order: transactionMutex -> installedMutex -> readerMutex -> classControlMutex -> controlMessagesMutex -> outbox.mutex().
    // Never call broker inside locks.
    std::mutex transactionMutex;
    std::mutex installedMutex;
    // Writable installs, one per backing this session was granted. Read-only installs for offered frames live apart in
    // installedRead, so one session can hold both a writable and a read-only mapping of the same backing.
    std::unordered_map<GraphicsAllocationId, std::unique_ptr<InstalledBacking>> installed;
    std::unordered_map<GraphicsAllocationId, std::unique_ptr<InstalledBacking>> installedRead;
    std::mutex readerMutex; // readerLeases: producer I/O threads add, this session's I/O thread removes
    ReaderLeaseIndex readerLeases;
    // Spare index nodes and offer records (readerMutex): the steady state recycles them and allocates nothing.
    std::vector<ReaderLeaseIndex::node_type> freeReaderNodes;
    std::size_t readerNodesCreated = 0;
    std::vector<std::unique_ptr<OfferRecord>> offerRecords;
    OfferRecord* offerFreeHead = nullptr;
    GraphicsOfferId nextOfferId = 1; // transactionMutex
    // Serializes targeted offers per session and owns their encode scratch (capacity is reused).
    std::mutex offerMutex;
    std::vector<std::uint8_t> offerTailScratch;
    std::vector<PublishStorageRef> offerLeasesScratch;
    std::vector<OfferExtent> offerExtentsScratch;
    std::mutex readerBufferMutex;
    std::vector<std::vector<std::uint8_t>> freeReaderFrameBuffers;
    std::vector<GraphicsReaderLease> readerShareLeasesScratch;
    std::vector<std::unique_ptr<InstalledBacking>> readerColdInstallsScratch;
    std::vector<FrameLeaseEntry> readerEntriesScratch;
    std::vector<InstalledBacking*> readerPinnedScratch;
    std::vector<GraphicsLeaseId> readerInsertedLeaseScratch;
    std::vector<GraphicsAllocationId> readerInsertedInstallScratch;

    std::mutex classControlMutex;
    std::vector<ClassOp> pendingClassOps;
    std::uint64_t nextControlRevision = 1; // classControlMutex

    mutable std::mutex classSnapshotMutex;
    std::vector<GraphicsClassControlSnapshot> classSnapshots;
    mutable std::uint64_t observationRevision = 0; // classSnapshotMutex
    std::vector<ShapeKey> refusedShapes;
    /**
     * Writer-slot high-water this epoch currently holds per shape (invitation classes, consumer prepareClasses /
     * setClassTargets raises and demand growth), and their sum. Deactivation keeps the entry; a successful Retire
     * erases it and returns its slots. Classes in use or awaiting a retirement reply therefore stay within
     * kMaxBackingClasses shapes and kMaxWriterSlots slots so peer-advertised metadata stays bounded. Guarded by
     * classControlMutex.
     */
    struct DeclaredClass final
    {
        ShapeKey key;
        std::size_t slotCount = 0;
    };
    std::vector<DeclaredClass> declaredClasses;
    std::size_t declaredSlotTotal = 0;
    std::atomic<bool> classUpdatePending{false};

    /**
     * A cold demand for a shape no control has declared yet, held unanswered until a class control for the shape
     * is applied or kParkedDemandDeadline elapses (I/O thread only, reserved to kMaxBackingClasses). Answering it at
     * once could only say Capacity without a cause: the declaration it triggers lands a moment later, and the peer
     * keeps relying on that cause-less result. Held, it is resolved by a full demand turn once the class exists, so
     * its result and observation carry the real decision (grant, configured limit, headroom pressure).
     */
    struct ParkedDemand final
    {
        std::size_t bytes = 0;
        std::size_t alignment = 0;
        std::uint64_t sequence = 0;
        std::chrono::steady_clock::time_point deadline{};
    };
    std::vector<ParkedDemand> parkedDemands;

    std::mutex controlMessagesMutex;
    std::unordered_map<PendingControlMessage*, std::unique_ptr<PendingControlMessage>> pendingControlMessages;

    // Producer I/O thread grant pool and credit state (stable addresses across prepareClasses growth).
    std::vector<std::unique_ptr<ClassGrantState>> classStates;
    // Retired class records kept only while an outbox Reclaim link that names them is still in flight.
    std::vector<std::unique_ptr<ClassGrantState>> drainedClassStates;
    // An inactive discovery fence can precede any declaration. Bound these records separately from v5 metadata.
    std::size_t undeclaredClassFences = 0;
    std::atomic<bool> budgetObservationPending{false};
    bool observedPressureActive = false;
    GraphicsResourceCause observedPressureCause = GraphicsResourceCause::Unknown;
    // A bounded mailbox for failures from materialization on an offer caller. Each cause keeps its latest value.
    std::mutex materializationObservationMutex;
    std::array<std::chrono::steady_clock::time_point, kResourceCauseCount> nextMaterializationObservation{};
    std::array<std::optional<GraphicsFrameResourceObservation>, kResourceCauseCount> materializationObservations;
    std::atomic<bool> materializationObservationPending{false};
    std::vector<std::unique_ptr<GrantRecord[]>> grantChunks;
    std::vector<GrantRecord*> allGrantRecords;
    std::size_t grantPoolSize = 0;
    GrantRecord* grantFreeHead = nullptr;
    std::vector<PendingGrant> pendingGrantScratch;
    std::size_t starvedClassCount = 0;
    /** New backings any top-up allocated in the current I/O turn (I/O thread only); see kNewBackingsPerTurn. */
    std::size_t turnNewBackings = 0;
    std::uint64_t grantsIssued = 0;
    std::uint64_t peerGrantsReceived = 0;
    std::atomic<bool> topUpPending{false};
    std::atomic<bool> reclaimPending{false};
    std::atomic<bool> pressureReclaimPending{false};
    std::atomic<bool> pressureRecoveryPending{false};
    std::atomic<bool> hasRetryEligible{false};
    // I/O thread only: re-evaluate the shrink Reclaim (set when a Reclaim link was busy or just completed).
    bool shrinkReclaimDirty = false;
    // A lowered class still holds backings above its target that are in use; any Idle transition wakes the I/O thread.
    std::atomic<bool> retireDebt{false};
    std::atomic<bool> hasAnyStarved{false};
    std::atomic<bool> hasUnusedGrants{false};

    // Producer I/O thread fixed buffer sets (separate from classStates and allGrantRecords).
    std::unordered_map<GraphicsBufferSetId, std::unique_ptr<HostBufferSetRecord>> bufferSets;
    std::vector<std::unique_ptr<HostBufferSetRecord>> drainingBufferSets;
    std::unordered_map<GraphicsLeaseId, FixedSlotGrant*> fixedGrantsByLease;
    std::mutex fixedRegrantMutex;
    std::vector<std::pair<GraphicsBufferSetId, std::uint32_t>> pendingFixedRegrants;
    std::atomic<bool> fixedRegrantPending{false};
    /** The arena gave memory back, whoever used it; the I/O thread reports it once for all until then. */
    std::atomic<bool> memoryFreedPending{false};

    // Producer I/O thread publish scratch (grown only at setup or prepareClasses).
    std::size_t publishScratchCap = 0;
    std::vector<PublishStorageRef> publishLeasesScratch;
    std::vector<OfferExtent> publishReaderExtentsScratch;
    std::vector<GraphicsAllocationRef> publishViewsScratch;
    std::vector<MatchedWriter> publishMatchedGrantsScratch;
    std::vector<FrameBodySlice> publishFrameSlicesScratch;
    std::vector<GraphicsFrame> publishFramesScratch;
    std::vector<GraphicsLeaseId> publishSeenKeys;
    std::vector<std::uint32_t> publishSeenStamps;
    std::uint32_t publishStamp = 0;
    // Bounded decode content pool; grown with the granted slots, never replaced, so the decode context stays valid.
    std::shared_ptr<GraphicsFrameContentPool> framePool = GraphicsFrameContentPool::create(32U);
    GraphicsFrameContext decodeContext = GraphicsFrameContext::local().withContentPool(framePool);

    Outbox outbox;
    std::size_t activeRetireQueued = 0;
    std::array<char, kMaxControlWireBytes> controlTxBuffer{};

    std::atomic<std::uint64_t> statInstalls{0};
    std::atomic<std::uint64_t> statRetires{0};
    std::atomic<std::size_t> statRetireHighWater{0};
    std::atomic<std::uint64_t> statGrants{0};
    std::atomic<std::uint64_t> statCreditRequests{0};
    std::atomic<std::uint64_t> statReclaims{0};
    std::atomic<std::uint64_t> statRetiredCredits{0};
    std::atomic<std::uint64_t> statRetiredBytes{0};
    std::atomic<std::size_t> statRetirePending{0};
    std::atomic<std::uint64_t> statFrames{0};
    std::atomic<std::uint64_t> statReleases{0};
    std::atomic<std::uint64_t> statOffers{0};
    std::atomic<std::uint64_t> statOffersReleased{0};
    std::atomic<std::uint64_t> statWritersSealed{0};
    std::atomic<std::uint64_t> statTransactions{0};
    std::atomic<std::uint64_t> statTransactionReaderRefs{0};
    std::atomic<std::uint64_t> statTransactionPublishedRefs{0};

    ~Impl()
    {
        joinThreads();
    }

    void start()
    {
        watcherThread = std::thread([this] { watch(); });
        ioThread = std::thread([this] { run(); });
    }

    /** Closes the channel only; the process watcher keeps observing so a later exit still retires the epoch. */
    void requestClose() noexcept
    {
        localClose.store(true, std::memory_order_release);
        channel->close();
    }

    /** Closes the channel and stops waiting for the process (host shutdown). */
    void requestStop() noexcept
    {
        localClose.store(true, std::memory_order_release);
        channel->close();
        process->cancelWait();
    }

    void joinThreads() noexcept
    {
        if (ioThread.joinable()) {
            if (ioThread.get_id() == std::this_thread::get_id()) {
                ioThread.detach(); // last reference dropped on the session's own thread; cannot self-join
            } else {
                ioThread.join();
            }
        }
    }

    bool fail(const GraphicsSessionEndReason reason, const GraphicsProtocolError error, PlaneText text = {})
    {
        if (!endSet) {
            endSet = true;
            endReason = reason;
            protocolError = error;
            endDetail = std::move(text);
        }
        return false;
    }

    bool protocolFail(const GraphicsProtocolError error, PlaneText text = {})
    {
        return fail(GraphicsSessionEndReason::ProtocolError, error, std::move(text));
    }

    [[nodiscard]] GraphicsSessionEndReason closedReason() const
    {
        if (shared->stopping.load(std::memory_order_acquire)) return GraphicsSessionEndReason::Shutdown;
        if (localClose.load(std::memory_order_acquire)) return GraphicsSessionEndReason::LocalClose;
        return GraphicsSessionEndReason::PeerClosed;
    }

    void emitEvent(GraphicsSessionEvent event) const
    {
        if (shared->stopping.load(std::memory_order_acquire) || !shared->callbacks.onSessionEvent) return;
        event.peerId = peerId;
        event.epoch = epoch;
        event.role = role;
        shared->callbacks.onSessionEvent(event);
    }

    // -- Process watcher ----------------------------------------------------

    /** Blocks on the pinned process handle; on exit it wakes the I/O thread by closing the channel. */
    void watch()
    {
        if (process->waitForExit(-1)) {
            channel->close();
        }
    }

    void armStartedLink(OutboundLink& link, PlaneChannel::TxCursor& tx)
    {
        tx.reset();
        switch (link.kind) {
        case OutboundKind::HostInstall: {
            auto* const backing = static_cast<InstalledBacking*>(link.record);
            Ipc::RegionDescriptor desc;
            bool readOnly = false;
            std::uint64_t allocId = 0;
            std::uint64_t mapped = 0;
            std::uint64_t offset = 0;
            std::uint64_t capacity = 0;
            std::uint64_t align = 0;
            std::uint32_t accessCode = 0;
            {
                std::lock_guard<std::mutex> lock(installedMutex);
                allocId = backing->allocationId;
                accessCode = static_cast<std::uint32_t>(backing->access);
                mapped = backing->mappedBytes;
                offset = backing->payloadOffset;
                capacity = backing->payloadCapacity;
                align = backing->alignment;
                readOnly = backing->readOnlyDescriptor;
                if (backing->descriptor.has_value()) {
                    desc = std::move(*backing->descriptor);
                    backing->descriptor.reset();
                }
            }
            const std::size_t wireBytes = encodeInstallInline(
                controlTxBuffer.data(), allocId, mapped, offset, capacity, align, accessCode);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            if (desc.valid()) {
                tx.descriptor = std::move(desc);
                tx.readOnlyDescriptor = readOnly;
            }
            break;
        }
        case OutboundKind::HostGrant: {
            auto* const rec = static_cast<GrantRecord*>(link.record);
            const std::size_t wireBytes = encodeGrantInline(
                controlTxBuffer.data(), rec->allocationId, rec->leaseId, rec->generation,
                rec->classBytes, rec->alignment, rec->mappedBytes, rec->payloadOffset);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::HostBufferSetGrant: {
            auto* const slot = static_cast<FixedSlotGrant*>(link.record);
            const std::size_t wireBytes = encodeBufferSetGrantInline(
                controlTxBuffer.data(), slot->setId, slot->slotIndex, slot->allocationId,
                slot->leaseId, slot->generation, slot->mappedBytes, slot->payloadOffset,
                slot->payloadCapacity, slot->alignment);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::HostFrame: {
            auto* const offer = static_cast<OfferRecord*>(link.record);
            tx.slices[0] = PlaneChannel::TxSlice{
                reinterpret_cast<const char*>(offer->encodedFrame.data()),
                offer->encodedFrame.size()};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::HostRetire: {
            auto* const backing = static_cast<InstalledBacking*>(link.record);
            const std::size_t wireBytes = encodeRetireInline(
                controlTxBuffer.data(), backing->allocationId, static_cast<std::uint32_t>(backing->access));
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::HostReclaim: {
            const auto* const cls = static_cast<const ClassGrantState*>(link.record);
            const std::size_t wireBytes = encodeReclaimInline(
                controlTxBuffer.data(), cls->bytes, cls->alignment, cls->reclaimCount);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::HostClassUpdate:
        case OutboundKind::HostClassRefused:
        case OutboundKind::HostClassDemandResult:
        case OutboundKind::HostBufferSetCreated:
        case OutboundKind::HostClassRetire: {
            const auto* const msg = static_cast<const PendingControlMessage*>(link.record);
            tx.slices[0] = PlaneChannel::TxSlice{
                reinterpret_cast<const char*>(msg->payload.data()),
                msg->payload.size()};
            tx.sliceCount = 1U;
            break;
        }
        default:
            break;
        }
    }

    void completeStartedLink(OutboundLink& link) noexcept
    {
        switch (link.kind) {
        case OutboundKind::HostInstall: {
            auto* const backing = static_cast<InstalledBacking*>(link.record);
            std::optional<Ipc::RegionDescriptor> droppedDesc;
            {
                std::lock_guard<std::mutex> instLock(installedMutex);
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                outbox.completeLocked(link);
                if (backing->phase == InstallPhase::ColdPrepared) {
                    backing->phase = InstallPhase::Installed;
                }
                droppedDesc = std::move(backing->descriptor);
            }
            droppedDesc.reset();
            statInstalls.fetch_add(1U, std::memory_order_relaxed);
            break;
        }
        case OutboundKind::HostGrant:
            outbox.complete(link);
            statGrants.fetch_add(1U, std::memory_order_relaxed);
            break;
        case OutboundKind::HostBufferSetGrant: {
            outbox.complete(link);
            statGrants.fetch_add(1U, std::memory_order_relaxed);
            pruneDrainingBufferSets();
            break;
        }
        case OutboundKind::HostFrame: {
            auto* const offer = static_cast<OfferRecord*>(link.record);
            std::vector<std::uint8_t> recycled;
            {
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                outbox.completeLocked(link);
                recycled = std::move(offer->encodedFrame);
            }
            returnReaderFrameBuffer(std::move(recycled));
            statFrames.fetch_add(1U, std::memory_order_relaxed);
            break;
        }
        case OutboundKind::HostRetire: {
            auto* const backing = static_cast<InstalledBacking*>(link.record);
            const GraphicsAllocationId allocId = backing->allocationId;
            std::unique_ptr<InstalledBacking> droppedBacking;
            {
                std::lock_guard<std::mutex> instLock(installedMutex);
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    outbox.completeLocked(link);
                    if (backing->phase == InstallPhase::RetireQueued && activeRetireQueued > 0U) {
                        --activeRetireQueued;
                    }
                    backing->phase = InstallPhase::Retired;
                }
                if (backing->activeDependents == 0U && backing->installLink.isIdle() && backing->retireLink.isIdle()) {
                    auto& table = backing->access == GraphicsBackingAccess::Writable ? installed : installedRead;
                    const auto it = table.find(allocId);
                    if (it != table.end() && it->second.get() == backing) {
                        droppedBacking = std::move(it->second);
                        table.erase(it);
                    }
                }
            }
            droppedBacking.reset();
            statRetires.fetch_add(1U, std::memory_order_relaxed);
            break;
        }
        case OutboundKind::HostReclaim:
            outbox.complete(link);
            statReclaims.fetch_add(1U, std::memory_order_relaxed);
            // A shrink request that met a busy link is re-evaluated now that the link is free.
            shrinkReclaimDirty = true;
            for (auto it = drainedClassStates.begin(); it != drainedClassStates.end();) {
                it = (*it)->reclaimLink.isIdle() ? drainedClassStates.erase(it) : std::next(it);
            }
            break;
        case OutboundKind::HostClassUpdate:
        case OutboundKind::HostClassRefused:
        case OutboundKind::HostClassDemandResult:
        case OutboundKind::HostBufferSetCreated:
        case OutboundKind::HostClassRetire: {
            auto* const msg = static_cast<PendingControlMessage*>(link.record);
            std::unique_ptr<PendingControlMessage> droppedMsg;
            {
                std::lock_guard<std::mutex> msgLock(controlMessagesMutex);
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    outbox.completeLocked(link);
                }
                const auto it = pendingControlMessages.find(msg);
                if (it != pendingControlMessages.end()) {
                    droppedMsg = std::move(it->second);
                    pendingControlMessages.erase(it);
                }
            }
            droppedMsg.reset();
            break;
        }
        default:
            outbox.complete(link);
            break;
        }
    }

    // -- I/O loop -------------------------------------------------------------

    void run()
    {
        PlaneText duplexError;
        if (!channel->beginDuplex(&duplexError)) {
            const GraphicsSessionEndReason reason = channel->isClosed()
                ? closedReason()
                : GraphicsSessionEndReason::ChannelError;
            (void)fail(reason, GraphicsProtocolError::None, duplexError);
            reapOutboxAndRecords(nullptr);
            finish();
            return;
        }

        PlaneChannel::TxCursor activeTx;
        OutboundLink* startedLink = nullptr;
        bool running = !outbox.hasStateViolation() && (!canWrite || preGrant());

        while (running) {
            deliverPendingResourceObservations();
            if (canWrite) {
                if (memoryFreedPending.exchange(false, std::memory_order_acq_rel)) notifyMemoryChanged();
                if (fixedRegrantPending.exchange(false, std::memory_order_acq_rel)) {
                    running = processPendingFixedRegrants();
                    if (!running) break;
                }
                const bool runTopUp = topUpPending.exchange(false, std::memory_order_acq_rel);
                if (classUpdatePending.exchange(false, std::memory_order_acq_rel)) {
                    running = processPendingClassUpdates();
                    if (!running) break;
                }
                if (!shrinkIdleClasses()) break;
                if (!resolveParkedDemands()) break;
                {
                    const bool pressurePending = pressureReclaimPending.exchange(false, std::memory_order_acq_rel);
                    const bool fairnessPending = reclaimPending.exchange(false, std::memory_order_acq_rel);
                    if (pressurePending || fairnessPending) {
                        // Fairness (a starved peer) reclaims every unused grant as before; only
                        // pressure reclaim is bounded by the live arena excess.
                        running = processReclaimPending(pressurePending && !fairnessPending);
                        if (!running) break;
                    }
                }
                if (shrinkReclaimDirty) {
                    shrinkReclaimDirty = false;
                    running = reclaimShrinkExcess();
                    if (!running) break;
                }
                if (runTopUp) {
                    if (retireDebt.load(std::memory_order_acquire)) {
                        retireExcessBackings();
                    }
                    if (pressureRecoveryPending.exchange(false, std::memory_order_acq_rel)) {
                        for (const auto& cls : classStates) {
                            cls->warmUpPending = cls->active;
                        }
                    }
                    for (const auto& cls : classStates) {
                        if (!cls->warmUpPending) continue;
                        cls->warmUpPending = false;
                        if (!topUpClass(*cls, false, false)) { running = false; break; }
                    }
                    if (running) running = topUpStarvedClasses() && retryClasses();
                    if (!running) break;
                }
            }
            if (outbox.hasStateViolation()) {
                protocolFail(GraphicsProtocolError::OutboundStateViolation,
                    GE_PLANE_TEXT("Outbound link state violation."));
                break;
            }
            if (startedLink == nullptr) {
                startedLink = outbox.startNext();
                if (startedLink != nullptr) {
                    armStartedLink(*startedLink, activeTx);
                }
            }

            int receiveSlice = kReceiveSliceMs;
            const auto now = std::chrono::steady_clock::now();
            for (const auto& cls : classStates) {
                if (cls->target > cls->requested) {
                    const auto delay = shared->pressureActive.load(std::memory_order_acquire)
                        ? std::chrono::milliseconds(1000) : shrinkIdleDelay();
                    const auto deadline = cls->lastDemand + delay;
                    if (now >= deadline) receiveSlice = 0;
                    else {
                        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                        receiveSlice = std::min(receiveSlice, static_cast<int>(ms + 1));
                    }
                }
                if (!cls->retryEligible) continue;
                if (now - cls->lastDemand >= std::chrono::seconds(30)) {
                    setRetryEligible(*cls, false);
                } else if (cls->allocationBackoff.count() > 0 && !shared->pressureActive.load(std::memory_order_acquire)) {
                    if (now >= cls->retryNotBefore) {
                        topUpPending.store(true, std::memory_order_release);
                        receiveSlice = 0;
                    } else {
                        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(cls->retryNotBefore - now).count();
                        receiveSlice = std::min(receiveSlice, static_cast<int>(ms + 1));
                    }
                } else {
                    const auto expiry = cls->lastDemand + std::chrono::seconds(30);
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(expiry - now).count();
                    receiveSlice = std::min(receiveSlice, static_cast<int>(ms + 1));
                }
            }
            for (const auto& parked : parkedDemands) {
                if (now >= parked.deadline) receiveSlice = 0;
                else {
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(parked.deadline - now).count();
                    receiveSlice = std::min(receiveSlice, static_cast<int>(ms + 1));
                }
            }
            if (topUpPending.load(std::memory_order_acquire)
                || fixedRegrantPending.load(std::memory_order_acquire)
                || memoryFreedPending.load(std::memory_order_acquire)) receiveSlice = 0;
            PlaneChannel::RxFrameView rx{};
            PlaneChannel::IpcFailure failure{};
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
            GraphicsFramePlaneTestProbe::observePumpBoundary();
            if (GraphicsFramePlaneTestProbe::hostBeforePumpPeer.load() == peerId) {
                GraphicsFramePlaneTestProbe::hostBeforePump.wait();
            }
#endif
            const auto events = channel->pumpDuplex(
                startedLink != nullptr ? &activeTx : nullptr, &rx, {receiveSlice}, &failure);
            // One pump is one I/O turn: the new-backing bound is shared by everything between two pumps, from the
            // messages this pump delivers through the top-up that follows them (and by preGrant before the first pump).
            turnNewBackings = 0U;
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
            GraphicsFramePlaneTestProbe::observeHostWrite(peerId,
                startedLink && startedLink->kind == OutboundKind::HostFrame,
                activeTx.prepared, activeTx.bytesSent, activeTx.totalBytes);
#endif

            if (events.testFlag(PlaneChannel::DuplexEvent::WriteComplete)) {
                if (startedLink != nullptr) {
                    activeTx.reset();
                    completeStartedLink(*startedLink);
                    startedLink = nullptr;
                }
            }
            if (events.testFlag(PlaneChannel::DuplexEvent::ReadComplete)) {
                running = handleMessage(rx);
            }
            if (running && events.testFlag(PlaneChannel::DuplexEvent::Closed)) {
                running = fail(closedReason(), GraphicsProtocolError::None, failureText(failure));
            }
            if (running && events.testFlag(PlaneChannel::DuplexEvent::Error)) {
                running = fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None, failureText(failure));
            }
            if (running && outbox.hasStateViolation()) {
                running = protocolFail(GraphicsProtocolError::OutboundStateViolation,
                    GE_PLANE_TEXT("Outbound link state violation."));
            }
        }

        reapOutboxAndRecords(&activeTx);
        finish();
    }

    void reapOutboxAndRecords(PlaneChannel::TxCursor* const activeTx) noexcept
    {
        outbox.closeAllAdmission();
        channel->close();
        // An enqueue that already acquired transactionMutex must finish its commit or rollback before
        // closeEpoch. Later enqueues observe closed admission before sharing any backing.
        std::unique_lock<std::mutex> txLock(transactionMutex);
        if (activeTx != nullptr) {
            activeTx->reset();
        }
        std::unordered_map<GraphicsAllocationId, std::unique_ptr<InstalledBacking>> droppedInstalled;
        std::unordered_map<GraphicsAllocationId, std::unique_ptr<InstalledBacking>> droppedInstalledRead;
        ReaderLeaseIndex droppedReaderLeases;
        std::vector<ReaderLeaseIndex::node_type> droppedReaderNodes;
        std::vector<std::unique_ptr<OfferRecord>> droppedOfferRecords;
        std::unordered_map<PendingControlMessage*, std::unique_ptr<PendingControlMessage>> droppedControlMessages;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            std::lock_guard<std::mutex> readerLock(readerMutex);
            std::lock_guard<std::mutex> msgLock(controlMessagesMutex);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            if (endSet && endReason == GraphicsSessionEndReason::CleanGoodbye) {
                // Only a still-Linked Frame has never been selected for transport. Do not infer receipt
                // from a started cursor or release a completed Frame. unlinkAllLocked resets every link.
                for (const auto& offer : offerRecords) {
                    offer->unstartedAtReap = offer->frameLink.state == OutboundState::Linked;
                }
            }
            OutboundLink* detached = outbox.unlinkAllLocked();
            while (detached != nullptr) {
                OutboundLink* const nxt = detached->batchNext;
                detached->batchNext = nullptr;
                detached = nxt;
            }
            activeRetireQueued = 0U;
            droppedInstalled.swap(installed);
            droppedInstalledRead.swap(installedRead);
            droppedReaderLeases.swap(readerLeases);
            droppedReaderNodes.swap(freeReaderNodes);
            droppedOfferRecords.swap(offerRecords);
            offerFreeHead = nullptr;
            readerNodesCreated = 0;
            droppedControlMessages.swap(pendingControlMessages);
        }
        {
            std::lock_guard<std::mutex> bufLock(readerBufferMutex);
            freeReaderFrameBuffers.clear();
        }
        txLock.unlock();
        // All remaining Reader leases still have their original identity in the index. Reconcile only
        // never-started offers on a clean Goodbye. closeEpoch removes installation marks; started
        // or completed frames and failed releases retain the existing outstanding-holder handling.
        for (const auto& [leaseId, lease] : droppedReaderLeases) {
            if (lease.offer != nullptr && lease.offer->unstartedAtReap) {
                (void)shared->broker.releaseLease(leaseId, lease.generation, peerId, epoch);
            }
        }
        droppedControlMessages.clear();
        droppedReaderLeases.clear();
        droppedReaderNodes.clear();
        droppedOfferRecords.clear();
        droppedInstalled.clear();
        droppedInstalledRead.clear();
    }

    bool handleMessage(PlaneChannel::RxFrameView& rx)
    {
        if (rx.descriptor.has_value()) {
            rx.descriptor.reset();
            return protocolFail(GraphicsProtocolError::UnsolicitedDescriptor, GE_PLANE_TEXT("The peer attached a region descriptor."));
        }
        const auto payload = detail::borrowBytes(rx.data, rx.size);
        MessageType type{};
        switch (peekMessageHeader(payload, &type)) {
        case MessageHeaderStatus::Ok:
            break;
        case MessageHeaderStatus::UnknownType:
            return protocolFail(GraphicsProtocolError::UnknownMessageType, GE_PLANE_TEXT("Unknown message type."));
        case MessageHeaderStatus::Truncated:
        case MessageHeaderStatus::BadFlags:
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed message header."));
        }

        if (type == MessageType::Goodbye) {
            GoodbyeMessage goodbye;
            if (!decodeGoodbye(payload, &goodbye)) {
                return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed Goodbye."));
            }
            peerGrantsReceived = goodbye.grantsReceived;
            return fail(GraphicsSessionEndReason::CleanGoodbye, GraphicsProtocolError::None);
        }
        if (type == MessageType::Release) return handleRelease(payload);
        if (canWrite) {
            if (type == MessageType::CreditRequest) return handleCreditRequest(payload);
            if (type == MessageType::Publish) return handlePublish(payload);
            if (type == MessageType::ClassDemand) return handleClassDemand(payload);
            if (type == MessageType::ClassRetired) return handleClassRetired(payload);
            if (type == MessageType::CreateBufferSet) return handleCreateBufferSet(payload);
            if (type == MessageType::ReleaseBufferSet) return handleReleaseBufferSet(payload);
        }
        return protocolFail(GraphicsProtocolError::UnexpectedMessage,
            detail::formatText("Message type %1 is not valid here.", static_cast<int>(type)));
    }

    [[nodiscard]] std::vector<std::uint8_t> acquireReaderFrameBuffer()
    {
        std::vector<std::uint8_t> buf;
        {
            std::lock_guard<std::mutex> bufLock(readerBufferMutex);
            if (!freeReaderFrameBuffers.empty()) {
                buf = std::move(freeReaderFrameBuffers.back());
                freeReaderFrameBuffers.pop_back();
            }
        }
        buf.clear();
        return buf;
    }

    void returnReaderFrameBuffer(std::vector<std::uint8_t>&& buf) noexcept
    {
        buf.clear();
        std::lock_guard<std::mutex> bufLock(readerBufferMutex);
        if (freeReaderFrameBuffers.size() < 64U) {
            freeReaderFrameBuffers.push_back(std::move(buf));
        }
    }

    void allocateGrantChunk(const std::size_t count)
    {
        if (count == 0U) return;
        auto chunk = std::make_unique<GrantRecord[]>(count);
        GrantRecord* const base = chunk.get();
        allGrantRecords.reserve(allGrantRecords.size() + count);
        for (std::size_t i = 0; i < count; ++i) {
            allGrantRecords.push_back(&base[i]);
        }
        for (std::size_t i = count; i > 0U; --i) {
            GrantRecord& rec = base[i - 1U];
            rec.grantLink.bind(&outbox, &rec, OutboundKind::HostGrant);
            rec.nextFree = grantFreeHead;
            grantFreeHead = &rec;
        }
        grantChunks.push_back(std::move(chunk));
        grantPoolSize += count;
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        GraphicsFramePlaneTestProbe::grantPoolHighWater.store(grantPoolSize);
#endif
    }

    void ensurePublishScratchForSlots(const std::size_t totalSlots)
    {
        std::size_t slotSum = totalSlots;
        if (slotSum > GraphicsFrameWire::kMaxStorageRefs) {
            slotSum = GraphicsFrameWire::kMaxStorageRefs;
        }
        if (slotSum > publishScratchCap) {
            publishScratchCap = slotSum;
            publishLeasesScratch.reserve(publishScratchCap);
            publishViewsScratch.reserve(publishScratchCap);
            publishMatchedGrantsScratch.reserve(publishScratchCap);
            publishReaderExtentsScratch.reserve(publishScratchCap);
            if (publishScratchCap > 3U) {
                std::size_t tableCap = 16U;
                while (tableCap < publishScratchCap * 2U) {
                    tableCap <<= 1U;
                }
                if (tableCap > publishSeenKeys.size()) {
                    publishSeenKeys.assign(tableCap, 0U);
                    publishSeenStamps.assign(tableCap, 0U);
                    publishStamp = 0U;
                }
            }
        }
        const std::size_t wantedPool = std::max<std::size_t>(totalSlots * 2U + 8U, 32U);
        framePool->ensureCapacity(wantedPool);
        if (pendingGrantScratch.capacity() < totalSlots) {
            pendingGrantScratch.reserve(totalSlots);
        }
    }

    [[nodiscard]] static bool fitsSize(const std::uint64_t value) noexcept
    {
        return value <= static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)());
    }

    [[nodiscard]] ClassGrantState* findFittingClass(
        const std::size_t bytes, const std::size_t alignment) const noexcept
    {
        for (const auto& cls : classStates) {
            if (cls->active && cls->bytes >= bytes && cls->alignment >= alignment) {
                return cls.get();
            }
        }
        return nullptr;
    }

    [[nodiscard]] ClassGrantState* findExactClass(
        const std::size_t bytes, const std::size_t alignment) const noexcept
    {
        for (const auto& cls : classStates) {
            if (cls->bytes == bytes && cls->alignment == alignment) {
                return cls.get();
            }
        }
        return nullptr;
    }

    [[nodiscard]] GrantRecord* findActiveGrant(const GraphicsLeaseId leaseId) const noexcept
    {
        for (GrantRecord* const rec : allGrantRecords) {
            if (rec->active && rec->leaseId == leaseId) {
                return rec;
            }
        }
        return nullptr;
    }

    [[nodiscard]] FixedSlotGrant* findActiveFixedSlotGrant(const GraphicsLeaseId leaseId) const noexcept
    {
        const auto it = fixedGrantsByLease.find(leaseId);
        return (it != fixedGrantsByLease.end() && it->second != nullptr && it->second->active)
            ? it->second : nullptr;
    }

    void pruneDrainingBufferSets() noexcept
    {
        if (drainingBufferSets.empty()) return;
        for (auto it = drainingBufferSets.begin(); it != drainingBufferSets.end();) {
            bool anyBusy = false;
            for (const auto& slot : (*it)->slots) {
                if (!slot->grantLink.isIdle()) {
                    anyBusy = true;
                    break;
                }
            }
            if (!anyBusy) it = drainingBufferSets.erase(it);
            else ++it;
        }
    }

    [[nodiscard]] static GraphicsFrameError frameErrorOfLease(const GraphicsLeaseError err) noexcept
    {
        switch (err) {
        case GraphicsLeaseError::InvalidInput: return GraphicsFrameError::InvalidInput;
        case GraphicsLeaseError::Capacity:
        case GraphicsLeaseError::BackingStoreCapacity: return GraphicsFrameError::Capacity;
        case GraphicsLeaseError::Disconnected:
        case GraphicsLeaseError::WrongEpoch:
        case GraphicsLeaseError::WrongPeer: return GraphicsFrameError::Disconnected;
        default: return GraphicsFrameError::Allocation;
        }
    }

    bool sendBufferSetCreatedMessage(const BufferSetCreatedMessage& reply)
    {
        const PlaneBytes wire = encodeBufferSetCreated(reply);
        auto msg = std::make_unique<PendingControlMessage>();
        msg->payload.assign(reinterpret_cast<const std::uint8_t*>(detail::byteData(wire)),
            reinterpret_cast<const std::uint8_t*>(detail::byteData(wire)) + wire.size());
        PendingControlMessage* const ptr = msg.get();
        bool wake = false;
        bool committed = false;
        {
            std::lock_guard<std::mutex> lock(controlMessagesMutex);
            auto inserted = pendingControlMessages.emplace(ptr, std::move(msg));
            inserted.first->second->link.bind(&outbox, ptr, OutboundKind::HostBufferSetCreated);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            OutboundBatch batch;
            batch.push(inserted.first->second->link);
            committed = outbox.commitLocked(batch, &wake) == Outbox::CommitStatus::Committed;
            if (!committed) pendingControlMessages.erase(inserted.first);
        }
        outbox.wakeOutsideLock(wake);
        return committed;
    }

    bool handleCreateBufferSet(PlaneBytesView payload)
    {
        CreateBufferSetMessage req;
        if (!decodeCreateBufferSet(payload, &req) || !fitsSize(req.bytes) || !fitsSize(req.alignment)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed CreateBufferSet."));
        }
        const auto bytes = static_cast<std::size_t>(req.bytes);
        const auto alignment = static_cast<std::size_t>(req.alignment);
        const auto bufferCount = static_cast<std::size_t>(req.bufferCount);

        GraphicsResourceEvidence evidence;
        auto createdRes = shared->broker.createBufferSet(
            peerId, epoch, GraphicsBufferSetSpec{bytes, alignment, bufferCount}, &evidence);
        if (!createdRes) {
            // Only the management-storage refusal (MetadataExhaustion evidence)
            // becomes BufferListCapacity; ordinary payload and platform
            // capacity errors keep their existing frame error and reason.
            const bool listTooLarge = evidence.cause == GraphicsResourceCause::MetadataExhaustion;
            const auto err = listTooLarge ? GraphicsFrameError::BufferListCapacity
                                          : frameErrorOfLease(createdRes.error());
            const std::string reason = listTooLarge
                ? "The buffer list itself exceeds the memory budget."
                : createdRes.error() == GraphicsLeaseError::Capacity
                    || createdRes.error() == GraphicsLeaseError::BackingStoreCapacity
                    ? "The global frame memory budget does not allow this fixed buffer set."
                    : "Fixed buffer set allocation failed.";
            return sendBufferSetCreatedMessage(
                BufferSetCreatedMessage{req.requestId, 0U, static_cast<std::uint32_t>(err), reason});
        }

        const GraphicsCreatedBufferSet created = std::move(createdRes).value();
        auto hostSet = std::make_unique<HostBufferSetRecord>();
        hostSet->setId = created.setId;
        hostSet->bytes = created.bytes;
        hostSet->alignment = created.alignment;
        hostSet->slots.reserve(created.grants.size());

        std::vector<std::unique_ptr<InstalledBacking>> newBackings;
        newBackings.reserve(created.grants.size());
        bool exportOk = true;
        for (const auto& entry : created.grants) {
            auto desc = shared->broker.exportWritableDescriptor(
                entry.grant.leaseId, entry.grant.generation, peerId, epoch);
            if (!desc) {
                exportOk = false;
                break;
            }
            auto backing = std::make_unique<InstalledBacking>();
            backing->allocationId = entry.grant.allocationId;
            backing->access = GraphicsBackingAccess::Writable;
            backing->phase = InstallPhase::ColdPrepared;
            backing->descriptor = std::move(desc).value();
            backing->readOnlyDescriptor = false;
            backing->mappedBytes = entry.grant.mappedBytes;
            backing->payloadOffset = entry.grant.payloadOffset;
            backing->payloadCapacity = entry.grant.classBytes;
            backing->alignment = entry.grant.alignment;
            backing->installLink.bind(&outbox, backing.get(), OutboundKind::HostInstall);
            backing->retireLink.bind(&outbox, backing.get(), OutboundKind::HostRetire);
            newBackings.push_back(std::move(backing));

            auto slot = std::make_unique<FixedSlotGrant>();
            slot->setId = created.setId;
            slot->slotIndex = entry.slotIndex;
            slot->allocationId = entry.grant.allocationId;
            slot->leaseId = entry.grant.leaseId;
            slot->generation = entry.grant.generation;
            slot->mappedBytes = entry.grant.mappedBytes;
            slot->payloadOffset = entry.grant.payloadOffset;
            slot->payloadCapacity = entry.grant.classBytes;
            slot->alignment = entry.grant.alignment;
            slot->active = true;
            slot->published = false;
            slot->grantLink.bind(&outbox, slot.get(), OutboundKind::HostBufferSetGrant);
            hostSet->slots.push_back(std::move(slot));
        }

        if (!exportOk) {
            newBackings.clear();
            (void)shared->broker.releaseBufferSet(created.setId, peerId, epoch);
            return sendBufferSetCreatedMessage(BufferSetCreatedMessage{
                req.requestId, 0U, static_cast<std::uint32_t>(GraphicsFrameError::Allocation),
                "Could not export descriptors for fixed buffer set."});
        }

        const PlaneBytes createdWire = encodeBufferSetCreated(
            BufferSetCreatedMessage{req.requestId, created.setId, 0U, {}});
        auto replyMsg = std::make_unique<PendingControlMessage>();
        replyMsg->payload.assign(reinterpret_cast<const std::uint8_t*>(detail::byteData(createdWire)),
            reinterpret_cast<const std::uint8_t*>(detail::byteData(createdWire)) + createdWire.size());
        PendingControlMessage* const replyPtr = replyMsg.get();

        std::size_t totalFixedSlots = created.grants.size();
        for (const auto& [existingId, existingSet] : bufferSets) {
            (void)existingId;
            totalFixedSlots += existingSet->slots.size();
        }
        ensurePublishScratchForSlots(std::max(grantPoolSize, totalFixedSlots));

        bool shouldWake = false;
        bool committed = false;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            std::lock_guard<std::mutex> msgLock(controlMessagesMutex);
            auto insertedMsg = pendingControlMessages.emplace(replyPtr, std::move(replyMsg));
            insertedMsg.first->second->link.bind(&outbox, replyPtr, OutboundKind::HostBufferSetCreated);

            OutboundBatch batch;
            std::vector<GraphicsAllocationId> insertedAllocs;
            insertedAllocs.reserve(newBackings.size());
            for (std::size_t i = 0; i < newBackings.size(); ++i) {
                const GraphicsAllocationId allocId = newBackings[i]->allocationId;
                InstalledBacking* const raw = newBackings[i].get();
                installed.emplace(allocId, std::move(newBackings[i]));
                insertedAllocs.push_back(allocId);
                ++raw->activeDependents;
                batch.push(raw->installLink);
                batch.push(hostSet->slots[i]->grantLink);
            }
            batch.push(insertedMsg.first->second->link);

            Outbox::CommitStatus status = Outbox::CommitStatus::Closed;
            {
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                status = outbox.commitLocked(batch, &shouldWake);
            }
            if (status == Outbox::CommitStatus::Committed) {
                committed = true;
                for (auto& slot : hostSet->slots) {
                    slot->grantSequence = ++grantsIssued;
                    fixedGrantsByLease.emplace(slot->leaseId, slot.get());
                }
                bufferSets.emplace(created.setId, std::move(hostSet));
            } else {
                pendingControlMessages.erase(insertedMsg.first);
                for (const GraphicsAllocationId allocId : insertedAllocs) {
                    const auto bIt = installed.find(allocId);
                    if (bIt != installed.end()) {
                        newBackings.push_back(std::move(bIt->second));
                        installed.erase(bIt);
                    }
                }
            }
        }
        newBackings.clear();
        outbox.wakeOutsideLock(shouldWake);
        if (!committed) {
            (void)shared->broker.releaseBufferSet(created.setId, peerId, epoch);
            return fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None,
                GE_PLANE_TEXT("Outbox closed while committing fixed buffer set."));
        }
        notifyMemoryChanged();
        return true;
    }

    bool handleReleaseBufferSet(PlaneBytesView payload)
    {
        ReleaseBufferSetMessage msg;
        if (!decodeReleaseBufferSet(payload, &msg)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed ReleaseBufferSet."));
        }
        auto it = bufferSets.find(msg.setId);
        if (it == bufferSets.end()) {
            return true;
        }
        std::unique_ptr<HostBufferSetRecord> releasedSet = std::move(it->second);
        bufferSets.erase(it);
        releasedSet->released = true;

        bool anyStarted = false;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            for (const auto& slot : releasedSet->slots) {
                if (slot->grantLink.state == OutboundState::Linked) {
                    (void)outbox.removeLinkedLocked(slot->grantLink);
                } else if (slot->grantLink.state == OutboundState::Started) {
                    anyStarted = true;
                }
                if (slot->active) {
                    const auto bIt = installed.find(slot->allocationId);
                    if (bIt != installed.end() && bIt->second->activeDependents > 0U) {
                        --bIt->second->activeDependents;
                    }
                    fixedGrantsByLease.erase(slot->leaseId);
                    slot->active = false;
                    slot->published = false;
                    slot->leaseId = 0U;
                }
            }
        }
        if (anyStarted) {
            drainingBufferSets.push_back(std::move(releasedSet));
        } else {
            releasedSet.reset();
        }
        (void)shared->broker.releaseBufferSet(msg.setId, peerId, epoch);
        notifyMemoryChanged();
        return true;
    }

    void notifyMemoryChanged()
    {
        if (!shared->stopping.load(std::memory_order_acquire) && shared->callbacks.onMemoryChanged) {
            shared->callbacks.onMemoryChanged(peerId, epoch);
        }
    }

    bool processPendingFixedRegrants()
    {
        std::vector<std::pair<GraphicsBufferSetId, std::uint32_t>> items;
        {
            std::lock_guard<std::mutex> lock(fixedRegrantMutex);
            items.swap(pendingFixedRegrants);
        }
        for (const auto& [setId, slotIndex] : items) {
            const auto setIt = bufferSets.find(setId);
            if (setIt == bufferSets.end() || setIt->second->released
                || slotIndex >= setIt->second->slots.size()) {
                continue;
            }
            FixedSlotGrant& slot = *setIt->second->slots[slotIndex];
            if (slot.active || !slot.grantLink.isIdle()) {
                continue;
            }
            auto regrant = shared->broker.regrantBufferSetSlot(setId, slotIndex, peerId, epoch);
            if (!regrant) {
                continue;
            }
            const GraphicsWriterGrant grant = regrant.value();
            bool shouldWake = false;
            Outbox::CommitStatus status = Outbox::CommitStatus::Closed;
            {
                std::lock_guard<std::mutex> instLock(installedMutex);
                const auto bIt = installed.find(grant.allocationId);
                if (bIt != installed.end()) {
                    slot.allocationId = grant.allocationId;
                    slot.leaseId = grant.leaseId;
                    slot.generation = grant.generation;
                    slot.mappedBytes = grant.mappedBytes;
                    slot.payloadOffset = grant.payloadOffset;
                    slot.payloadCapacity = grant.classBytes;
                    slot.alignment = grant.alignment;
                    slot.active = true;
                    slot.published = false;

                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    OutboundBatch batch;
                    batch.push(slot.grantLink);
                    status = outbox.commitLocked(batch, &shouldWake);
                    if (status == Outbox::CommitStatus::Committed) {
                        ++bIt->second->activeDependents;
                        slot.grantSequence = ++grantsIssued;
                        fixedGrantsByLease.emplace(slot.leaseId, &slot);
                    } else {
                        slot.active = false;
                        slot.leaseId = 0U;
                    }
                }
            }
            outbox.wakeOutsideLock(shouldWake);
            if (status != Outbox::CommitStatus::Committed) {
                (void)shared->broker.releaseLease(grant.leaseId, grant.generation, peerId, epoch);
                if (status == Outbox::CommitStatus::StateViolation) {
                    return protocolFail(GraphicsProtocolError::OutboundStateViolation,
                        GE_PLANE_TEXT("Outbound link state violation on fixed buffer regrant."));
                }
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] std::vector<GraphicsBufferSetSnapshot> bufferSetSnapshots() const
    {
        auto stats = shared->broker.bufferSetStats(peerId, epoch);
        std::vector<GraphicsBufferSetSnapshot> result;
        if (stats.empty()) return result;
        const auto arenaStats = shared->broker.globalArenaStats();
        std::uint64_t rev = 0U;
        {
            std::lock_guard<std::mutex> lock(classSnapshotMutex);
            rev = ++observationRevision;
        }
        result.reserve(stats.size());
        for (const auto& s : stats) {
            GraphicsBufferSetSnapshot snap;
            snap.peerId = peerId;
            snap.epoch = epoch;
            snap.setId = s.setId;
            snap.bytes = s.bytes;
            snap.alignment = s.alignment;
            snap.bufferCount = s.bufferCount;
            snap.allocatedBackings = s.allocatedBackings;
            snap.withProducer = s.withProducer;
            snap.withReaders = s.withReaders;
            snap.observationRevision = rev;
            if (arenaStats) {
                if (arenaStats->globalBudgetBytes != 0U) snap.globalMemoryBudgetBytes = arenaStats->globalBudgetBytes;
                snap.globalManagedBytes = arenaStats->managedBytes;
            }
            result.push_back(snap);
        }
        return result;
    }

    [[nodiscard]] GrantRecord* acquireGrantRecord() noexcept
    {
        if (grantFreeHead == nullptr) return nullptr;
        GrantRecord* const rec = grantFreeHead;
        grantFreeHead = rec->nextFree;
        rec->nextFree = nullptr;
        rec->active = true;
        rec->published = false;
        rec->grantSequence = 0;
        return rec;
    }

    void releaseGrantRecord(GrantRecord* const rec) noexcept
    {
        rec->active = false;
        rec->published = false;
        rec->allocationId = 0;
        rec->leaseId = 0;
        rec->generation = 0;
        rec->classState = nullptr;
        rec->grantSequence = 0;
        rec->nextFree = grantFreeHead;
        grantFreeHead = rec;
    }

    void syncHasUnusedGrants() noexcept
    {
        bool anyUnused = false;
        for (const auto& cls : classStates) {
            if (cls->outstanding > 0U) {
                anyUnused = true;
                break;
            }
        }
        hasUnusedGrants.store(anyUnused, std::memory_order_release);
    }

    void setClassStarved(ClassGrantState& cls, const bool value) noexcept
    {
        if (cls.starved == value) return;
        cls.starved = value;
        if (value) {
            if (starvedClassCount == 0U) {
                hasAnyStarved.store(true, std::memory_order_release);
                shared->starvedSessions.fetch_add(1U, std::memory_order_relaxed);
            }
            ++starvedClassCount;
        } else {
            if (starvedClassCount > 0U) {
                --starvedClassCount;
                if (starvedClassCount == 0U) {
                    hasAnyStarved.store(false, std::memory_order_release);
                    shared->starvedSessions.fetch_sub(1U, std::memory_order_relaxed);
                }
            }
        }
    }

    void setRetryEligible(ClassGrantState& cls, bool value) noexcept
    {
        cls.retryEligible = value;
        bool any = false;
        for (const auto& item : classStates) any = any || item->retryEligible;
        hasRetryEligible.store(any, std::memory_order_release);
    }

    [[nodiscard]] bool retryClasses()
    {
        if (shared->refreshPressureActive()) return true;
        const auto now = std::chrono::steady_clock::now();
        for (const auto& cls : classStates) {
            if (!cls->retryEligible || now < cls->retryNotBefore) continue;
            if (now - cls->lastDemand >= std::chrono::seconds(30) || cls->outstanding >= cls->target) {
                setRetryEligible(*cls, false);
                continue;
            }
            cls->observedCapacityRevision = shared->capacityRevision.load(std::memory_order_acquire);
            const auto before = grantsIssued;
            GraphicsLeaseError error = GraphicsLeaseError::Capacity;
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
            if (GraphicsFramePlaneTestProbe::retryProbeBytes.load() == cls->bytes) {
                const auto index = GraphicsFramePlaneTestProbe::retryAttemptCount.load();
                if (index < 8U) {
                    const auto sinceEpoch = std::chrono::steady_clock::now().time_since_epoch();
                    GraphicsFramePlaneTestProbe::retryAttemptNs[index].store(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(sinceEpoch).count());
                    GraphicsFramePlaneTestProbe::retryAttemptCount.store(index + 1U);
                }
            }
#endif
            if (!topUpClass(*cls, false, false, &error)) return false;
            if (grantsIssued != before) cls->allocationBackoff = std::chrono::milliseconds(0);
            if (cls->outstanding >= cls->target) {
                setRetryEligible(*cls, false);
            } else {
                if (error == GraphicsLeaseError::Allocation || error == GraphicsLeaseError::BackingStoreCapacity) {
                    cls->allocationBackoff = cls->allocationBackoff.count() == 0 ? std::chrono::milliseconds(250)
                        : std::min(cls->allocationBackoff * 2, std::chrono::milliseconds(1000));
                    cls->retryNotBefore = now + cls->allocationBackoff;
                } else {
                    cls->allocationBackoff = std::chrono::milliseconds(0);
                    cls->retryNotBefore = {};
                }
                if (shared->capacityRevision.load(std::memory_order_acquire) != cls->observedCapacityRevision)
                    topUpPending.store(true, std::memory_order_release);
            }
        }
        return true;
    }

    [[nodiscard]] bool preGrant()
    {
        for (const auto& cls : classStates) {
            if (!topUpClass(*cls, true, false)) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool topUpStarvedClasses()
    {
        for (const auto& cls : classStates) {
            if (cls->starved && !cls->retryEligible && !topUpClass(*cls, false, false)) {
                return false;
            }
        }
        return true;
    }

    /**
     * Sends Reclaim for unused grants. Fairness reclaim (a starved peer) asks for every
     * outstanding grant as before. Pressure reclaim (@p pressureBounded) asks, deterministically
     * in class order, only for enough credits to cover the live arena excess above the reclaim
     * target, and sends nothing when that excess is zero; grants at/below the target stay put.
     */
    [[nodiscard]] bool processReclaimPending(const bool pressureBounded)
    {
        std::size_t remaining = (std::numeric_limits<std::size_t>::max)();
        if (pressureBounded) {
            remaining = shared->broker.reclaimExcessBytes();
            if (remaining == 0U) {
                (void)shared->refreshPressureActive();
                return true;
            }
        }
        OutboundBatch batch;
        Outbox::CommitStatus status = Outbox::CommitStatus::Committed;
        bool shouldWake = false;
        {
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            for (const auto& cls : classStates) {
                if (cls->outstanding == 0U) continue;
                std::size_t wanted = cls->outstanding;
                if (pressureBounded) {
                    if (remaining == 0U) break;
                    if (cls->bytes > 0U) {
                        const std::size_t needed = remaining / cls->bytes + (remaining % cls->bytes > 0U ? 1U : 0U);
                        wanted = cls->outstanding < needed ? cls->outstanding : needed;
                        remaining = wanted >= needed ? 0U : remaining - wanted * cls->bytes;
                    }
                }
                if (wanted == 0U) continue;
                const auto count = static_cast<std::uint64_t>(wanted);
                if (cls->reclaimLink.isIdle()) {
                    cls->reclaimCount = count;
                    batch.push(cls->reclaimLink);
                } else if (cls->reclaimLink.state == OutboundState::Linked && count > cls->reclaimCount) {
                    cls->reclaimCount = count;
                }
            }
            if (!batch.empty()) {
                status = outbox.commitLocked(batch, &shouldWake);
            }
        }
        outbox.wakeOutsideLock(shouldWake);
        if (status == Outbox::CommitStatus::StateViolation) {
            return protocolFail(GraphicsProtocolError::OutboundStateViolation,
                GE_PLANE_TEXT("Outbound link state violation on reclaim."));
        }
        return true;
    }

    /**
     * Asks the peer to return the idle credits a lowered class holds above its target (outstanding minus target).
     * The request is derived from current state and clamped by what an earlier shrink already asked for, so repeating
     * it, or meeting a fairness Reclaim for the same class, never asks for the same credit twice. Credits the peer
     * cannot return (being written) are published later and retired when their last lease releases.
     */
    [[nodiscard]] bool reclaimShrinkExcess()
    {
        OutboundBatch batch;
        Outbox::CommitStatus status = Outbox::CommitStatus::Committed;
        bool shouldWake = false;
        {
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            for (const auto& cls : classStates) {
                const std::size_t excess = cls->outstanding > cls->target ? cls->outstanding - cls->target : 0U;
                const std::size_t requested = std::min(cls->shrinkReclaimRequested, excess);
                cls->shrinkReclaimRequested = requested;
                const std::size_t need = excess - requested;
                if (need == 0U) continue;
                if (cls->reclaimLink.isIdle()) {
                    cls->reclaimCount = need;
                    batch.push(cls->reclaimLink);
                } else if (cls->reclaimLink.state == OutboundState::Linked) {
                    if (need > cls->reclaimCount) {
                        cls->reclaimCount = need;
                    }
                } else {
                    shrinkReclaimDirty = true; // Started: its completion re-evaluates
                    continue;
                }
                cls->shrinkReclaimRequested = requested + need;
            }
            if (!batch.empty()) {
                status = outbox.commitLocked(batch, &shouldWake);
            }
        }
        outbox.wakeOutsideLock(shouldWake);
        if (status == Outbox::CommitStatus::StateViolation) {
            return protocolFail(GraphicsProtocolError::OutboundStateViolation,
                GE_PLANE_TEXT("Outbound link state violation on shrink reclaim."));
        }
        return status == Outbox::CommitStatus::Committed;
    }

    /**
     * Frees the idle backings of lowered classes that exceed their target. Under memory pressure it frees this
     * writer's idle backings only while the arena excess above the reclaim target remains (the broker bounds
     * it by bytes), without changing a target, so credits returned through Reclaim release their memory rather
     * than staying cached for a regrant. Once the charge reaches the target, pressure clears here so classes
     * refill up to it with Fixed semantics even while the sampled state stays Warning/Blocked. Runs on this
     * session's I/O thread only, so the freeing never lands on a frame-release thread; a backing that is still
     * in use is retired by a later call once its last lease released (any Idle transition wakes the I/O thread
     * while retireDebt is set). The first call after recovery recounts against the targets again.
     */
    void retireExcessBackings()
    {
        // Set before counting: an Idle transition that races the count still finds the debt flag and wakes this thread.
        retireDebt.store(true, std::memory_order_release);
        const bool allIdle = shared->pressureActive.load(std::memory_order_acquire);
        auto result = shared->broker.retireExcessBackings(peerId, epoch, allIdle);
        if (!result) {
            if (result.error() != GraphicsLeaseError::Allocation) {
                retireDebt.store(false, std::memory_order_release);
            }
            return;
        }
        const GraphicsClassRetireResult& retired = result.value();
        retireDebt.store(retired.pendingExcess > 0U, std::memory_order_release);
        statRetirePending.store(retired.pendingExcess, std::memory_order_relaxed);
        if (retired.retiredBackings > 0U) {
            statRetiredCredits.fetch_add(retired.retiredBackings, std::memory_order_relaxed);
            statRetiredBytes.fetch_add(retired.retiredBytes, std::memory_order_relaxed);
            // The budget grew: let starved sessions (this one included) top up.
            shared->onCapacityAvailable();
        }
        // Reaching the reclaim target settles pressure without a recovery sample.
        (void)shared->refreshPressureActive();
    }

    [[nodiscard]] std::uint64_t submitClassControl(const Span<const GraphicsClassControlOp> ops)
    {
        if (!canWrite || ops.empty()) return 0U;
        std::uint64_t revision = 0U;
        {
            std::lock_guard<std::mutex> lock(classControlMutex);
            if (ended.load(std::memory_order_acquire) || localClose.load(std::memory_order_acquire)
                || nextControlRevision == 0U || ops.size() > pendingClassOps.max_size() - pendingClassOps.size()) {
                return 0U;
            }
            try {
                pendingClassOps.reserve(pendingClassOps.size() + ops.size());
            } catch (const std::bad_alloc&) {
                return 0U;
            }
            revision = nextControlRevision++;
            for (const auto& op : ops) pendingClassOps.push_back(ClassOp{op, revision});
            classUpdatePending.store(true, std::memory_order_release);
        }
        channel->wakeDuplex();
        return revision;
    }

    [[nodiscard]] bool queuePositiveTargets(const Span<const GraphicsBackingClass> classes, const bool exact)
    {
        std::vector<GraphicsClassControlOp> ops;
        ops.reserve(classes.size());
        for (const auto& cls : classes) {
            if (cls.slotCount == 0U || cls.bytes == 0U || cls.alignment == 0U
                || (cls.alignment & (cls.alignment - 1U)) != 0U) return false;
            const auto duplicate = std::find_if(ops.begin(), ops.end(), [&](const auto& op) {
                return op.bytes == cls.bytes && op.alignment == cls.alignment;
            });
            if (duplicate != ops.end()) {
                duplicate->slotCount = std::max(duplicate->slotCount, cls.slotCount);
            } else {
                ops.push_back({cls.bytes, cls.alignment, exact ? GraphicsClassControlOp::Kind::SetTarget
                    : GraphicsClassControlOp::Kind::Raise, cls.slotCount, 0U});
            }
        }
        return submitClassControl(Span<const GraphicsClassControlOp>(ops.data(), ops.size())) != 0U;
    }

    void updateClassSnapshot(const ClassGrantState& cls)
    {
        std::lock_guard<std::mutex> lock(classSnapshotMutex);
        const auto it = std::find_if(classSnapshots.begin(), classSnapshots.end(), [&](const auto& snapshot) {
            return snapshot.bytes == cls.bytes && snapshot.alignment == cls.alignment;
        });
        auto& snapshot = it == classSnapshots.end() ? classSnapshots.emplace_back() : *it;
        snapshot.peerId = peerId;
        snapshot.epoch = epoch;
        snapshot.bytes = cls.bytes;
        snapshot.alignment = cls.alignment;
        snapshot.requestedSlots = cls.requestedAggregate;
        snapshot.appliedSlots = cls.requested;
        snapshot.effectiveSlots = cls.target;
        snapshot.active = cls.active;
        snapshot.controlRevision = cls.controlRevision;
    }

    [[nodiscard]] std::optional<GraphicsClassControlSnapshot> classSnapshot(
        const std::size_t bytes, const std::size_t alignment) const
    {
        std::lock_guard<std::mutex> lock(classSnapshotMutex);
        const auto it = std::find_if(classSnapshots.begin(), classSnapshots.end(), [&](const auto& snapshot) {
            return snapshot.bytes == bytes && snapshot.alignment == alignment;
        });
        if (it == classSnapshots.end() || observationRevision == (std::numeric_limits<std::uint64_t>::max)())
            return std::nullopt;
        auto snapshot = *it;
        snapshot.allocatedBackings = shared->broker.classBackingCount(peerId, epoch, bytes, alignment);
        if (const auto stats = shared->broker.globalArenaStats()) {
            // stats report the effective budget (the Adaptive floor while no valid sample
            // applies); like the evidence path, leave the field absent only for a zero
            // report instead of claiming a zero budget.
            if (stats->globalBudgetBytes != 0U)
                snapshot.globalMemoryBudgetBytes = stats->globalBudgetBytes;
            snapshot.globalManagedBytes = stats->managedBytes;
        }
        snapshot.observationRevision = ++observationRevision;
        return snapshot;
    }

    [[nodiscard]] bool refuseClass(
        const std::size_t bytes, const std::size_t alignment, const PlaneText& reason)
    {
        if (!canWrite || bytes == 0U || alignment == 0U
            || (alignment & (alignment - 1U)) != 0U || ended.load(std::memory_order_acquire)) {
            return false;
        }
        ClassRefusedMessage wireMsg;
        wireMsg.bytes = bytes;
        wireMsg.alignment = alignment;
        wireMsg.reason = detail::textToUtf8(reason);
        PlaneBytes wireBytes = encodeClassRefused(wireMsg);
        if ((wireBytes.size() == 0)) {
            return false;
        }

        auto msg = std::make_unique<PendingControlMessage>();
        msg->payload.assign(
            reinterpret_cast<const std::uint8_t*>(detail::byteData(wireBytes)),
            reinterpret_cast<const std::uint8_t*>(detail::byteData(wireBytes)) + wireBytes.size());
        PendingControlMessage* const msgPtr = msg.get();

        bool shouldWake = false;
        bool committed = false;
        {
            std::lock_guard<std::mutex> clsLock(classControlMutex);
            if (!ended.load(std::memory_order_acquire)) {
                const ShapeKey key{bytes, alignment};
                if (std::find(refusedShapes.begin(), refusedShapes.end(), key) == refusedShapes.end()) {
                    if (refusedShapes.size() >= kMaxBackingClasses) return false;
                    refusedShapes.push_back(key);
                }
                std::lock_guard<std::mutex> msgLock(controlMessagesMutex);
                auto inserted = pendingControlMessages.emplace(msgPtr, std::move(msg));
                if (inserted.second) {
                    inserted.first->second->link.bind(&outbox, msgPtr, OutboundKind::HostClassRefused);
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    OutboundBatch batch;
                    batch.push(inserted.first->second->link);
                    if (outbox.commitLocked(batch, &shouldWake) == Outbox::CommitStatus::Committed) {
                        committed = true;
                    } else {
                        pendingControlMessages.erase(inserted.first);
                    }
                }
            }
        }
        outbox.wakeOutsideLock(shouldWake);
        return committed;
    }

    [[nodiscard]] bool isRefusedShape(const ShapeKey key)
    {
        std::lock_guard<std::mutex> lock(classControlMutex);
        return std::find(refusedShapes.begin(), refusedShapes.end(), key) != refusedShapes.end();
    }

    [[nodiscard]] GraphicsFrameResourceObservation classResourceObservation(
        const GraphicsResourceTransition transition, const std::size_t bytes,
        const std::size_t alignment, const GraphicsResourceEvidence& evidence = {}) const
    {
        GraphicsFrameResourceObservation observation;
        observation.transition = transition;
        observation.evidence = evidence;
        observation.peerId = peerId;
        observation.epoch = epoch;
        observation.bytes = bytes;
        observation.alignment = alignment;
        if (const auto* cls = findExactClass(bytes, alignment)) {
            observation.appliedSlots = cls->requested;
            observation.effectiveSlots = cls->target;
        }
        return observation;
    }

    void reportResourceObservation(const GraphicsFrameResourceObservation& observation)
    {
        if (shared->callbacks.onResourceObservation) shared->callbacks.onResourceObservation(observation);
    }

    void reportClassControl(const GraphicsClassControlResult& result)
    {
        if (shared->callbacks.onClassControl) shared->callbacks.onClassControl(result);
        if (!shared->callbacks.onResourceObservation) return;
        GraphicsResourceEvidence evidence;
        if (result.reason == GraphicsClassControlReason::MetadataLimit) {
            evidence.cause = GraphicsResourceCause::MetadataExhaustion;
        } else if (result.reason == GraphicsClassControlReason::BrokerFailure) {
            evidence.component = GraphicsResourceComponent::Broker;
            evidence.cause = GraphicsResourceCause::InternalFailure;
        } else if (result.outcome == GraphicsClassControlOutcome::Closed && protocolError != GraphicsProtocolError::None) {
            evidence.cause = GraphicsResourceCause::InternalFailure;
        }
        auto observation = classResourceObservation(GraphicsResourceTransition::ClassControl,
            result.bytes, result.alignment, evidence);
        observation.controlRevision = result.controlRevision;
        observation.controlOutcome = result.outcome;
        observation.appliedSlots = result.appliedSlots;
        reportResourceObservation(observation);
    }

    void queueMaterializationObservation(const GraphicsFrameResourceObservation& observation)
    {
        const auto cause = static_cast<std::size_t>(observation.evidence.cause);
        {
            std::lock_guard<std::mutex> lock(materializationObservationMutex);
            materializationObservations[cause] = observation;
        }
        if (!materializationObservationPending.exchange(true, std::memory_order_acq_rel)) channel->wakeDuplex();
    }

    void deliverPendingResourceObservations()
    {
        if (!shared->callbacks.onResourceObservation) return;
        if (budgetObservationPending.exchange(false, std::memory_order_acq_rel)) {
            bool active;
            GraphicsResourceEvidence evidence;
            {
                std::lock_guard<std::mutex> lock(shared->budgetEventMutex);
                active = shared->pressureActive.load(std::memory_order_acquire);
                evidence = shared->lastBudgetEvent.evidence;
            }
            if (active != observedPressureActive || (active && evidence.cause != observedPressureCause)) {
                observedPressureActive = active;
                observedPressureCause = evidence.cause;
                for (const auto& cls : classStates) {
                    cls->lastRefillSuppressed.reset();
                    if (!cls->active) continue;
                    reportResourceObservation(classResourceObservation(active ? GraphicsResourceTransition::PressureEntered
                        : GraphicsResourceTransition::PressureExited, cls->bytes, cls->alignment, evidence));
                }
            }
        }
        if (materializationObservationPending.exchange(false, std::memory_order_acq_rel)) {
            decltype(materializationObservations) pending;
            {
                std::lock_guard<std::mutex> lock(materializationObservationMutex);
                pending.swap(materializationObservations);
            }
            for (const auto& observation : pending) {
                if (!observation) continue;
                const auto index = static_cast<std::size_t>(observation->evidence.cause);
                const auto now = std::chrono::steady_clock::now();
                if (now < nextMaterializationObservation[index]) continue;
                nextMaterializationObservation[index] = now + kResourceObservationInterval;
                reportResourceObservation(*observation);
            }
        }
    }

    [[nodiscard]] GraphicsClassControlResult classControlResult(const ClassOp& entry) const
    {
        const auto* cls = findExactClass(entry.op.bytes, entry.op.alignment);
        const std::size_t previous = cls ? cls->requested : 0U;
        return {peerId, epoch, entry.op.bytes, entry.op.alignment, entry.revision,
            entry.op.slotCount, previous, previous};
    }

    [[nodiscard]] bool applyRetireControl(const ClassOp& entry, ClassGrantState* const cls,
        GraphicsClassControlResult& result, bool& deferred)
    {
        using Outcome = GraphicsClassControlOutcome;
        using Reason = GraphicsClassControlReason;
        deferred = false;
        if (cls != nullptr && cls->retirePending) {
            try {
                cls->retireQueuedRevisions.push_back(entry.revision);
            } catch (const std::bad_alloc&) {
                result.outcome = Outcome::TransientFailure;
                result.reason = Reason::BrokerFailure;
                return true;
            }
            deferred = true;
            return true;
        }
        if (cls == nullptr) {
            result.outcome = Outcome::Retired;
            result.reason = Reason::None;
            return true;
        }
        if (cls->active) {
            result.outcome = Outcome::Invalid;
            result.reason = Reason::InvalidOperation;
            return true;
        }
        const auto inUse = [&] {
            result.outcome = Outcome::Stale;
            result.reason = Reason::InUse;
            return true;
        };
        if (cls->outstanding != 0U) return inUse();
        for (const GrantRecord* const rec : allGrantRecords) {
            if (!rec->active && !rec->published) continue;
            if (rec->classState == cls
                || (rec->classBytes == entry.op.bytes && rec->alignment == entry.op.alignment)) {
                return inUse();
            }
        }
        for (const ParkedDemand& parked : parkedDemands) {
            if (parked.bytes == entry.op.bytes && parked.alignment == entry.op.alignment) return inUse();
        }
        if (cls->declared) retireExcessBackings();
        if (shared->broker.classBackingCount(peerId, epoch, entry.op.bytes, entry.op.alignment) != 0U) {
            return inUse();
        }

        PendingControlMessage* update = nullptr;
        const auto discardUpdate = detail::ScopeExit([&] { if (update) discardUncommittedControlMessage(update); });
        try {
            update = prepareClassRetireMessage({entry.op.bytes, entry.op.alignment}, entry.revision);
            if (update == nullptr) return false;
        } catch (const std::bad_alloc&) {
            result.outcome = Outcome::TransientFailure;
            result.reason = Reason::BrokerFailure;
            return true;
        }
        bool wake = false;
        Outbox::CommitStatus status = Outbox::CommitStatus::Closed;
        {
            std::lock_guard<std::mutex> lock(outbox.mutex());
            OutboundBatch batch;
            batch.push(update->link);
            status = outbox.commitLocked(batch, &wake);
        }
        if (status != Outbox::CommitStatus::Committed) return false;
        update = nullptr;
        outbox.wakeOutsideLock(wake);
        cls->retirePending = true;
        cls->retireSuperseded = false;
        cls->retireRevision = entry.revision;
        cls->retireQueuedRevisions.clear();
        deferred = true;
        return true;
    }

    [[nodiscard]] bool applyClassControl(const ClassOp& entry, GraphicsClassControlResult& result,
        const std::size_t demandBytes, const std::size_t demandAlignment, const std::uint64_t demandSequence,
        bool& deferred)
    {
        using Kind = GraphicsClassControlOp::Kind;
        using Outcome = GraphicsClassControlOutcome;
        using Reason = GraphicsClassControlReason;
        const auto& op = entry.op;
        const ShapeKey key{op.bytes, op.alignment};
        const bool deactivate = op.kind == Kind::Deactivate;
        const bool retire = op.kind == Kind::Retire;
        deferred = false;
        const auto resolve = [&](const Outcome outcome, const Reason reason) {
            result.outcome = outcome;
            result.reason = reason;
            return outcome != Outcome::Closed;
        };
        if (localClose.load(std::memory_order_acquire) || channel->isClosed()
            || shared->stopping.load(std::memory_order_acquire)) return false;
        if (op.bytes == 0U || op.alignment == 0U || (op.alignment & (op.alignment - 1U)) != 0U
            || (op.kind != Kind::SetTarget && op.kind != Kind::Raise && !deactivate && !retire)
            || ((deactivate || retire) ? op.slotCount != 0U : op.slotCount == 0U)) {
            return resolve(Outcome::Invalid, Reason::InvalidOperation);
        }

        ClassGrantState* cls = findExactClass(op.bytes, op.alignment);
        if (retire) return applyRetireControl(entry, cls, result, deferred);
        if (deactivate && !cls && undeclaredClassFences == kMaxBackingClasses)
            return resolve(Outcome::Partial, Reason::MetadataLimit);
        if (!deactivate) {
            if (cls && !cls->active
                && (op.kind != Kind::SetTarget || entry.revision <= cls->controlRevision
                    || op.demandCutoff < cls->demandCutoff))
                return resolve(Outcome::Stale, Reason::Inactive);
            const auto feasibility = shared->broker.classFeasibility(peerId, epoch, op.bytes, op.alignment);
            if (feasibility == GraphicsClassFeasibility::Disconnected) return false;
            if (feasibility == GraphicsClassFeasibility::Unsupported) {
                if ((!cls || cls->active) && !isRefusedShape(key)) {
                    (void)refuseClass(op.bytes, op.alignment,
                        GE_PLANE_TEXT("The class exceeds the producer cap or the platform mapping bound."));
                }
                return resolve(Outcome::Unsupported, Reason::StructuralLimit);
            }
            if (isRefusedShape(key)) return resolve(Outcome::Invalid, Reason::Refused);
        }

        const auto rememberRequest = [&](ClassGrantState& state) {
            state.requestedAggregate = op.slotCount;
            state.controlRevision = entry.revision;
            if (state.retirePending) state.retireSuperseded = true;
            updateClassSnapshot(state);
        };
        const std::size_t previous = result.previousAppliedSlots;
        const std::size_t wanted = op.kind == Kind::Raise ? std::max(previous, op.slotCount) : op.slotCount;
        std::size_t admitted = 0U;
        if (!deactivate) {
            std::lock_guard<std::mutex> lock(classControlMutex);
            const auto declared = std::find_if(declaredClasses.begin(), declaredClasses.end(),
                [&](const auto& item) { return item.key == key; });
            if (declared == declaredClasses.end() && declaredClasses.size() == kMaxBackingClasses) {
                // Declaration limit: fall through to the admitted==0 Partial below so the
                // request is remembered in the snapshot exactly like that path.
                admitted = 0U;
            } else {
                const std::size_t existing = declared == declaredClasses.end() ? 0U : declared->slotCount;
                admitted = std::min(wanted, existing + (kMaxWriterSlots - declaredSlotTotal));
            }
        }
        if (!deactivate && admitted == 0U) {
            if (cls) rememberRequest(*cls);
            return resolve(Outcome::Partial, Reason::MetadataLimit);
        }

        const std::size_t oldTarget = cls ? cls->target : 0U;
        std::size_t target = admitted;
        std::size_t grown = 0U;
        if (!deactivate && cls && cls->active && admitted <= oldTarget) {
            const bool recentDemand = std::chrono::steady_clock::now() - cls->lastDemand < shrinkIdleDelay();
            grown = recentDemand ? std::min(cls->grown, oldTarget - admitted) : 0U;
            target = op.kind == Kind::Raise ? oldTarget : admitted + grown;
        }

        std::unique_ptr<ClassGrantState> newClass;
        PendingControlMessage* update = nullptr;
        const auto discardUpdate = detail::ScopeExit([&] { if (update) discardUncommittedControlMessage(update); });
        try {
            if (!cls) {
                // Reserve all records before touching the broker. Their sizes only grow on successful controls.
                if (classStates.size() == classStates.capacity()) {
                    const auto capacity = std::min(2U * kMaxBackingClasses, classStates.size() * 2U + 1U);
                    {
                        std::lock_guard<std::mutex> lock(classSnapshotMutex);
                        classSnapshots.reserve(capacity);
                    }
                    classStates.reserve(capacity);
                }
                newClass = std::make_unique<ClassGrantState>();
                newClass->bytes = op.bytes;
                newClass->alignment = op.alignment;
                newClass->reclaimLink.bind(&outbox, newClass.get(), OutboundKind::HostReclaim);
            }
            if (!deactivate) {
                {
                    std::lock_guard<std::mutex> lock(classControlMutex);
                    if (declaredClasses.size() == declaredClasses.capacity() && (!cls || !cls->declared)) {
                        declaredClasses.reserve(std::min(kMaxBackingClasses, declaredClasses.size() * 2U + 1U));
                    }
                }
                update = prepareClassUpdateMessage({op.bytes, op.alignment, target});
                if (!update) return false;
            }
            if (!deactivate || (cls && cls->declared)) {
                const auto adjusted = shared->broker.setClassTargets(peerId, epoch, {{op.bytes, op.alignment, target}});
                if (!adjusted) {
                    if (adjusted.error() == GraphicsLeaseError::Allocation) {
                        if (cls) rememberRequest(*cls);
                        return resolve(Outcome::TransientFailure, Reason::BrokerFailure);
                    }
                    return false;
                }
            }
        } catch (const std::bad_alloc&) {
            if (cls) rememberRequest(*cls);
            return resolve(Outcome::TransientFailure, Reason::BrokerFailure);
        }

        if (update) {
            bool wake = false;
            Outbox::CommitStatus status;
            {
                std::lock_guard<std::mutex> lock(outbox.mutex());
                OutboundBatch batch;
                batch.push(update->link);
                status = outbox.commitLocked(batch, &wake);
            }
            if (status != Outbox::CommitStatus::Committed) return false;
            update = nullptr; // The outbox owns the committed link.
            outbox.wakeOutsideLock(wake);
        }

        if (!deactivate) {
            std::lock_guard<std::mutex> lock(classControlMutex);
            (void)admitDeclaredSlotsLocked(key, admitted);
            if (cls && !cls->declared) {
                cls->declared = true;
                --undeclaredClassFences;
            }
        }
        if (newClass) {
            newClass->declared = !deactivate;
            if (deactivate) ++undeclaredClassFences;
            cls = newClass.get();
            classStates.push_back(std::move(newClass));
            std::sort(classStates.begin(), classStates.end(), [](const auto& a, const auto& b) {
                return a->bytes != b->bytes ? a->bytes < b->bytes : a->alignment < b->alignment;
            });
        }
        const std::size_t previousRequested = cls->requested;
        const std::size_t previousGrown = cls->grown;
        const bool previousActive = cls->active;
        const std::uint64_t previousCutoff = cls->demandCutoff;
        cls->requested = admitted;
        cls->target = target;
        cls->grown = grown;
        cls->active = !deactivate;
        cls->demandCutoff = std::max(cls->demandCutoff, op.demandCutoff);
        if (deactivate) {
            cls->demandCutoff = std::max(cls->demandCutoff, lastDemandSequence);
            setClassStarved(*cls, false);
            setRetryEligible(*cls, false);
            cls->retryNotBefore = {};
            cls->allocationBackoff = {};
            cls->lastDemand = {};
            cls->observedCapacityRevision = 0U;
            cls->publishTopUpPending = false;
            cls->warmUpPending = false;
            cls->nextRefillObservation = {};
            cls->lastRefillSuppressed.reset();
        } else if (target > oldTarget) {
            cls->shrinkReclaimRequested = 0U;
        } else if (target <= cls->outstanding) {
            setRetryEligible(*cls, false);
        }
        rememberRequest(*cls);
        result.appliedSlots = admitted;
        // A failure below ends the session, but the operation must still report (and snapshot)
        // the previously applied value, never the new one it failed to commit coherently. The
        // remembered request (requestedAggregate/controlRevision) stays, as on the broker
        // TransientFailure path above.
        const auto rollbackApplied = [&] {
            cls->requested = previousRequested;
            cls->target = oldTarget;
            cls->grown = previousGrown;
            cls->active = previousActive;
            cls->demandCutoff = previousCutoff;
            result.appliedSlots = previous;
            updateClassSnapshot(*cls);
        };

        if (target < oldTarget && !reclaimShrinkExcess()) {
            rollbackApplied();
            return resolve(Outcome::Closed, Reason::EpochClosed);
        }
        if (target < oldTarget || retireDebt.load(std::memory_order_acquire)) retireExcessBackings();
        const bool demandWillTopUp = op.bytes == demandBytes && op.alignment == demandAlignment
            && demandSequence > cls->demandCutoff;
        if (!deactivate && target > oldTarget && !demandWillTopUp && !topUpClass(*cls, true, false)) {
            rollbackApplied();
            return resolve(Outcome::Closed, Reason::EpochClosed);
        }
        if (channel->isClosed()) {
            rollbackApplied();
            return resolve(Outcome::Closed, Reason::EpochClosed);
        }
        if (deactivate) return resolve(Outcome::Deactivated, Reason::None);
        if (admitted < wanted) return resolve(Outcome::Partial, Reason::MetadataLimit);
        return resolve(Outcome::Applied, Reason::None);
    }

    [[nodiscard]] bool processPendingClassUpdates(const std::size_t demandBytes = 0U,
        const std::size_t demandAlignment = 0U, const std::uint64_t demandSequence = 0U)
    {
        std::vector<ClassOp> ops;
        {
            std::lock_guard<std::mutex> lock(classControlMutex);
            ops.swap(pendingClassOps);
        }
        bool running = true;
        for (const auto& entry : ops) {
            auto result = classControlResult(entry);
            std::size_t turnBytes = demandBytes;
            std::size_t turnAlignment = demandAlignment;
            std::uint64_t turnSequence = demandSequence;
            bool deferred = false;
            for (auto& parked : parkedDemands) {
                if (parked.bytes != entry.op.bytes || parked.alignment != entry.op.alignment) continue;
                // The parked demand's own turn tops the class up, exactly as a demand that found it declared; the loop
                // answers it right after this turn.
                turnBytes = parked.bytes;
                turnAlignment = parked.alignment;
                turnSequence = parked.sequence;
                parked.deadline = {};
                break;
            }
            if (running && !applyClassControl(entry, result, turnBytes, turnAlignment, turnSequence, deferred)) {
                const auto reason = channel->isClosed() || shared->stopping.load(std::memory_order_acquire)
                    ? closedReason() : GraphicsSessionEndReason::ChannelError;
                running = fail(reason, GraphicsProtocolError::None,
                    GE_PLANE_TEXT("The class control could not commit coherently."));
                requestClose();
            }
            if (!deferred) reportClassControl(result);
        }
        return running;
    }

    /**
     * Answers each parked demand whose shape a class control has reached or whose deadline elapsed, through the same
     * demand turn and observation as an immediate answer. False ends the session.
     */
    [[nodiscard]] bool resolveParkedDemands()
    {
        const auto now = std::chrono::steady_clock::now();
        for (std::size_t index = 0; index < parkedDemands.size();) {
            const ParkedDemand parked = parkedDemands[index];
            if (parked.deadline != std::chrono::steady_clock::time_point{} && now < parked.deadline) {
                ++index;
                continue;
            }
            parkedDemands.erase(parkedDemands.begin() + static_cast<std::ptrdiff_t>(index));
            if (!answerDemand(parked.bytes, parked.alignment, parked.sequence)) return false;
        }
        return true;
    }

    /** Runs one demand turn and sends its result and resource observation. False ends the session. */
    [[nodiscard]] bool answerDemand(const std::size_t bytes, const std::size_t alignment, const std::uint64_t sequence)
    {
        GraphicsResourceEvidence evidence;
        const auto outcome = runDemandTurn(bytes, alignment, sequence, evidence);
        const bool sent = outcome != ClassDemandOutcome::Closed
            && sendDemandResult(ClassDemandResultMessage{bytes, alignment, sequence, outcome});
        if (shared->callbacks.onResourceObservation) {
            if (!sent) {
                const bool protocolFailure = protocolError != GraphicsProtocolError::None || outbox.hasStateViolation();
                evidence = {GraphicsResourceComponent::Host,
                    protocolFailure ? GraphicsResourceCause::InternalFailure : GraphicsResourceCause::Unknown};
            }
            auto observation = classResourceObservation(GraphicsResourceTransition::DemandResult, bytes, alignment, evidence);
            observation.demandSequence = sequence;
            observation.demandOutcome = sent ? outcome : ClassDemandOutcome::Closed;
            reportResourceObservation(observation);
        }
        if (outcome == ClassDemandOutcome::Closed)
            return fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None,
                GE_PLANE_TEXT("Class demand lost the writer epoch."));
        return sent;
    }

    std::uint64_t lastDemandSequence = 0;

    [[nodiscard]] static std::chrono::milliseconds shrinkIdleDelay() noexcept
    {
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        return std::chrono::milliseconds(GraphicsFramePlaneTestProbe::shrinkIdleMilliseconds.load());
#else
        return std::chrono::seconds(30);
#endif
    }

    [[nodiscard]] bool shrinkIdleClasses()
    {
        const auto now = std::chrono::steady_clock::now();
        const auto delay = shared->pressureActive.load(std::memory_order_acquire)
            ? std::chrono::milliseconds(1000) : shrinkIdleDelay();
        bool lowered = false;
        for (const auto& cls : classStates) {
            if (cls->target <= cls->requested || now - cls->lastDemand < delay) continue;
            const GraphicsBackingClass effective{cls->bytes, cls->alignment, cls->requested};
            if (!shared->broker.setClassTargets(peerId, epoch, {effective})) return false;
            cls->target = cls->requested;
            cls->grown = 0U;
            updateClassSnapshot(*cls);
            if (cls->target <= cls->outstanding) setRetryEligible(*cls, false);
            lowered = true;
        }
        if (!lowered) return true;
        if (!reclaimShrinkExcess()) return false;
        retireExcessBackings();
        return true;
    }

    /** Encodes a ClassUpdate for one class's current target and registers it as a pending, not yet committed, message. */
    [[nodiscard]] PendingControlMessage* prepareClassUpdateMessage(const GraphicsBackingClass& cls)
    {
        ClassUpdateMessage wireMsg;
        wireMsg.classes.push_back(cls);
        const PlaneBytes wireBytes = encodeClassUpdate(wireMsg);
        if ((wireBytes.size() == 0)) return nullptr;
        auto msg = std::make_unique<PendingControlMessage>();
        msg->payload.assign(reinterpret_cast<const std::uint8_t*>(detail::byteData(wireBytes)),
            reinterpret_cast<const std::uint8_t*>(detail::byteData(wireBytes)) + wireBytes.size());
        PendingControlMessage* const ptr = msg.get();
        std::lock_guard<std::mutex> msgLock(controlMessagesMutex);
        auto inserted = pendingControlMessages.emplace(ptr, std::move(msg));
        if (!inserted.second) return nullptr;
        inserted.first->second->link.bind(&outbox, ptr, OutboundKind::HostClassUpdate);
        return ptr;
    }

    /** Encodes a ClassRetire and registers it as a pending, not yet committed, message. */
    [[nodiscard]] PendingControlMessage* prepareClassRetireMessage(const ShapeKey key, const std::uint64_t revision)
    {
        ClassRetireMessage wireMsg;
        wireMsg.bytes = static_cast<std::uint64_t>(key.bytes);
        wireMsg.alignment = static_cast<std::uint64_t>(key.alignment);
        wireMsg.revision = revision;
        const PlaneBytes wireBytes = encodeClassRetire(wireMsg);
        if (wireBytes.empty()) return nullptr;
        auto msg = std::make_unique<PendingControlMessage>();
        msg->payload.assign(reinterpret_cast<const std::uint8_t*>(detail::byteData(wireBytes)),
            reinterpret_cast<const std::uint8_t*>(detail::byteData(wireBytes)) + wireBytes.size());
        PendingControlMessage* const ptr = msg.get();
        std::lock_guard<std::mutex> msgLock(controlMessagesMutex);
        auto inserted = pendingControlMessages.emplace(ptr, std::move(msg));
        if (!inserted.second) return nullptr;
        inserted.first->second->link.bind(&outbox, ptr, OutboundKind::HostClassRetire);
        return ptr;
    }

    /** Frees a message prepared by prepareClassUpdateMessage() whose link never committed. */
    void discardUncommittedControlMessage(PendingControlMessage* const msg) noexcept
    {
        std::unique_ptr<PendingControlMessage> dropped;
        {
            std::lock_guard<std::mutex> msgLock(controlMessagesMutex);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            if (!msg->link.isIdle()) return; // Committed: completion frees it.
            const auto it = pendingControlMessages.find(msg);
            if (it == pendingControlMessages.end()) return;
            dropped = std::move(it->second);
            pendingControlMessages.erase(it);
        }
    }

    /**
     * Admits @p wanted writer slots for one shape against the epoch's declared metadata bounds (classControlMutex held).
     * Returns the slot count to use: @p wanted when it fits, a smaller count when the aggregate bound clamps a raise, and
     * 0 when a new shape would exceed kMaxBackingClasses or no slot is left for it. A lower request never shrinks the
     * declared high-water.
     */
    [[nodiscard]] std::size_t admitDeclaredSlotsLocked(const ShapeKey key, const std::size_t wanted) noexcept
    {
        for (DeclaredClass& declared : declaredClasses) {
            if (!(declared.key == key)) continue;
            if (wanted <= declared.slotCount) return wanted;
            const std::size_t extra = std::min(wanted - declared.slotCount, kMaxWriterSlots - declaredSlotTotal);
            declared.slotCount += extra;
            declaredSlotTotal += extra;
            return declared.slotCount;
        }
        if (declaredClasses.size() >= kMaxBackingClasses) return 0U;
        const std::size_t admitted = std::min(wanted, kMaxWriterSlots - declaredSlotTotal);
        if (admitted == 0U) return 0U;
        declaredClasses.push_back(DeclaredClass{key, admitted});
        declaredSlotTotal += admitted;
        return admitted;
    }

    /**
     * Admits raising the class's effective target by @p n within the declared metadata bounds and records the raised
     * high-water; returns false, leaving the bounds unchanged, when the raise would exceed them.
     */
    [[nodiscard]] bool canGrowClassSlots(const ClassGrantState& cls, const std::size_t n)
    {
        std::lock_guard<std::mutex> clsLock(classControlMutex);
        if (n > kMaxWriterSlots - cls.target) return false;
        const ShapeKey key{cls.bytes, cls.alignment};
        const std::size_t wanted = cls.target + n;
        std::size_t declaredSlots = 0U;
        bool known = false;
        for (const DeclaredClass& declared : declaredClasses) {
            if (declared.key == key) {
                declaredSlots = declared.slotCount;
                known = true;
                break;
            }
        }
        if (!known && declaredClasses.size() >= kMaxBackingClasses) return false;
        if (wanted > declaredSlots && wanted - declaredSlots > kMaxWriterSlots - declaredSlotTotal) return false;
        return admitDeclaredSlotsLocked(key, wanted) == wanted;
    }

    /** Discovery requires room for both the shape and its minimum baseline. */
    [[nodiscard]] bool discoveryCanDeclare(const ShapeKey key)
    {
        std::lock_guard<std::mutex> lock(classControlMutex);
        for (const auto& declared : declaredClasses) {
            if (declared.key == key && declared.slotCount != 0U) return true;
        }
        return declaredClasses.size() < kMaxBackingClasses && declaredSlotTotal < kMaxWriterSlots;
    }

    [[nodiscard]] bool demandFenced(
        const std::size_t bytes, const std::size_t alignment, const std::uint64_t sequence) const noexcept
    {
        const auto* cls = findExactClass(bytes, alignment);
        return cls && (!cls->active || sequence <= cls->demandCutoff);
    }

    /** Runs one demand turn after checking the current class admission state. */
    ClassDemandOutcome runDemandTurn(const std::size_t bytes, const std::size_t alignment, const std::uint64_t sequence,
        GraphicsResourceEvidence& evidence)
    {
        if (demandFenced(bytes, alignment, sequence)) return ClassDemandOutcome::Capacity;
        if (isRefusedShape({bytes, alignment})) return ClassDemandOutcome::Unsupported;
        if (ended.load(std::memory_order_acquire) || shared->stopping.load(std::memory_order_acquire))
            return ClassDemandOutcome::Closed;
        ClassGrantState* const cls = findExactClass(bytes, alignment);
        const auto metadataLimit = [&] {
            evidence = {GraphicsResourceComponent::Host, GraphicsResourceCause::MetadataExhaustion};
            return ClassDemandOutcome::MetadataLimit;
        };
        if (!cls) return discoveryCanDeclare({bytes, alignment}) ? ClassDemandOutcome::Capacity : metadataLimit();
        const auto now = std::chrono::steady_clock::now();
        cls->lastDemand = now;
        cls->observedCapacityRevision = shared->capacityRevision.load(std::memory_order_acquire);
        const auto previousTarget = cls->target;
        const bool growing = shared->broker.writerClassSlotsFull(peerId, epoch, bytes, alignment);
        // Retained published backings can occupy more broker slots than the (possibly just
        // shrunk) target: raising the target by one from the baseline would still leave every
        // slot occupied, the top-up would grant nothing, and the growth would be rolled back
        // as a no-growth result on every later demand. Grow instead to one slot above the
        // current occupancy, so the demand can actually be granted one usable backing.
        const std::size_t growthSlots = growing
            ? std::max(previousTarget, shared->broker.writerClassInFlightSlots(peerId, epoch, bytes, alignment)) + 1U
                - previousTarget
            : 0U;
        if (growing) {
            if (!canGrowClassSlots(*cls, growthSlots)) return metadataLimit();
            cls->target += growthSlots;
            const GraphicsBackingClass effective{cls->bytes, cls->alignment, cls->target};
            const auto adjusted = shared->broker.setClassTargets(peerId, epoch, {effective});
            if (!adjusted) {
                cls->target = previousTarget;
                const GraphicsLeaseError adjustError = adjusted.error();
                if (adjustError == GraphicsLeaseError::Disconnected || adjustError == GraphicsLeaseError::WrongEpoch
                    || adjustError == GraphicsLeaseError::WrongPeer) {
                    return ClassDemandOutcome::Closed;
                }
                evidence = {GraphicsResourceComponent::Broker, GraphicsResourceCause::InternalFailure};
                setRetryEligible(*cls, true);
                return ClassDemandOutcome::Capacity;
            }
        }
        GraphicsLeaseError error = GraphicsLeaseError::Capacity;
        const auto before = grantsIssued;
        // A growth grant needs the peer's wallet slot bound raised first: its ClassUpdate rides the grant's batch.
        PendingControlMessage* growthUpdate = growing ? prepareClassUpdateMessage({cls->bytes, cls->alignment, cls->target}) : nullptr;
        if (growing && growthUpdate == nullptr) {
            cls->target = previousTarget;
            const GraphicsBackingClass restored{cls->bytes, cls->alignment, previousTarget};
            if (!shared->broker.setClassTargets(peerId, epoch, {restored})) return ClassDemandOutcome::Closed;
            evidence.cause = GraphicsResourceCause::InternalFailure;
            return ClassDemandOutcome::MetadataLimit;
        }
        // fromPreGrant marks a class with no credit as starved, so budget-full Capacity still raises a fairness Reclaim.
        const bool toppedUp = topUpClass(*cls, true, false, &error, true,
            growthUpdate ? &growthUpdate->link : nullptr, &evidence);
        if (growthUpdate != nullptr) discardUncommittedControlMessage(growthUpdate);
        if (!toppedUp) {
            if (protocolError != GraphicsProtocolError::None)
                evidence = {GraphicsResourceComponent::Host, GraphicsResourceCause::InternalFailure};
            return ClassDemandOutcome::Closed;
        }
        if (grantsIssued != before) {
            evidence = {};
            if (growing) {
                cls->grown += growthSlots;
                updateClassSnapshot(*cls);
            }
            cls->allocationBackoff = std::chrono::milliseconds(0);
            setRetryEligible(*cls, cls->outstanding < cls->target);
            if (cls->retryEligible && (error == GraphicsLeaseError::Allocation
                    || error == GraphicsLeaseError::BackingStoreCapacity)) {
                cls->allocationBackoff = std::chrono::milliseconds(250);
                cls->retryNotBefore = now + cls->allocationBackoff;
            }
            return ClassDemandOutcome::GrantScheduled;
        }
        if (growing) {
            cls->target = previousTarget;
            const GraphicsBackingClass effective{cls->bytes, cls->alignment, previousTarget};
            if (!shared->broker.setClassTargets(peerId, epoch, {effective})) return ClassDemandOutcome::Closed;
        }
        if (shared->broker.classFeasibility(peerId, epoch, bytes, alignment) == GraphicsClassFeasibility::Unsupported)
            return ClassDemandOutcome::Unsupported;
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        if (GraphicsFramePlaneTestProbe::retryRegistrationGate.load()) {
            GraphicsFramePlaneTestProbe::retryRegistrationEntered.store(true);
            while (GraphicsFramePlaneTestProbe::retryRegistrationGate.load()) std::this_thread::yield();
        }
#endif
        setRetryEligible(*cls, true);
        if (error == GraphicsLeaseError::Allocation || error == GraphicsLeaseError::BackingStoreCapacity) {
            cls->allocationBackoff = cls->allocationBackoff.count() == 0 ? std::chrono::milliseconds(250)
                : std::min(cls->allocationBackoff * 2, std::chrono::milliseconds(1000));
            cls->retryNotBefore = now + cls->allocationBackoff;
        } else {
            cls->retryNotBefore = {};
        }
        if (shared->capacityRevision.load(std::memory_order_acquire) != cls->observedCapacityRevision) {
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
            GraphicsFramePlaneTestProbe::retryRevisionRechecks.fetch_add(1U);
#endif
            topUpPending.store(true, std::memory_order_release);
        }
        return error == GraphicsLeaseError::Allocation ? ClassDemandOutcome::PlatformAllocation : ClassDemandOutcome::Capacity;
    }

    bool sendDemandResult(const ClassDemandResultMessage& result)
    {
        const PlaneBytes wire = encodeClassDemandResult(result);
        auto msg = std::make_unique<PendingControlMessage>();
        msg->payload.assign(reinterpret_cast<const std::uint8_t*>(detail::byteData(wire)),
            reinterpret_cast<const std::uint8_t*>(detail::byteData(wire)) + wire.size());
        PendingControlMessage* const ptr = msg.get();
        bool wake = false;
        bool committed = false;
        {
            std::lock_guard<std::mutex> lock(controlMessagesMutex);
            auto inserted = pendingControlMessages.emplace(ptr, std::move(msg));
            inserted.first->second->link.bind(&outbox, ptr, OutboundKind::HostClassDemandResult);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            OutboundBatch batch;
            batch.push(inserted.first->second->link);
            // Outbox appends commits FIFO: Install/Grant from this turn precede its result, so Peer deposits first.
            committed = outbox.commitLocked(batch, &wake) == Outbox::CommitStatus::Committed;
            if (!committed) pendingControlMessages.erase(inserted.first);
        }
        outbox.wakeOutsideLock(wake);
        return committed;
    }

    void reportRetireResult(const std::size_t bytes, const std::size_t alignment,
        const std::uint64_t revision, const GraphicsClassControlOutcome outcome,
        const GraphicsClassControlReason reason)
    {
        GraphicsClassControlResult result;
        result.peerId = peerId;
        result.epoch = epoch;
        result.bytes = bytes;
        result.alignment = alignment;
        result.controlRevision = revision;
        result.requestedSlots = 0U;
        result.previousAppliedSlots = 0U;
        result.appliedSlots = 0U;
        result.outcome = outcome;
        result.reason = reason;
        reportClassControl(result);
    }

    bool handleClassRetired(PlaneBytesView payload)
    {
        using Outcome = GraphicsClassControlOutcome;
        using Reason = GraphicsClassControlReason;
        ClassRetiredMessage retired;
        if (!decodeClassRetired(payload, &retired) || !fitsSize(retired.bytes) || !fitsSize(retired.alignment)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed ClassRetired."));
        }
        const auto bytes = static_cast<std::size_t>(retired.bytes);
        const auto alignment = static_cast<std::size_t>(retired.alignment);
        ClassGrantState* const cls = findExactClass(bytes, alignment);
        if (cls == nullptr || !cls->retirePending || cls->retireRevision != retired.revision) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Unexpected ClassRetired."));
        }
        const std::uint64_t primaryRevision = cls->retireRevision;
        const bool superseded = cls->retireSuperseded;
        std::vector<std::uint64_t> duplicates = std::move(cls->retireQueuedRevisions);
        cls->retireQueuedRevisions.clear();
        cls->retirePending = false;
        cls->retireSuperseded = false;
        cls->retireRevision = 0U;
        const auto reportAll = [&](const Outcome outcome, const Reason reason) {
            reportRetireResult(bytes, alignment, primaryRevision, outcome, reason);
            for (const std::uint64_t revision : duplicates) {
                reportRetireResult(bytes, alignment, revision, outcome, reason);
            }
        };
        if (cls->active || superseded) {
            reportAll(Outcome::Stale, Reason::InUse);
            return true;
        }
        if (!retired.forgotten) {
            reportAll(Outcome::Stale, Reason::InUse);
            return true;
        }
        const auto forgotten = shared->broker.forgetClass(peerId, epoch, bytes, alignment);
        if (!forgotten) {
            if (forgotten.error() == GraphicsLeaseError::OutstandingHolders
                || forgotten.error() == GraphicsLeaseError::InvalidState) {
                reportAll(Outcome::Stale, Reason::InUse);
            } else {
                reportAll(Outcome::TransientFailure, Reason::BrokerFailure);
            }
            return true;
        }
        std::unique_ptr<ClassGrantState> erased;
        for (auto it = classStates.begin(); it != classStates.end(); ++it) {
            if (it->get() == cls) {
                erased = std::move(*it);
                classStates.erase(it);
                break;
            }
        }
        for (GrantRecord* const rec : allGrantRecords) {
            if (rec->classState == cls) rec->classState = nullptr;
        }
        {
            std::lock_guard<std::mutex> lock(classControlMutex);
            const auto declared = std::find_if(declaredClasses.begin(), declaredClasses.end(),
                [&](const DeclaredClass& item) { return item.key == ShapeKey{bytes, alignment}; });
            if (declared != declaredClasses.end()) {
                declaredSlotTotal = declared->slotCount <= declaredSlotTotal
                    ? declaredSlotTotal - declared->slotCount : 0U;
                declaredClasses.erase(declared);
            }
            if (!cls->declared && undeclaredClassFences > 0U) --undeclaredClassFences;
        }
        {
            std::lock_guard<std::mutex> lock(classSnapshotMutex);
            classSnapshots.erase(std::remove_if(classSnapshots.begin(), classSnapshots.end(),
                [&](const GraphicsClassControlSnapshot& snapshot) {
                    return snapshot.bytes == bytes && snapshot.alignment == alignment;
                }), classSnapshots.end());
        }
        reportAll(Outcome::Retired, Reason::None);
        if (erased && !erased->reclaimLink.isIdle()) {
            drainedClassStates.push_back(std::move(erased));
        }
        return true;
    }

    bool handleClassDemand(PlaneBytesView payload)
    {
        ClassDemandMessage demand;
        if (!decodeClassDemand(payload, &demand)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed ClassDemand."));
        }
        if (demand.bytes == 0U || demand.alignment == 0U
            || (demand.alignment & (demand.alignment - 1U)) != 0U
            || !fitsSize(demand.bytes) || !fitsSize(demand.alignment)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Invalid ClassDemand shape."));
        }
        if (demand.sequence <= lastDemandSequence)
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Non-increasing demand sequence."));
        lastDemandSequence = demand.sequence;
        const auto bytes = static_cast<std::size_t>(demand.bytes);
        const auto alignment = static_cast<std::size_t>(demand.alignment);
        if (classUpdatePending.exchange(false, std::memory_order_acq_rel)
            && !processPendingClassUpdates(bytes, alignment, demand.sequence)) return false;
        bool discoveryNotified = false;
        if (!demandFenced(bytes, alignment, demand.sequence) && !isRefusedShape({bytes, alignment})
            && (findExactClass(bytes, alignment) || discoveryCanDeclare({bytes, alignment}))
            && !shared->stopping.load(std::memory_order_acquire) && shared->callbacks.onClassDemand) {
            shared->callbacks.onClassDemand(peerId, epoch, bytes, alignment);
            discoveryNotified = true;
        }
        if (classUpdatePending.exchange(false, std::memory_order_acq_rel)
            && !processPendingClassUpdates(bytes, alignment, demand.sequence)) return false;
        if (discoveryNotified && shouldParkDemand(bytes, alignment, demand.sequence)) {
            // The peer keeps at most one demand per shape in flight, so an older parked one cannot remain; answer it
            // first anyway rather than hold two.
            for (std::size_t index = 0; index < parkedDemands.size(); ++index) {
                if (parkedDemands[index].bytes != bytes || parkedDemands[index].alignment != alignment) continue;
                const ParkedDemand older = parkedDemands[index];
                parkedDemands.erase(parkedDemands.begin() + static_cast<std::ptrdiff_t>(index));
                if (!answerDemand(older.bytes, older.alignment, older.sequence)) return false;
                break;
            }
            parkedDemands.push_back(
                {bytes, alignment, demand.sequence, std::chrono::steady_clock::now() + kParkedDemandDeadline});
            return true;
        }
        return answerDemand(bytes, alignment, demand.sequence);
    }

    /**
     * A cold demand for an undeclared, declarable shape whose discovery callback just ran waits for the declaration
     * that callback triggers instead of a cause-less answer. Without a discovery owner it is answered at once.
     */
    [[nodiscard]] bool shouldParkDemand(const std::size_t bytes, const std::size_t alignment, const std::uint64_t sequence)
    {
        return parkedDemands.size() < kMaxBackingClasses && findExactClass(bytes, alignment) == nullptr
            && !demandFenced(bytes, alignment, sequence) && !isRefusedShape({bytes, alignment})
            && !ended.load(std::memory_order_acquire) && !shared->stopping.load(std::memory_order_acquire)
            && discoveryCanDeclare({bytes, alignment});
    }

    /**
     * Tops up one class up to its target; Install precedes the Grant that first names a backing. New backings count
     * against the per-turn bound kNewBackingsPerTurn shared by every class and caller between two pumps: once it is
     * spent, the class asks the broker for reuse-only grants, so it keeps regranting Idle backings but never allocates,
     * and defers the rest to the next turn (warmUpPending + topUpPending).
     * @p leadLink, when given, is committed in the same outbox batch ahead of the first Install/Grant and only if at least
     * one grant commits; a growth turn uses it so the peer's ClassUpdate raises its slot bound before the new credit lands,
     * and that one growth backing is exempt from the per-turn bound.
     */
    [[nodiscard]] bool topUpClass(ClassGrantState& cls, const bool fromPreGrant, const bool fromPublish,
        GraphicsLeaseError* const lastError = nullptr, const bool explicitDemand = false,
        OutboundLink* const leadLink = nullptr, GraphicsResourceEvidence* const demandEvidence = nullptr)
    {
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        if (FRAMEPLANE_TEST_FAULT(HostTopUp)) return false;
#endif
        if (!cls.active || cls.target == 0U) return true;
        // Under pressure automatic refill waits until the charge settles at the reclaim target;
        // an explicit demand may still try one grant. Settling is checked here so a charge that
        // reached the target without a recovery sample (Warning/Blocked persisting, or at/below
        // the floor) refills with Fixed semantics; growth above it is refused by arena admission.
        const bool underPressure = shared->refreshPressureActive();
        if (!explicitDemand && underPressure) {
            if (shared->callbacks.onResourceObservation && cls.outstanding < cls.target) {
                GraphicsResourceEvidence evidence;
                {
                    std::lock_guard<std::mutex> lock(shared->budgetEventMutex);
                    if (shared->pressureActive.load(std::memory_order_acquire)) evidence = shared->lastBudgetEvent.evidence;
                }
                if (cls.lastRefillSuppressed != evidence.cause) {
                    cls.lastRefillSuppressed = evidence.cause;
                    evidence.component = GraphicsResourceComponent::Host;
                    reportResourceObservation(classResourceObservation(GraphicsResourceTransition::RefillSuppressed,
                        cls.bytes, cls.alignment, evidence));
                }
            }
            return true;
        }
        if (cls.starved && cls.outstanding > 0U) {
            setClassStarved(cls, false);
        }
        if (cls.outstanding >= cls.target) {
            return true;
        }

        if (fromPublish) {
            const std::size_t totalStarved = shared->starvedSessions.load(std::memory_order_relaxed);
            const std::size_t selfStarved = (starvedClassCount > 0U) ? 1U : 0U;
            if (!cls.starved && totalStarved > selfStarved) {
                return true; // yield under pressure while another session has a starved class
            }
        }

        FRAMEPLANE_TEST_PROBE(TopUpGrant);

        if (fromPreGrant && cls.outstanding == 0U) {
            // Mark starved before calling grantWriter so budget-full Capacity can raise Reclaim without a race.
            setClassStarved(cls, true);
        }

        pendingGrantScratch.clear();
        const auto rollbackPending = detail::ScopeExit([&] {
            for (PendingGrant& pg : pendingGrantScratch) {
                if (pg.grantRec != nullptr) {
                    releaseGrantRecord(pg.grantRec);
                }
            }
            pendingGrantScratch.clear();
        });

        // Only the one growth grant is exempt from the per-turn bound, even if an older backing becomes idle
        // during this turn. Other top-ups can still regrant Idle backings once the bound is spent.
        const bool growthGrant = leadLink != nullptr;
        while (cls.outstanding + pendingGrantScratch.size() < cls.target
            && (!(growthGrant || (explicitDemand && underPressure)) || pendingGrantScratch.empty())) {
            // Once the bound is spent the broker may only regrant an Idle backing; it never falls back to a new one.
            const bool reuseOnly = !growthGrant && turnNewBackings >= kNewBackingsPerTurn;
            GraphicsResourceEvidence evidence;
            auto granted = shared->broker.grantWriter(peerId, epoch, cls.bytes, cls.alignment, reuseOnly,
                shared->callbacks.onResourceObservation ? &evidence : nullptr);
            if (!granted && reuseOnly && granted.error() == GraphicsLeaseError::Capacity) {
                cls.warmUpPending = true;
                topUpPending.store(true, std::memory_order_release);
                break;
            }
            if (!granted) {
                const GraphicsLeaseError error = granted.error();
                if (lastError) *lastError = error;
                if (demandEvidence) *demandEvidence = evidence;
                // Normal slot turnover may ask for a top-up before a prior lease releases.
                if (!explicitDemand && shared->callbacks.onResourceObservation
                    && evidence.cause != GraphicsResourceCause::Unknown) {
                    const auto index = static_cast<std::size_t>(evidence.cause);
                    const auto now = std::chrono::steady_clock::now();
                    if (now >= cls.nextRefillObservation[index]) {
                        cls.nextRefillObservation[index] = now + kResourceObservationInterval;
                        reportResourceObservation(classResourceObservation(GraphicsResourceTransition::RefillFailed,
                            cls.bytes, cls.alignment, evidence));
                    }
                }
                if (error == GraphicsLeaseError::Disconnected || error == GraphicsLeaseError::WrongEpoch
                    || error == GraphicsLeaseError::WrongPeer) {
                    fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None, leaseErrorText(error));
                    return false;
                }
                if (cls.outstanding == 0U && pendingGrantScratch.empty()
                    && shared->broker.classFeasibility(peerId, epoch, cls.bytes, cls.alignment)
                        == GraphicsClassFeasibility::Unsupported) {
                    setClassStarved(cls, false);
                    (void)refuseClass(cls.bytes, cls.alignment,
                        GE_PLANE_TEXT("The class exceeds the producer cap or the platform mapping bound."));
                }
                break; // Capacity: stop granting this class for now
            }
            const GraphicsWriterGrant grant = granted.value();
            if (grant.newBacking) {
                ++turnNewBackings;
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
                GraphicsFramePlaneTestProbe::noteNewBacking();
#endif
            }

            std::unique_ptr<InstalledBacking> newBacking;
            if (grant.needsInstall) {
                auto descriptor = shared->broker.exportWritableDescriptor(grant.leaseId, grant.generation, peerId, epoch);
                if (!descriptor) {
                    fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None,
                        leaseErrorText(descriptor.error()));
                    return false;
                }
                newBacking = std::make_unique<InstalledBacking>();
                newBacking->allocationId = grant.allocationId;
                newBacking->phase = InstallPhase::ColdPrepared;
                newBacking->descriptor = std::move(descriptor).value();
                newBacking->readOnlyDescriptor = false;
                newBacking->mappedBytes = grant.mappedBytes;
                newBacking->payloadOffset = grant.payloadOffset;
                newBacking->payloadCapacity = grant.classBytes;
                newBacking->alignment = grant.alignment;
                newBacking->installLink.bind(&outbox, newBacking.get(), OutboundKind::HostInstall);
                newBacking->retireLink.bind(&outbox, newBacking.get(), OutboundKind::HostRetire);
            }

            // Grow only after a backing has been admitted; publication uses the prepared scratch.
            if (grantFreeHead == nullptr && grantPoolSize < kMaxWriterSlots) {
                allocateGrantChunk(1U);
                ensurePublishScratchForSlots(grantPoolSize);
            }
            GrantRecord* const grantRec = acquireGrantRecord();
            if (grantRec == nullptr) {
                fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None,
                    GE_PLANE_TEXT("Grant pool exhausted."));
                return false;
            }
            grantRec->allocationId = grant.allocationId;
            grantRec->leaseId = grant.leaseId;
            grantRec->generation = grant.generation;
            grantRec->classState = &cls;
            grantRec->classBytes = grant.classBytes;
            grantRec->alignment = grant.alignment;
            grantRec->mappedBytes = grant.mappedBytes;
            grantRec->payloadOffset = grant.payloadOffset;
            pendingGrantScratch.push_back(PendingGrant{grantRec, std::move(newBacking), grant.allocationId});
        }

        if (pendingGrantScratch.empty()) {
            return true;
        }

        bool shouldWake = false;
        bool committed = false;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            OutboundBatch batch;
            if (leadLink != nullptr) batch.push(*leadLink);
            std::size_t addedDependents = 0;
            bool missingBacking = false;
            for (PendingGrant& pg : pendingGrantScratch) {
                const bool createdNewBacking = static_cast<bool>(pg.newBacking);
                if (createdNewBacking) {
                    installed.emplace(pg.allocationId, std::move(pg.newBacking));
                }
                const auto bIt = installed.find(pg.allocationId);
                if (bIt == installed.end()) {
                    missingBacking = true;
                    break;
                }
                InstalledBacking* const backing = bIt->second.get();
                ++backing->activeDependents;
                ++addedDependents;
                if (createdNewBacking) {
                    batch.push(backing->installLink);
                }
                batch.push(pg.grantRec->grantLink);
            }

            Outbox::CommitStatus status = Outbox::CommitStatus::Closed;
            if (!missingBacking) {
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                status = outbox.commitLocked(batch, &shouldWake);
            } else {
                batch.clearUncommitted();
            }

            if (status == Outbox::CommitStatus::Committed) {
                committed = true;
                for (PendingGrant& pg : pendingGrantScratch) {
                    pg.grantRec->grantSequence = ++grantsIssued;
                    pg.grantRec = nullptr;
                }
                cls.outstanding += pendingGrantScratch.size();
                syncHasUnusedGrants();
                if (cls.starved && cls.outstanding > 0U) {
                    setClassStarved(cls, false);
                }
            } else {
                for (std::size_t k = 0; k < addedDependents; ++k) {
                    const auto bIt = installed.find(pendingGrantScratch[k].allocationId);
                    if (bIt != installed.end()) {
                        InstalledBacking* const backing = bIt->second.get();
                        if (backing->activeDependents > 0U) {
                            --backing->activeDependents;
                        }
                        if (backing->phase == InstallPhase::ColdPrepared && backing->activeDependents == 0U
                            && backing->installLink.isIdle()) {
                            pendingGrantScratch[k].newBacking = std::move(bIt->second);
                            installed.erase(bIt);
                        }
                    }
                }
            }
        }
        // Destroy any rolled-back InstalledBackings outside locks.
        pendingGrantScratch.clear();
        outbox.wakeOutsideLock(shouldWake);
        if (!committed) {
            fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None, GE_PLANE_TEXT("Outbox closed."));
            return false;
        }
        return true;
    }

    bool handleCreditRequest(PlaneBytesView payload)
    {
        CreditRequestMessage request;
        if (!decodeCreditRequest(payload, &request)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed CreditRequest."));
        }
        statCreditRequests.fetch_add(1U, std::memory_order_relaxed);
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        GraphicsFramePlaneTestProbe::recordCreditRequest(request.requestedBytes, request.alignment);
#endif
        constexpr auto kMax = static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)());
        if (request.requestedBytes > kMax || request.alignment > kMax) return true; // no class can fit it
        const auto bytes = static_cast<std::size_t>(request.requestedBytes);
        const auto alignment = static_cast<std::size_t>(request.alignment);
        auto* cls = findExactClass(bytes, alignment);
        if (cls && !cls->active) return true;
        if (!cls) cls = findFittingClass(bytes, alignment);
        if (cls == nullptr) return true;
        setClassStarved(*cls, true);
        return topUpClass(*cls, false, false);
    }

    // -- Producer: publish -----------------------------------------------------

    bool handlePublish(PlaneBytesView payload)
    {
        const std::uint8_t* routeData = nullptr;
        std::size_t routeSize = 0U;
        {
            FRAMEPLANE_TEST_PROBE(HostPublishDecode);
            if (FRAMEPLANE_TEST_FAULT(HostReceive)) {
                return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Injected receive fault."));
            }
            const DecodePayloadStatus status = decodePublishView(
                detail::byteData(payload), static_cast<std::size_t>(payload.size()),
                publishLeasesScratch, &routeData, &routeSize, publishFrameSlicesScratch);
            if (status == DecodePayloadStatus::RouteTooLarge) {
                return protocolFail(GraphicsProtocolError::RouteTooLarge, GE_PLANE_TEXT("Publish route metadata exceeds maximum."));
            }
            if (status == DecodePayloadStatus::InvalidBatch) {
                return protocolFail(GraphicsProtocolError::InvalidBatch, GE_PLANE_TEXT("Invalid Publish batch."));
            }
            if (status != DecodePayloadStatus::Ok || publishFrameSlicesScratch.empty()) {
                return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed Publish."));
            }
        }
        statFrames.fetch_add(publishFrameSlicesScratch.size(), std::memory_order_relaxed);

        // Phase 1, validation, changes nothing. Every storage entry must be what its role claims: a Writer is a granted,
        // unpublished lease of this session; a Published is a writer lease this session already published and still holds;
        // a Reader is a live Reader lease of this session. Nothing is sealed until the whole batch checks out.
        publishMatchedGrantsScratch.clear();
        publishReaderExtentsScratch.clear();
        const auto clearMatched = detail::ScopeExit([&] {
            publishMatchedGrantsScratch.clear();
            publishReaderExtentsScratch.clear();
        });
        bool transaction = false;
        std::size_t readerRefs = 0U;
        std::size_t publishedRefs = 0U;
        {
        FRAMEPLANE_TEST_PROBE(Duplicate);
        if (++publishStamp == 0U) {
            std::fill(publishSeenStamps.begin(), publishSeenStamps.end(), 0U);
            ++publishStamp;
        }
        for (std::size_t i = 0; i < publishLeasesScratch.size(); ++i) {
            const PublishStorageRef& lease = publishLeasesScratch[i];
            bool duplicate = false;
            if (publishLeasesScratch.size() <= 3U || publishLeasesScratch.size() > publishScratchCap) {
                for (std::size_t j = 0; j < i; ++j) {
                    duplicate |= publishLeasesScratch[j].leaseId == lease.leaseId;
                }
            } else {
                const std::size_t mask = publishSeenKeys.size() - 1U;
                std::size_t slot = std::hash<GraphicsLeaseId>{}(lease.leaseId) & mask;
                while (publishSeenStamps[slot] == publishStamp && publishSeenKeys[slot] != lease.leaseId) {
                    slot = (slot + 1U) & mask;
                }
                duplicate = publishSeenStamps[slot] == publishStamp;
                publishSeenStamps[slot] = publishStamp;
                publishSeenKeys[slot] = lease.leaseId;
            }
            if (duplicate) {
                return protocolFail(GraphicsProtocolError::DuplicateLease, detail::formatText("Lease %1 appears twice.", lease.leaseId));
            }
            if (lease.role == StorageRole::Reader) {
                transaction = true;
                ++readerRefs;
                OfferExtent extent;
                bool live = false;
                {
                    std::lock_guard<std::mutex> readerLock(readerMutex);
                    const auto it = readerLeases.find(lease.leaseId);
                    if (canRead && it != readerLeases.end() && it->second.allocationId == lease.allocationId
                        && it->second.generation == lease.generation) {
                        live = true;
                        extent = it->second.extent;
                    }
                }
                if (!live) {
                    return protocolFail(GraphicsProtocolError::ReaderReferenceRejected,
                        detail::formatText("Reader lease %1 is not a live offer of this session.", lease.leaseId));
                }
                publishMatchedGrantsScratch.push_back(MatchedWriter{});
                publishReaderExtentsScratch.push_back(extent);
                continue;
            }
            GrantRecord* const rec = findActiveGrant(lease.leaseId);
            FixedSlotGrant* const fixedRec = rec == nullptr ? findActiveFixedSlotGrant(lease.leaseId) : nullptr;
            const bool foundWriter = rec != nullptr || fixedRec != nullptr;
            const GraphicsAllocationId matchedAlloc = rec ? rec->allocationId : (fixedRec ? fixedRec->allocationId : 0U);
            const std::uint32_t matchedGen = rec ? rec->generation : (fixedRec ? fixedRec->generation : 0U);
            const bool matchedPublished = rec ? rec->published : (fixedRec ? fixedRec->published : false);
            if (lease.role == StorageRole::Published) {
                transaction = true;
                ++publishedRefs;
                if (!foundWriter || matchedAlloc != lease.allocationId || matchedGen != lease.generation) {
                    return protocolFail(GraphicsProtocolError::PublishedReferenceRejected,
                        detail::formatText("Lease %1 is not a writer lease this session holds.", lease.leaseId));
                }
                if (!matchedPublished) {
                    return protocolFail(GraphicsProtocolError::StorageRoleMismatch,
                        detail::formatText("Lease %1 is not published yet.", lease.leaseId));
                }
                publishMatchedGrantsScratch.push_back(MatchedWriter{rec, fixedRec});
                publishReaderExtentsScratch.push_back(OfferExtent{});
                continue;
            }
            if (!foundWriter) {
                return protocolFail(GraphicsProtocolError::UnknownLease,
                    detail::formatText("Lease %1 was not granted to this session.", lease.leaseId));
            }
            if (matchedPublished || matchedAlloc != lease.allocationId || matchedGen != lease.generation) {
                return protocolFail(GraphicsProtocolError::LeaseMismatch,
                    detail::formatText("Lease %1 does not match its grant.", lease.leaseId));
            }
            publishMatchedGrantsScratch.push_back(MatchedWriter{rec, fixedRec});
            publishReaderExtentsScratch.push_back(OfferExtent{});
        }
        }

        // A transaction (anything but a pure writer batch) also has its frame structure checked in full against probe
        // storage before the first seal, so a malformed body never leaves a sealed backing behind. A pure writer batch is the
        // device fast path and decodes once, after its seal, as it always did.
        if (transaction) {
            if (!prevalidateTransaction()) return false;
        }

        for (const auto& cls : classStates) {
            cls->publishTopUpPending = false;
        }
        for (std::size_t i = 0; i < publishLeasesScratch.size(); ++i) {
            const PublishStorageRef& lease = publishLeasesScratch[i];
            if (lease.role != StorageRole::Writer) continue;
            const auto result = shared->broker.publish(lease.leaseId, lease.generation, peerId, epoch);
            if (!result) {
                return protocolFail(GraphicsProtocolError::PublishRejected, leaseErrorText(result.error()));
            }
            statWritersSealed.fetch_add(1U, std::memory_order_relaxed);
            const MatchedWriter matched = publishMatchedGrantsScratch[i];
            if (matched.fixed != nullptr) {
                matched.fixed->published = true;
                continue;
            }
            GrantRecord* const rec = matched.cls;
            rec->published = true;
            if (rec->classState != nullptr) {
                ClassGrantState& cls = *rec->classState;
                if (cls.outstanding > 0U) {
                    --cls.outstanding;
                }
                // A published credit left the excess without a Release; a request that it
                // satisfied must not stand in for a later one.
                cls.shrinkReclaimRequested = std::min(cls.shrinkReclaimRequested,
                    cls.outstanding > cls.target ? cls.outstanding - cls.target : 0U);
                cls.publishTopUpPending = cls.active;
            }
        }
        syncHasUnusedGrants();

        const char* const framesTailData = publishFrameSlicesScratch[0].data - 4U;
        const std::size_t framesTailBytes = static_cast<std::size_t>(
            (detail::byteData(payload) + payload.size()) - framesTailData);
        const std::size_t frameCount = publishFrameSlicesScratch.size();

        {
            FRAMEPLANE_TEST_PROBE(LocalReaderView);
            auto& views = publishViewsScratch;
            const auto clearViews = detail::ScopeExit([&views] { views.clear(); });
            // Phase 3: secure the host's own reference to every backing the batch names. These views, not the peer's
            // leases, keep the storage alive for the product after the peer releases its leases.
            for (std::size_t i = 0; i < publishLeasesScratch.size(); ++i) {
                const PublishStorageRef& lease = publishLeasesScratch[i];
                if (i + 1U == publishLeasesScratch.size() && FRAMEPLANE_TEST_FAULT(HostRetain)) {
                    return protocolFail(GraphicsProtocolError::FrameDecodeFailed, GE_PLANE_TEXT("Injected retain fault."));
                }
                auto view = shared->broker.createLocalReaderView(lease.allocationId, lease.generation);
                if (!view) {
                    return protocolFail(GraphicsProtocolError::FrameDecodeFailed,
                        detail::formatText("No local view for lease %1: %2", lease.leaseId, leaseErrorText(view.error())));
                }
                {
                    FRAMEPLANE_TEST_PROBE(Views);
                    views.push_back(std::move(view).value());
                }
            }
            const LeaseSampleProvider provider(views.data(), views.size());
            publishFramesScratch.clear();
            const auto clearFrames = detail::ScopeExit([&] { publishFramesScratch.clear(); });
            for (const FrameBodySlice& slice : publishFrameSlicesScratch) {
                auto decoded = [&] {
                    FRAMEPLANE_TEST_PROBE(HostPublishDecode);
                    return readGraphicsFrameRecord(slice.data, slice.size, provider, decodeContext);
                }();
                if (!decoded) {
                    return protocolFail(
                        provider.sawIndexOutOfRange() ? GraphicsProtocolError::StorageIndexOutOfRange
                                                      : GraphicsProtocolError::FrameDecodeFailed,
                        GE_PLANE_TEXT("The frame body was refused."));
                }
                publishFramesScratch.push_back(std::move(decoded).value());
            }

            // The commit point: everything is validated and retained. Only now can the product see the batch.
            if (FRAMEPLANE_TEST_FAULT(HostCommit)) {
                return protocolFail(GraphicsProtocolError::FrameDecodeFailed, GE_PLANE_TEXT("Injected commit fault."));
            }
            if (transaction) {
                statTransactions.fetch_add(1U, std::memory_order_relaxed);
                statTransactionReaderRefs.fetch_add(readerRefs, std::memory_order_relaxed);
                statTransactionPublishedRefs.fetch_add(publishedRefs, std::memory_order_relaxed);
            }
            if (!shared->stopping.load(std::memory_order_acquire) && shared->callbacks.onFrame) {
                const GraphicsFrameBatchView batchView(
                    publishFramesScratch.data(), publishFramesScratch.size(), routeData, routeSize);
                shared->callbacks.onFrame(peerId, epoch, batchView);
            }
        }
        fanOutToReaders(
            publishLeasesScratch.data(), publishLeasesScratch.size(),
            routeData, routeSize, frameCount, framesTailData, framesTailBytes);

        for (const auto& cls : classStates) {
            if (cls->publishTopUpPending) {
                cls->publishTopUpPending = false;
                if (!topUpClass(*cls, false, true)) {
                    return false;
                }
            }
        }
        return true;
    }

    /**
     * Checks every frame of the current Publish against probe storage that has each entry's real capacity, offered
     * extent and alignment. A failure ends the session with the same named error the real decode would give, with no
     * writer sealed and nothing visible. Only the real decode can check samples, such as the triangles of a surface.
     * The scratch tables of handlePublish describe the batch.
     */
    [[nodiscard]] bool prevalidateTransaction()
    {
        constexpr std::uintptr_t kProbeBase =
            sizeof(std::uintptr_t) >= 8U ? (std::uintptr_t{1} << 46U) : (std::uintptr_t{1} << 28U);
        std::vector<PrevalidationProvider::Entry> entries;
        try {
            entries.reserve(publishLeasesScratch.size());
            for (std::size_t i = 0; i < publishLeasesScratch.size(); ++i) {
                const PublishStorageRef& ref = publishLeasesScratch[i];
                PrevalidationProvider::Entry entry;
                std::uint64_t capacity = 0U;
                std::uint64_t alignment = 1U;
                if (ref.role == StorageRole::Reader) {
                    std::lock_guard<std::mutex> readerLock(readerMutex);
                    const auto it = readerLeases.find(ref.leaseId);
                    if (it == readerLeases.end() || it->second.backing == nullptr) {
                        return protocolFail(GraphicsProtocolError::ReaderReferenceRejected,
                            detail::formatText("Reader lease %1 is not a live offer of this session.", ref.leaseId));
                    }
                    capacity = it->second.backing->payloadCapacity;
                    alignment = it->second.backing->alignment;
                    entry.reader = true;
                    entry.extent = publishReaderExtentsScratch[i];
                } else {
                    const MatchedWriter matched = publishMatchedGrantsScratch[i];
                    if (matched.fixed != nullptr) {
                        capacity = matched.fixed->payloadCapacity;
                        alignment = matched.fixed->alignment;
                    } else {
                        capacity = matched.cls->classBytes;
                        alignment = matched.cls->alignment;
                    }
                }
                if (capacity == 0U || alignment == 0U || (alignment & (alignment - 1U)) != 0U
                    || capacity > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)() / 2U)) {
                    return protocolFail(GraphicsProtocolError::FrameDecodeFailed, GE_PLANE_TEXT("A storage entry has no usable layout."));
                }
                entry.capacity = static_cast<std::size_t>(capacity);
                entry.base = kProbeBase + static_cast<std::uintptr_t>(alignment);
                entry.probe = ProbeAllocation::create(entry.base, entry.capacity);
                if (!entry.probe) {
                    return protocolFail(GraphicsProtocolError::FrameDecodeFailed, GE_PLANE_TEXT("Validation storage is unavailable."));
                }
                entries.push_back(std::move(entry));
            }
        } catch (const std::bad_alloc&) {
            return protocolFail(GraphicsProtocolError::FrameDecodeFailed, GE_PLANE_TEXT("Validation storage is unavailable."));
        }

        const PrevalidationProvider provider(entries.data(), entries.size());
        for (const FrameBodySlice& slice : publishFrameSlicesScratch) {
            const GraphicsFrameError problem =
                checkGraphicsFrameRecord(slice.data, slice.size, provider, decodeContext);
            if (FRAMEPLANE_TEST_FAULT(HostDecode)) {
                return protocolFail(GraphicsProtocolError::FrameDecodeFailed, GE_PLANE_TEXT("Injected decode fault."));
            }
            if (problem != GraphicsFrameError::NoError) {
                if (provider.sawIndexOutOfRange()) {
                    return protocolFail(GraphicsProtocolError::StorageIndexOutOfRange, GE_PLANE_TEXT("The frame body names a storage entry outside the table."));
                }
                if (provider.sawOutsideOffer()) {
                    return protocolFail(GraphicsProtocolError::ReferenceOutsideOffer, GE_PLANE_TEXT("A frame body reaches bytes the host did not offer."));
                }
                return protocolFail(GraphicsProtocolError::FrameDecodeFailed, GE_PLANE_TEXT("The frame body was refused."));
            }
        }
        return true;
    }

    void fanOutToReaders(
        const PublishStorageRef* const leases,
        const std::size_t leaseCount,
        const std::uint8_t* const routeData,
        const std::size_t routeSize,
        const std::size_t frameCount,
        const char* const framesTailData,
        const std::size_t framesTailBytes) const
    {
        for (const auto& other : shared->roster()) {
            Impl& reader = *other->m_impl;
            // Broadcast is for plain remote consumers only. A session that also holds Write capability receives frames
            // solely through targeted offers, never unsolicited, so it can never be handed its own or another peer's output.
            if (reader.receivesBroadcast && !reader.ended.load(std::memory_order_acquire)) {
                (void)reader.enqueueOffer(
                    leases, leaseCount, routeData, routeSize, frameCount, framesTailData, framesTailBytes, false, nullptr);
            }
        }
    }

    // -- Reader: frames ----------------------------------------------------------

    // -- Reader: offers ------------------------------------------------------------

    /** Grows the pool of spare reader-lease index nodes to @p wanted and makes room in the index for that many leases. readerMutex held; cold path. */
    void ensureReaderNodesLocked(const std::size_t wanted)
    {
        while (freeReaderNodes.size() < wanted) {
            if (freeReaderNodes.capacity() < readerNodesCreated + 1U) {
                freeReaderNodes.reserve(std::max<std::size_t>(16U, freeReaderNodes.capacity() * 2U));
            }
            ReaderLeaseIndex spare;
            spare.emplace(0U, ReaderLease{});
            freeReaderNodes.push_back(spare.extract(0U));
            ++readerNodesCreated;
        }
        readerLeases.reserve(readerLeases.size() + wanted);
    }

    /** A recycled or new offer record whose lease list can hold @p leaseCount ids. readerMutex held; allocates only when the pool is empty. */
    [[nodiscard]] OfferRecord* acquireOfferRecordLocked(const std::size_t leaseCount)
    {
        OfferRecord* record = offerFreeHead;
        if (record != nullptr) {
            offerFreeHead = record->nextFree;
        } else {
            offerRecords.reserve(offerRecords.size() + 1U);
            auto fresh = std::make_unique<OfferRecord>();
            record = fresh.get();
            record->frameLink.bind(&outbox, record, OutboundKind::HostFrame);
            offerRecords.push_back(std::move(fresh));
        }
        record->nextFree = nullptr;
        record->offerId = 0;
        record->targeted = false;
        record->leaseIds.clear();
        if (record->leaseIds.capacity() < leaseCount) record->leaseIds.reserve(leaseCount);
        record->liveLeases = 0;
        return record;
    }

    void releaseOfferRecordLocked(OfferRecord* const record) noexcept
    {
        record->leaseIds.clear();
        record->liveLeases = 0;
        record->nextFree = offerFreeHead;
        offerFreeHead = record;
    }

    /**
     * Shares each backing with this reader under its own new Reader lease and commits Install(s) + Frame as one offer
     * record; any pre-commit failure rolls back exact install marks, leases and the record. A backing offered again
     * while an earlier offer of it is live gets another lease and record over the one read-only mapping it already has.
     */
    GraphicsOfferResult enqueueOffer(
        const PublishStorageRef* const leases,
        const std::size_t leaseCount,
        const std::uint8_t* const routeData,
        const std::size_t routeSize,
        const std::size_t frameCount,
        const char* const framesTailData,
        const std::size_t framesTailBytes,
        const bool targeted,
        const OfferExtent* const extents)
    {
        using Status = GraphicsOfferStatus;
        if (!canRead) return {Status::NotReader, 0U};
        if (leases == nullptr || leaseCount == 0U || frameCount == 0U
            || framesTailData == nullptr || framesTailBytes == 0U) {
            return {Status::InvalidFrame, 0U};
        }
        if (ended.load(std::memory_order_acquire)) return {Status::SessionEnded, 0U};
        std::lock_guard<std::mutex> txLock(transactionMutex);
        if (ended.load(std::memory_order_acquire)) return {Status::SessionEnded, 0U};
        {
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            if (outbox.isClosedLocked()) return {Status::SessionEnded, 0U};
        }

        readerShareLeasesScratch.clear();
        readerColdInstallsScratch.clear();
        readerEntriesScratch.clear();
        readerPinnedScratch.clear();
        readerInsertedLeaseScratch.clear();
        readerInsertedInstallScratch.clear();
        const auto clearReaderScratch = detail::ScopeExit([&] {
            readerShareLeasesScratch.clear();
            readerColdInstallsScratch.clear();
            readerEntriesScratch.clear();
            readerPinnedScratch.clear();
            readerInsertedLeaseScratch.clear();
            readerInsertedInstallScratch.clear();
        });

        const auto rollbackShares = [&] {
            for (const GraphicsReaderLease& lease : readerShareLeasesScratch) {
                (void)shared->broker.rollbackUnsentShare(lease);
            }
        };

        for (std::size_t i = 0; i < leaseCount; ++i) {
            const PublishStorageRef& lease = leases[i];
            auto shareResult = shared->broker.share(lease.allocationId, lease.generation, peerId, epoch);
            if (!shareResult) {
                rollbackShares();
                const GraphicsLeaseError shareError = shareResult.error();
                return {shareError == GraphicsLeaseError::StaleGeneration || shareError == GraphicsLeaseError::UnknownBacking
                                || shareError == GraphicsLeaseError::InvalidState
                            ? Status::StaleBacking
                            : Status::Refused,
                    0U};
            }
            const GraphicsReaderLease readerLease = shareResult.value();
            readerShareLeasesScratch.push_back(readerLease);

            if (readerLease.needsInstall) {
                auto descriptor = shared->broker.exportReadOnlyDescriptor(readerLease.allocationId, readerLease.generation);
                if (!descriptor) {
                    rollbackShares();
                    return {Status::Refused, 0U};
                }
                auto backing = std::make_unique<InstalledBacking>();
                backing->allocationId = readerLease.allocationId;
                backing->access = GraphicsBackingAccess::ReadOnly;
                backing->phase = InstallPhase::ColdPrepared;
                backing->descriptor = std::move(descriptor).value();
                backing->readOnlyDescriptor = true;
                backing->mappedBytes = readerLease.mappedBytes;
                backing->payloadOffset = readerLease.payloadOffset;
                backing->payloadCapacity = readerLease.payloadCapacity;
                backing->alignment = readerLease.alignment;
                backing->installLink.bind(&outbox, backing.get(), OutboundKind::HostInstall);
                backing->retireLink.bind(&outbox, backing.get(), OutboundKind::HostRetire);
                readerColdInstallsScratch.push_back(std::move(backing));
            }

            readerEntriesScratch.push_back(FrameLeaseEntry{
                readerLease.allocationId, readerLease.leaseId, readerLease.generation, readerLease.mappedBytes,
                readerLease.payloadOffset, readerLease.payloadCapacity, readerLease.alignment});
        }

        std::vector<std::uint8_t> encodedFrame = acquireReaderFrameBuffer();
        encodeFrameFromTail(
            encodedFrame, readerEntriesScratch.data(), readerEntriesScratch.size(),
            routeData, routeSize, frameCount, framesTailData, framesTailBytes);
        if (encodedFrame.empty()) {
            returnReaderFrameBuffer(std::move(encodedFrame));
            rollbackShares();
            return {Status::Refused, 0U};
        }

        bool shouldWake = false;
        bool committed = false;
        std::vector<std::unique_ptr<InstalledBacking>> failedInstalls;
        std::vector<std::uint8_t> failedFrame;
        const GraphicsOfferId offerId = targeted ? nextOfferId : 0U;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            std::lock_guard<std::mutex> readerLock(readerMutex);

            OutboundBatch batch;
            bool failed = false;
            OfferRecord* offer = nullptr;
            try {
                readerInsertedInstallScratch.reserve(readerColdInstallsScratch.size());
                readerPinnedScratch.reserve(readerShareLeasesScratch.size());
                readerInsertedLeaseScratch.reserve(readerShareLeasesScratch.size());
                ensureReaderNodesLocked(readerShareLeasesScratch.size());
                offer = acquireOfferRecordLocked(readerShareLeasesScratch.size());
            } catch (const std::bad_alloc&) {
                failed = true;
            }

            if (!failed) {
                for (auto& backing : readerColdInstallsScratch) {
                    const GraphicsAllocationId allocId = backing->allocationId;
                    if (installedRead.find(allocId) != installedRead.end()) {
                        failed = true;
                        break;
                    }
                    InstalledBacking* const raw = backing.get();
                    installedRead.emplace(allocId, std::move(backing));
                    readerInsertedInstallScratch.push_back(allocId);
                    batch.push(raw->installLink);
                }
            }

            if (!failed) {
                for (std::size_t leaseIndex = 0; leaseIndex < readerShareLeasesScratch.size(); ++leaseIndex) {
                    const auto& rec = readerShareLeasesScratch[leaseIndex];
                    const auto bIt = installedRead.find(rec.allocationId);
                    if (bIt == installedRead.end()) {
                        failed = true;
                        break;
                    }
                    InstalledBacking* const backing = bIt->second.get();
                    ReaderLeaseIndex::node_type node = std::move(freeReaderNodes.back());
                    freeReaderNodes.pop_back();
                    node.key() = rec.leaseId;
                    node.mapped() = ReaderLease{
                        rec.allocationId, rec.leaseId, rec.generation, backing, offer,
                        extents != nullptr ? extents[leaseIndex] : OfferExtent{}};
                    auto inserted = [&] {
                        FRAMEPLANE_TEST_PROBE(ReaderSlot);
                        return readerLeases.insert(std::move(node));
                    }();
                    if (!inserted.inserted) {
                        freeReaderNodes.push_back(std::move(inserted.node));
                        failed = true;
                        break;
                    }
                    ++backing->activeDependents;
                    readerPinnedScratch.push_back(backing);
                    readerInsertedLeaseScratch.push_back(rec.leaseId);
                    offer->leaseIds.push_back(rec.leaseId);
                    ++offer->liveLeases;
                }
            }
            if (!failed) {
                offer->offerId = offerId;
                offer->targeted = targeted;
                offer->encodedFrame = std::move(encodedFrame);
                batch.push(offer->frameLink);
                Outbox::CommitStatus status = Outbox::CommitStatus::Closed;
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    status = outbox.commitLocked(batch, &shouldWake);
                }
                committed = (status == Outbox::CommitStatus::Committed);
                if (!committed) encodedFrame = std::move(offer->encodedFrame);
            } else {
                batch.clearUncommitted();
            }

            if (!committed) {
                for (InstalledBacking* const b : readerPinnedScratch) {
                    if (b->activeDependents > 0U) {
                        --b->activeDependents;
                    }
                }
                for (const GraphicsLeaseId lid : readerInsertedLeaseScratch) {
                    const auto rIt = readerLeases.find(lid);
                    if (rIt != readerLeases.end()) {
                        freeReaderNodes.push_back(readerLeases.extract(rIt));
                    }
                }
                if (offer != nullptr) releaseOfferRecordLocked(offer);
                for (const GraphicsAllocationId allocId : readerInsertedInstallScratch) {
                    const auto bIt = installedRead.find(allocId);
                    if (bIt != installedRead.end()) {
                        failedInstalls.push_back(std::move(bIt->second));
                        installedRead.erase(bIt);
                    }
                }
            }
        }
        if (!encodedFrame.empty()) {
            returnReaderFrameBuffer(std::move(encodedFrame));
        }
        failedInstalls.clear();
        if (!committed) {
            outbox.wakeOutsideLock(shouldWake);
            rollbackShares();
            return {Status::Refused, 0U};
        }
        if (targeted) {
            ++nextOfferId;
            statOffers.fetch_add(1U, std::memory_order_acq_rel);
        }
        outbox.wakeOutsideLock(shouldWake);
        return {Status::Enqueued, offerId};
    }

    /** Offers retained frames to this session: validate everything, materialize what is not broker-visible, then enqueue one offer. */
    GraphicsOfferResult offerFrames(
        const Span<const GraphicsFrame> frames,
        const Span<const std::uint8_t> correlation,
        GraphicsHostMaterializer* const materializer)
    {
        using Status = GraphicsOfferStatus;
        if (!canRead) return {Status::NotReader, 0U};
        if (ended.load(std::memory_order_acquire)) return {Status::SessionEnded, 0U};
        if (correlation.size() > kMaxRouteBytes) return {Status::CorrelationTooLarge, 0U};
        if (frames.empty() || frames.size() > GraphicsFrameWire::kMaxFrames) return {Status::InvalidFrame, 0U};
        if (materializer != nullptr && &materializer->m_impl->broker != &shared->broker) {
            return {Status::MaterializationRegistration, 0U};
        }

        std::optional<GraphicsFrameResourceObservation> resourceFailure;
        const auto reportFailure = detail::ScopeExit([&] {
            if (resourceFailure) queueMaterializationObservation(*resourceFailure);
        });

        // Order: this session's offer mutex, then the materializer's mutex (held through the enqueue so no one evicts a
        // representation between its placement and its Reader lease), then the transaction mutex inside enqueueOffer.
        std::lock_guard<std::mutex> offerLock(offerMutex);
        std::unique_lock<std::mutex> materializeLock;
        if (materializer != nullptr) {
            materializeLock = std::unique_lock<std::mutex>(materializer->m_impl->mutex);
        }

        OfferTable table;
        OfferCollect collect{&table};
        for (const GraphicsFrame& frame : frames) {
            if (!frame.hasResources()) {
                return {Status::InvalidFrame, 0U};
            }
            graphics_frame_detail::forEachSpan(frame, collect);
            if (collect.error != Status::Enqueued) return {collect.error, 0U};
        }
        if (table.count == 0U) return {Status::InvalidFrame, 0U};

        bool needsMaterialization = false;
        for (std::size_t i = 0; i < table.count; ++i) {
            OfferEntry& entry = table.entries[i];
            const GraphicsAllocation& allocation = *entry.ref->get();
            if (allocation.state() != GraphicsAllocationState::Published) return {Status::NotPublished, 0U};
            const auto identity = shared->broker.identifyLocalView(allocation);
            if (identity) {
                entry.direct = true;
                entry.allocationId = identity.value().allocationId;
                entry.generation = identity.value().generation;
                continue;
            }
            // This broker's own view that is no longer current is refused, never copied.
            if (identity.error() != GraphicsLeaseError::InvalidInput) return {Status::StaleBacking, 0U};
            const auto* const sharedStorage = dynamic_cast<const GraphicsSharedAllocation*>(&allocation);
            if (sharedStorage != nullptr && sharedStorage->loadPublishedGeneration() != allocation.generation()) {
                return {Status::StaleBacking, 0U};
            }
            needsMaterialization = true;
        }
        if (ended.load(std::memory_order_acquire)) return {Status::SessionEnded, 0U};
        if (needsMaterialization && materializer == nullptr) return {Status::NeedsMaterialization, 0U};

        std::array<GraphicsAllocationId, kGraphicsImportMaxBackings> createdIds{};
        std::size_t createdCount = 0;
        // Provisional representations created during this call roll back on any failure while materializeLock is held.
        auto rollbackCreated = detail::ScopeExit([&] {
            if (materializer == nullptr || createdCount == 0U) return;
            GraphicsHostMaterializer::Impl& materialized = *materializer->m_impl;
            for (std::size_t k = 0; k < createdCount; ++k) {
                (void)materialized.releaseByDestinationLocked(createdIds[k]);
            }
        });
        if (needsMaterialization) {
            GraphicsHostMaterializer::Impl& materialized = *materializer->m_impl;
            // Representations whose source nobody else uses any more go first; the frames of this call are held by the caller.
            (void)materialized.sweepLocked(false);
            for (std::size_t i = 0; i < table.count; ++i) {
                OfferEntry& entry = table.entries[i];
                if (entry.direct) continue;
                GraphicsHostMaterializer::Impl::Placed placed;
                GraphicsResourceEvidence evidence;
                const Status status = materialized.materializeLocked(*entry.ref, entry.first, entry.last,
                    entry.alignment, &placed, shared->callbacks.onResourceObservation ? &evidence : nullptr);
                if (status != Status::Enqueued) {
                    if (shared->callbacks.onResourceObservation) {
                        auto& observation = resourceFailure.emplace();
                        observation.transition = GraphicsResourceTransition::MaterializationFailed;
                        observation.evidence = evidence;
                        observation.peerId = materialized.peerId;
                        observation.epoch = materialized.epoch;
                        observation.materializationOutcome = status;
                    }
                    return {status, 0U};
                }
                entry.allocationId = placed.allocationId;
                entry.generation = placed.generation;
                entry.origin = entry.first - entry.first % entry.alignment;
                if (placed.created) createdIds[createdCount++] = placed.allocationId;
            }
        }

        offerLeasesScratch.clear();
        offerExtentsScratch.clear();
        for (std::size_t i = 0; i < table.count; ++i) {
            const OfferEntry& entry = table.entries[i];
            offerLeasesScratch.push_back(PublishStorageRef{GraphicsSubmittedLease{entry.allocationId, 0U, entry.generation}});
            // The extent this offer carries, in the payload offsets the frame bodies use (see OfferLocator).
            const std::uintptr_t extentBase =
                entry.direct ? reinterpret_cast<std::uintptr_t>(entry.ref->get()->base()) : entry.origin;
            offerExtentsScratch.push_back(OfferExtent{
                static_cast<std::uint64_t>(entry.first - extentBase), static_cast<std::uint64_t>(entry.last - extentBase)});
        }
        offerTailScratch.clear();
        const OfferLocator locator{&table};
        for (const GraphicsFrame& frame : frames) {
            const std::size_t sizeOffset = beginPublishFrame(offerTailScratch);
            const auto body = writeGraphicsFrameRecord(frame, locator, offerTailScratch);
            if (!body) return {Status::InvalidFrame, 0U};
            finishPublishFrame(offerTailScratch, sizeOffset, body.value());
        }
        const GraphicsOfferResult result = enqueueOffer(
            offerLeasesScratch.data(), offerLeasesScratch.size(), correlation.data(), correlation.size(), frames.size(),
            reinterpret_cast<const char*>(offerTailScratch.data()), offerTailScratch.size(), true,
            offerExtentsScratch.data());
        if (result.enqueued()) rollbackCreated.dismiss();
        return result;
    }

    // -- Release -------------------------------------------------------------------

    bool handleRelease(PlaneBytesView payload)
    {
        ReleaseMessage release;
        if (!decodeRelease(payload, &release)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed Release."));
        }
        statReleases.fetch_add(1U, std::memory_order_relaxed);

        // A lease id is unique across the broker, so a session holding both kinds tells them apart by what it granted.
        bool writerLease = canWrite;
        if (canWrite && canRead) {
            std::lock_guard<std::mutex> instLock(installedMutex);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            writerLease = findActiveGrant(release.leaseId) != nullptr
                || findActiveFixedSlotGrant(release.leaseId) != nullptr;
        }
        if (writerLease) {
            FRAMEPLANE_TEST_PROBE(HostRelease);
            GraphicsProtocolError err = GraphicsProtocolError::None;
            PlaneText errDetail;
            {
                std::lock_guard<std::mutex> instLock(installedMutex);
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                GrantRecord* const rec = findActiveGrant(release.leaseId);
                FixedSlotGrant* const fixedRec = rec == nullptr ? findActiveFixedSlotGrant(release.leaseId) : nullptr;
                if (rec == nullptr && fixedRec == nullptr) {
                    err = GraphicsProtocolError::UnknownLease;
                    errDetail = detail::formatText("Lease %1 is not held.", release.leaseId);
                } else if (fixedRec != nullptr) {
                    if (fixedRec->generation != release.generation) {
                        err = GraphicsProtocolError::LeaseMismatch;
                        errDetail = detail::formatText("Lease %1 has another generation.", release.leaseId);
                    } else if (!fixedRec->grantLink.isIdle()) {
                        err = GraphicsProtocolError::ReleaseRejected;
                        errDetail = detail::formatText("Lease %1 was released before its Grant completed.", release.leaseId);
                    } else {
                        const auto bIt = installed.find(fixedRec->allocationId);
                        if (bIt != installed.end() && bIt->second->activeDependents > 0U) {
                            --bIt->second->activeDependents;
                        }
                        fixedGrantsByLease.erase(fixedRec->leaseId);
                        fixedRec->active = false;
                        fixedRec->published = false;
                        fixedRec->leaseId = 0U;
                    }
                } else if (rec->generation != release.generation) {
                    err = GraphicsProtocolError::LeaseMismatch;
                    errDetail = detail::formatText("Lease %1 has another generation.", release.leaseId);
                } else if (!rec->grantLink.isIdle()) {
                    err = GraphicsProtocolError::ReleaseRejected;
                    errDetail = detail::formatText("Lease %1 was released before its Grant completed.", release.leaseId);
                } else {
                    const auto bIt = installed.find(rec->allocationId);
                    if (bIt != installed.end() && bIt->second->activeDependents > 0U) {
                        --bIt->second->activeDependents;
                    }
                    if (!rec->published && rec->classState != nullptr) {
                        ClassGrantState& cls = *rec->classState;
                        if (cls.outstanding > 0U) {
                            --cls.outstanding;
                        }
                        if (cls.shrinkReclaimRequested > 0U) {
                            --cls.shrinkReclaimRequested;
                        }
                        syncHasUnusedGrants();
                    }
                    releaseGrantRecord(rec);
                }
            }
            if (err != GraphicsProtocolError::None) {
                return protocolFail(err, std::move(errDetail));
            }
            const auto result = shared->broker.releaseLease(release.leaseId, release.generation, peerId, epoch);
            if (!result) {
                return protocolFail(GraphicsProtocolError::ReleaseRejected, leaseErrorText(result.error()));
            }
            return true;
        } else {
            GraphicsProtocolError err = GraphicsProtocolError::None;
            PlaneText errDetail;
            GraphicsOfferId finishedOffer = 0;
            {
                std::lock_guard<std::mutex> instLock(installedMutex);
                std::lock_guard<std::mutex> readerLock(readerMutex);
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                const auto it = readerLeases.find(release.leaseId);
                if (it == readerLeases.end()) {
                    err = GraphicsProtocolError::UnknownLease;
                    errDetail = detail::formatText("Lease %1 is not held.", release.leaseId);
                } else if (it->second.generation != release.generation) {
                    err = GraphicsProtocolError::LeaseMismatch;
                    errDetail = detail::formatText("Lease %1 has another generation.", release.leaseId);
                } else if (!it->second.offer->frameLink.isIdle()) {
                    err = GraphicsProtocolError::ReleaseRejected;
                    errDetail = detail::formatText("Lease %1 was released before its Frame completed.", release.leaseId);
                } else {
                    const auto bIt = installedRead.find(it->second.allocationId);
                    if (bIt == installedRead.end() || bIt->second.get() != it->second.backing
                        || bIt->second->activeDependents == 0U) {
                        err = GraphicsProtocolError::ReleaseRejected;
                        errDetail = GE_PLANE_TEXT("Reader lease is inconsistent.");
                    } else {
                        --bIt->second->activeDependents;
                        OfferRecord* const offer = it->second.offer;
                        // The index node goes back to the pool (its capacity covers every node ever made); the offer
                        // ends with its last lease, whatever order the peer released them in.
                        freeReaderNodes.push_back(readerLeases.extract(it));
                        if (--offer->liveLeases == 0U) {
                            if (offer->targeted) finishedOffer = offer->offerId;
                            releaseOfferRecordLocked(offer);
                        }
                    }
                }
            }
            if (err != GraphicsProtocolError::None) {
                return protocolFail(err, std::move(errDetail));
            }
            const auto result = shared->broker.releaseLease(release.leaseId, release.generation, peerId, epoch);
            if (!result) {
                return protocolFail(GraphicsProtocolError::ReleaseRejected, leaseErrorText(result.error()));
            }
            if (finishedOffer != 0U) {
                statOffersReleased.fetch_add(1U, std::memory_order_acq_rel);
                if (!shared->stopping.load(std::memory_order_acquire) && shared->callbacks.onOfferReleased) {
                    shared->callbacks.onOfferReleased(peerId, epoch, finishedOffer);
                }
            }
            return true;
        }
    }

    // -- Retire ------------------------------------------------------------------------

    /** The backing was freed: drop every mapping this session holds of it, one Retire per access right. */
    void enqueueRetire(const GraphicsAllocationId allocationId) noexcept
    {
        enqueueRetireFrom(installed, allocationId);
        if (canRead) enqueueRetireFrom(installedRead, allocationId);
    }

    void enqueueRetireFrom(
        std::unordered_map<GraphicsAllocationId, std::unique_ptr<InstalledBacking>>& table,
        const GraphicsAllocationId allocationId) noexcept
    {
        FRAMEPLANE_TEST_PROBE(Retire);
        if (ended.load(std::memory_order_acquire)) return;
        std::optional<Ipc::RegionDescriptor> droppedDesc;
        std::unique_ptr<InstalledBacking> droppedBacking;
        bool shouldWake = false;
        bool externalViolation = false;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            const auto it = table.find(allocationId);
            if (it == table.end()) return;
            InstalledBacking* const backing = it->second.get();
            bool eraseBacking = false;
            {
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                if (backing->phase == InstallPhase::RetireQueued || backing->phase == InstallPhase::Retired
                    || outbox.isClosedLocked()) {
                    return;
                }
                if (backing->installLink.state == OutboundState::Linked) {
                    if (backing->activeDependents == 0U && outbox.removeLinkedLocked(backing->installLink)) {
                        backing->phase = InstallPhase::Retired;
                        droppedDesc = std::move(backing->descriptor);
                        eraseBacking = true;
                    } else {
                        externalViolation = true;
                    }
                } else {
                    OutboundBatch batch;
                    batch.push(backing->retireLink);
                    const Outbox::CommitStatus status = outbox.commitLocked(batch, &shouldWake);
                    if (status == Outbox::CommitStatus::Committed) {
                        backing->phase = InstallPhase::RetireQueued;
                        ++activeRetireQueued;
                        const std::size_t currentHW = statRetireHighWater.load(std::memory_order_relaxed);
                        if (activeRetireQueued > currentHW) {
                            statRetireHighWater.store(activeRetireQueued, std::memory_order_relaxed);
                        }
                    }
                }
            }
            if (eraseBacking) {
                droppedBacking = std::move(it->second);
                table.erase(it);
            }
        }
        droppedDesc.reset();
        droppedBacking.reset();
        if (externalViolation) {
            outbox.signalExternalViolation();
        } else {
            outbox.wakeOutsideLock(shouldWake);
        }
    }

    // -- End of session --------------------------------------------------------------------

    void finish()
    {
        channel->close();

        for (const auto& cls : classStates) {
            setClassStarved(*cls, false);
        }

        if (endReason == GraphicsSessionEndReason::CleanGoodbye && endSet && canWrite) {
            for (GrantRecord* const rec : allGrantRecords) {
                if (rec->active && !rec->published && rec->grantSequence > peerGrantsReceived) {
                    (void)shared->broker.releaseLease(rec->leaseId, rec->generation, peerId, epoch);
                    releaseGrantRecord(rec);
                }
            }
            for (auto& [setId, setRec] : bufferSets) {
                (void)setId;
                for (auto& slot : setRec->slots) {
                    if (slot->active && !slot->published && slot->grantSequence > peerGrantsReceived) {
                        (void)shared->broker.releaseLease(slot->leaseId, slot->generation, peerId, epoch);
                        fixedGrantsByLease.erase(slot->leaseId);
                        slot->active = false;
                        slot->leaseId = 0U;
                    }
                }
            }
        }

        for (auto& [setId, setRec] : bufferSets) {
            (void)setRec;
            (void)shared->broker.releaseBufferSet(setId, peerId, epoch);
        }
        bufferSets.clear();
        drainingBufferSets.clear();
        fixedGrantsByLease.clear();

        for (GrantRecord* const rec : allGrantRecords) {
            if (rec->active) {
                releaseGrantRecord(rec);
            }
        }
        for (const auto& cls : classStates) {
            cls->outstanding = 0U;
        }
        syncHasUnusedGrants();

        bool clean = false;
        if (endReason == GraphicsSessionEndReason::CleanGoodbye && endSet) {
            const auto closed = shared->broker.closeEpoch(peerId, epoch);
            if (closed) {
                clean = true;
            } else {
                endReason = GraphicsSessionEndReason::LeftoverLeases;
                endDetail = leaseErrorText(closed.error());
            }
        }
        if (!endSet) {
            endReason = closedReason();
        }
        if (!clean) {
            // EOF alone proves nothing: backings stay charged and quarantined until the process is proven dead.
            (void)shared->broker.markEpochDisconnectedUncertain(peerId, epoch);
        }
        {
            std::lock_guard<std::mutex> lock(readerMutex);
            readerLeases.clear();
        }
        std::vector<ClassOp> abandoned;
        {
            std::lock_guard<std::mutex> lock(classControlMutex);
            ended.store(true, std::memory_order_release);
            abandoned.swap(pendingClassOps);
        }
        for (const auto& entry : abandoned) reportClassControl(classControlResult(entry));
        for (const auto& cls : classStates) {
            if (!cls->retirePending) continue;
            reportRetireResult(cls->bytes, cls->alignment, cls->retireRevision,
                GraphicsClassControlOutcome::Closed, GraphicsClassControlReason::EpochClosed);
            for (const std::uint64_t revision : cls->retireQueuedRevisions) {
                reportRetireResult(cls->bytes, cls->alignment, revision,
                    GraphicsClassControlOutcome::Closed, GraphicsClassControlReason::EpochClosed);
            }
            cls->retirePending = false;
            cls->retireQueuedRevisions.clear();
        }

        GraphicsSessionEvent event;
        event.kind = GraphicsSessionEvent::Kind::Ended;
        event.reason = endReason;
        event.protocolError = protocolError;
        event.detail = endDetail;
        emitEvent(std::move(event));

        if (clean) {
            process->cancelWait(); // nothing left to prove; let the watcher return
        }
        if (watcherThread.joinable()) {
            watcherThread.join(); // returns when the process exits or the wait is cancelled; no polling
        }
        if (!clean && process->hasExited()) {
            if (const auto proof = process->buildDeadEpochProof()) {
                if (shared->broker.declareEpochDead(peerId, epoch, *proof)) {
                    epochDead.store(true, std::memory_order_release);
                    GraphicsSessionEvent dead;
                    dead.kind = GraphicsSessionEvent::Kind::EpochDead;
                    dead.reason = endReason;
                    dead.protocolError = protocolError;
                    const auto status = process->exitStatus();
                    dead.exitCodeKnown = status && status->exitCode.has_value();
                    dead.exitCode = dead.exitCodeKnown ? *status->exitCode : 0;
                    emitEvent(std::move(dead));
                }
            }
        }
        finished.store(true, std::memory_order_release);
    }
};

GraphicsFramePlaneHostSession::GraphicsFramePlaneHostSession(std::unique_ptr<Impl> impl) noexcept
    : m_impl(std::move(impl))
{
}

GraphicsFramePlaneHostSession::~GraphicsFramePlaneHostSession()
{
    if (m_impl) {
        m_impl->requestStop();
        m_impl->joinThreads();
    }
}

GraphicsPeerId GraphicsFramePlaneHostSession::peerId() const noexcept { return m_impl->peerId; }
GraphicsConnectionEpoch GraphicsFramePlaneHostSession::epoch() const noexcept { return m_impl->epoch; }
GraphicsPeerRole GraphicsFramePlaneHostSession::role() const noexcept { return m_impl->role; }
const GraphicsPeerProcess& GraphicsFramePlaneHostSession::peerProcess() const noexcept { return *m_impl->process; }
bool GraphicsFramePlaneHostSession::hasEnded() const noexcept { return m_impl->ended.load(std::memory_order_acquire); }
bool GraphicsFramePlaneHostSession::isEpochDead() const noexcept { return m_impl->epochDead.load(std::memory_order_acquire); }
std::uint64_t GraphicsFramePlaneHostSession::submitClassControl(const Span<const GraphicsClassControlOp> ops)
{
    return m_impl->submitClassControl(ops);
}

std::optional<GraphicsClassControlSnapshot> GraphicsFramePlaneHostSession::classSnapshot(
    const std::size_t bytes, const std::size_t alignment) const
{
    return m_impl->classSnapshot(bytes, alignment);
}

std::vector<GraphicsBufferSetSnapshot> GraphicsFramePlaneHostSession::bufferSetSnapshots() const
{
    return m_impl->bufferSetSnapshots();
}

std::optional<GraphicsEngineStats> GraphicsFramePlaneHostSession::globalArenaStats() const
{
    return m_impl->shared->broker.globalArenaStats();
}

bool GraphicsFramePlaneHostSession::prepareClasses(const Span<const GraphicsBackingClass> classes)
{
    return m_impl->queuePositiveTargets(classes, false);
}

bool GraphicsFramePlaneHostSession::setClassTargets(const Span<const GraphicsBackingClass> classes)
{
    return m_impl->queuePositiveTargets(classes, true);
}

bool GraphicsFramePlaneHostSession::refuseClass(
    const std::size_t bytes, const std::size_t alignment, const PlaneText& reason)
{
    return m_impl->refuseClass(bytes, alignment, reason);
}

void GraphicsFramePlaneHostSession::close() noexcept { m_impl->requestClose(); }

GraphicsOfferResult GraphicsFramePlaneHostSession::offerFrames(
    const Span<const GraphicsFrame> frames,
    const Span<const std::uint8_t> correlation,
    GraphicsHostMaterializer* const materializer)
{
    return m_impl->offerFrames(frames, correlation, materializer);
}

GraphicsOfferResult GraphicsFramePlaneHostSession::offerFrame(
    const GraphicsFrame& frame,
    const Span<const std::uint8_t> correlation,
    GraphicsHostMaterializer* const materializer)
{
    return m_impl->offerFrames(Span<const GraphicsFrame>(&frame, 1U), correlation, materializer);
}

std::size_t GraphicsFramePlaneHostSession::liveOffers() const noexcept
{
    return static_cast<std::size_t>(
        m_impl->statOffers.load(std::memory_order_acquire) - m_impl->statOffersReleased.load(std::memory_order_acquire));
}

GraphicsFramePlaneStats GraphicsFramePlaneHostSession::stats() const
{
    GraphicsFramePlaneStats stats;
    stats.installs = m_impl->statInstalls.load(std::memory_order_relaxed);
    stats.retires = m_impl->statRetires.load(std::memory_order_relaxed);
    stats.grants = m_impl->statGrants.load(std::memory_order_relaxed);
    stats.creditRequests = m_impl->statCreditRequests.load(std::memory_order_relaxed);
    stats.reclaims = m_impl->statReclaims.load(std::memory_order_relaxed);
    stats.frames = m_impl->statFrames.load(std::memory_order_relaxed);
    stats.releases = m_impl->statReleases.load(std::memory_order_relaxed);
    stats.offers = m_impl->statOffers.load(std::memory_order_relaxed);
    stats.offersReleased = m_impl->statOffersReleased.load(std::memory_order_relaxed);
    stats.writersSealed = m_impl->statWritersSealed.load(std::memory_order_relaxed);
    stats.transactions = m_impl->statTransactions.load(std::memory_order_relaxed);
    stats.transactionReaderRefs = m_impl->statTransactionReaderRefs.load(std::memory_order_relaxed);
    stats.transactionPublishedRefs = m_impl->statTransactionPublishedRefs.load(std::memory_order_relaxed);
    stats.retireHighWater = m_impl->statRetireHighWater.load(std::memory_order_relaxed);
    stats.retiredCredits = m_impl->statRetiredCredits.load(std::memory_order_relaxed);
    stats.retiredBytes = m_impl->statRetiredBytes.load(std::memory_order_relaxed);
    stats.retirePending = m_impl->statRetirePending.load(std::memory_order_relaxed);
    stats.contentPoolFallbacks = m_impl->framePool->stats().fallbacks;
    return stats;
}

void HostShared::onBackingFreedThunk(void* const ctx, const GraphicsFreedBacking freed) noexcept
{
    static_cast<HostShared*>(ctx)->onBackingFreed(freed);
}

void HostShared::onBackingFreed(const GraphicsFreedBacking& freed) const noexcept
{
    FRAMEPLANE_TEST_PROBE(Freed);
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    GraphicsFramePlaneTestProbe::waitFreedObserverGate(freed.peerId);
#endif
    if (stopping.load(std::memory_order_acquire)) return;
    // A backing that no peer has installed names no peer; its memory counts all the same.
    for (const auto& session : roster()) {
        GraphicsFramePlaneHostSession::Impl& impl = *session->m_impl;
        if (freed.peerId != 0U && freed.epoch != 0U && impl.peerId == freed.peerId && impl.epoch == freed.epoch) {
            impl.enqueueRetire(freed.allocationId);
        }
        if (impl.canWrite && !impl.ended.load(std::memory_order_acquire)
            && !impl.memoryFreedPending.exchange(true, std::memory_order_acq_rel)) {
            impl.channel->wakeDuplex();
        }
    }
}

void HostShared::onCapacityAvailableThunk(void* const ctx) noexcept
{
    static_cast<HostShared*>(ctx)->onCapacityAvailable();
}

void HostShared::onCapacityAvailable() const noexcept
{
    if (stopping.load(std::memory_order_acquire)) return;
    capacityRevision.fetch_add(1, std::memory_order_release);
    for (const auto& session : roster()) {
        GraphicsFramePlaneHostSession::Impl& impl = *session->m_impl;
        if (impl.canWrite && !impl.ended.load(std::memory_order_acquire)
            && (impl.hasRetryEligible.load(std::memory_order_acquire) || impl.hasAnyStarved.load(std::memory_order_acquire)
                || impl.retireDebt.load(std::memory_order_acquire))) {
            impl.topUpPending.store(true, std::memory_order_release);
            impl.channel->wakeDuplex();
        }
    }
}

void HostShared::onBudgetEventThunk(void* ctx, const graphics_backend_detail::BrokerBudgetEvent& event) noexcept
{
    static_cast<HostShared*>(ctx)->onBudgetEvent(event);
}

void HostShared::onBudgetEvent(const graphics_backend_detail::BrokerBudgetEvent& event) noexcept
{
    // Query the live excess before budgetEventMutex: the arena lock is never nested under it.
    // A reclaim event whose excess already settled to a positive target (the arena trim or a
    // racing free got there first) is a recovery, not new pressure.
    std::size_t excess = 0U;
    std::optional<std::size_t> target;
    if (event.reclaimNeeded) {
        excess = broker.reclaimExcessBytes();
        target = broker.reclaimTargetBytes();
    }
    const bool settled = event.reclaimNeeded && excess == 0U && target.has_value() && *target > 0U;
    std::lock_guard<std::mutex> lock(budgetEventMutex);
    if (event.revision <= budgetRevision || stopping.load(std::memory_order_acquire)) return;
    budgetRevision = event.revision;
    if (event.reclaimNeeded || event.capacityAvailable
        || event.state == graphics_backend_detail::BudgetAdmissionState::Admissible) {
        lastBudgetEvent = event;
    }
    if (event.reclaimNeeded && !settled) {
        pressureActive.store(true, std::memory_order_release);
        for (const auto& session : roster()) {
            auto& impl = *session->m_impl;
            if (impl.canWrite && !impl.ended.load(std::memory_order_acquire)) {
                if (callbacks.onResourceObservation) impl.budgetObservationPending.store(true, std::memory_order_release);
                if (excess > 0U) {
                    if (impl.hasUnusedGrants.load(std::memory_order_acquire))
                        impl.pressureReclaimPending.store(true, std::memory_order_release);
                    // Free the idle backings already cached, and keep freeing the ones Reclaim
                    // returns while pressure lasts, bounded by the same excess in the broker.
                    impl.retireDebt.store(true, std::memory_order_release);
                }
                impl.topUpPending.store(true, std::memory_order_release);
                impl.channel->wakeDuplex();
            }
        }
    } else if (settled || event.capacityAvailable || event.state == graphics_backend_detail::BudgetAdmissionState::Admissible) {
        pressureActive.store(false, std::memory_order_release);
        capacityRevision.fetch_add(1, std::memory_order_release);
        for (const auto& session : roster()) {
            auto& impl = *session->m_impl;
            if (impl.canWrite && !impl.ended.load(std::memory_order_acquire)) {
                if (callbacks.onResourceObservation) impl.budgetObservationPending.store(true, std::memory_order_release);
                impl.pressureRecoveryPending.store(true, std::memory_order_release);
                impl.topUpPending.store(true, std::memory_order_release);
                impl.channel->wakeDuplex();
            }
        }
    }
}

bool HostShared::refreshPressureActive() noexcept
{
    if (!pressureActive.load(std::memory_order_acquire)) return false;
    std::uint64_t revision = 0U;
    {
        std::lock_guard<std::mutex> lock(budgetEventMutex);
        revision = budgetRevision;
    }
    if (broker.reclaimExcessBytes() != 0U || stopping.load(std::memory_order_acquire))
        return pressureActive.load(std::memory_order_acquire);
    const auto target = broker.reclaimTargetBytes();
    // No positive target (legacy unbounded pressure) is cleared only by a recovery event.
    if (!target.has_value() || *target == 0U) return true;
    std::lock_guard<std::mutex> lock(budgetEventMutex);
    if (budgetRevision != revision || !pressureActive.exchange(false, std::memory_order_acq_rel))
        return pressureActive.load(std::memory_order_acquire);
    capacityRevision.fetch_add(1, std::memory_order_release);
    for (const auto& session : roster()) {
        auto& impl = *session->m_impl;
        if (impl.canWrite && !impl.ended.load(std::memory_order_acquire)) {
            if (callbacks.onResourceObservation) impl.budgetObservationPending.store(true, std::memory_order_release);
            impl.pressureRecoveryPending.store(true, std::memory_order_release);
            impl.topUpPending.store(true, std::memory_order_release);
            impl.channel->wakeDuplex();
        }
    }
    return false;
}

void HostShared::onReclaimNeededThunk(void* const ctx, const GraphicsReclaimRequest request) noexcept
{
    static_cast<HostShared*>(ctx)->onReclaimNeeded(request);
}

void HostShared::onFixedSlotReturnedThunk(void* const ctx, const GraphicsBufferSetReturnedSlot returned) noexcept
{
    static_cast<HostShared*>(ctx)->onFixedSlotReturned(returned);
}

void HostShared::onFixedSlotReturned(const GraphicsBufferSetReturnedSlot& returned) const noexcept
{
    if (stopping.load(std::memory_order_acquire) || returned.peerId == 0U || returned.epoch == 0U
        || returned.setId == 0U) {
        return;
    }
    for (const auto& session : roster()) {
        GraphicsFramePlaneHostSession::Impl& impl = *session->m_impl;
        if (impl.peerId == returned.peerId && impl.epoch == returned.epoch
            && impl.canWrite && !impl.ended.load(std::memory_order_acquire)) {
            {
                std::lock_guard<std::mutex> lock(impl.fixedRegrantMutex);
                impl.pendingFixedRegrants.emplace_back(returned.setId, returned.slotIndex);
            }
            impl.fixedRegrantPending.store(true, std::memory_order_release);
            impl.channel->wakeDuplex();
            break;
        }
    }
}

void HostShared::onReclaimNeeded(const GraphicsReclaimRequest& request) const noexcept
{
    if (stopping.load(std::memory_order_acquire) || request.peerId == 0U || request.epoch == 0U) return;
    const auto live = roster();
    bool requesterStarved = false;
    for (const auto& session : live) {
        const GraphicsFramePlaneHostSession::Impl& impl = *session->m_impl;
        if (impl.peerId == request.peerId && impl.epoch == request.epoch) {
            requesterStarved = impl.hasAnyStarved.load(std::memory_order_acquire);
            break;
        }
    }
    if (!requesterStarved) return;

    for (const auto& session : live) {
        GraphicsFramePlaneHostSession::Impl& impl = *session->m_impl;
        if (impl.canWrite && !impl.ended.load(std::memory_order_acquire)
            && !(impl.peerId == request.peerId && impl.epoch == request.epoch)
            && impl.hasUnusedGrants.load(std::memory_order_acquire)) {
            impl.reclaimPending.store(true, std::memory_order_release);
            impl.channel->wakeDuplex();
        }
    }
}

// ---------------------------------------------------------------------------
// GraphicsFramePlaneHost
// ---------------------------------------------------------------------------

GraphicsBrokerResult<std::unique_ptr<GraphicsFramePlaneHost>> GraphicsFramePlaneHost::create(
    GraphicsSharedBroker& broker,
    GraphicsFramePlaneHostCallbacks callbacks,
    PlaneText* error)
{
    auto shared = std::make_shared<HostShared>(broker, std::move(callbacks));
    auto registered = broker.setBackingFreedCallback(GraphicsSharedBroker::BackingFreedCallback{
        shared,
        &HostShared::onBackingFreedThunk});
    if (!registered) {
        if (error) {
            *error = (registered.error() == GraphicsLeaseError::CallbackAlreadySet)
                ? GE_PLANE_TEXT("Broker already has a backing-freed callback registered.")
                : detail::formatText("Broker rejected backing-freed callback registration (%1).", static_cast<int>(registered.error()));
        }
        return registered.error();
    }
    auto capRegistered = broker.setCapacityAvailableCallback(GraphicsSharedBroker::CapacityAvailableCallback{
        shared,
        &HostShared::onCapacityAvailableThunk});
    if (!capRegistered) {
        if (error) {
            *error = detail::formatText("Broker rejected capacity-available callback registration (%1).", static_cast<int>(capRegistered.error()));
        }
        return capRegistered.error();
    }
    auto reclaimRegistered = broker.setReclaimNeededCallback(GraphicsSharedBroker::ReclaimNeededCallback{
        shared,
        &HostShared::onReclaimNeededThunk});
    if (!reclaimRegistered) {
        if (error) {
            *error = detail::formatText("Broker rejected reclaim-needed callback registration (%1).", static_cast<int>(reclaimRegistered.error()));
        }
        return reclaimRegistered.error();
    }
    auto budgetRegistered = broker.setBudgetReclaimCallback(GraphicsSharedBroker::BudgetReclaimCallback{
        shared, &HostShared::onBudgetEventThunk});
    if (!budgetRegistered) {
        if (error) *error = detail::formatText("Broker rejected budget callback registration (%1).", static_cast<int>(budgetRegistered.error()));
        return budgetRegistered.error();
    }
    auto fixedReturnedRegistered = broker.setFixedSlotReturnedCallback(GraphicsSharedBroker::FixedSlotReturnedCallback{
        shared, &HostShared::onFixedSlotReturnedThunk});
    if (!fixedReturnedRegistered) {
        if (error) *error = detail::formatText("Broker rejected fixed-slot callback registration (%1).", static_cast<int>(fixedReturnedRegistered.error()));
        return fixedReturnedRegistered.error();
    }
    return std::unique_ptr<GraphicsFramePlaneHost>(new GraphicsFramePlaneHost(
        broker,
        std::move(shared),
        std::move(registered).value(),
        std::move(capRegistered).value(),
        std::move(reclaimRegistered).value(),
        std::move(budgetRegistered).value(),
        std::move(fixedReturnedRegistered).value()));
}

GraphicsFramePlaneHost::GraphicsFramePlaneHost(
    GraphicsSharedBroker& broker,
    std::shared_ptr<HostShared> shared,
    GraphicsSharedBroker::BackingFreedRegistration freedRegistration,
    GraphicsSharedBroker::CapacityAvailableRegistration capacityRegistration,
    GraphicsSharedBroker::ReclaimNeededRegistration reclaimRegistration,
    GraphicsSharedBroker::CallbackRegistration budgetRegistration,
    GraphicsSharedBroker::CallbackRegistration fixedSlotReturnedRegistration) noexcept
    : m_broker(broker)
    , m_shared(std::move(shared))
    , m_freedRegistration(std::move(freedRegistration))
    , m_capacityRegistration(std::move(capacityRegistration))
    , m_reclaimRegistration(std::move(reclaimRegistration))
    , m_budgetRegistration(std::move(budgetRegistration))
    , m_fixedSlotReturnedRegistration(std::move(fixedSlotReturnedRegistration))
{
}

GraphicsFramePlaneHost::~GraphicsFramePlaneHost()
{
    shutdown();
}

std::size_t GraphicsFramePlaneHost::sessionCount() const
{
    return m_shared->roster().size();
}

void GraphicsFramePlaneHost::shutdown() noexcept
{
    if (!m_shared) return;
    std::shared_ptr<const HostShared::SessionList> sessions;
    {
        std::lock_guard<std::mutex> lock(m_shared->mutex);
        m_shared->stopping.store(true, std::memory_order_release);
        sessions = std::atomic_exchange_explicit(&m_shared->m_roster, m_shared->emptyRoster, std::memory_order_acq_rel);
    }
    m_freedRegistration.unregister();
    m_capacityRegistration.unregister();
    m_reclaimRegistration.unregister();
    m_budgetRegistration.unregister();
    m_fixedSlotReturnedRegistration.unregister();
    for (const auto& session : *sessions) {
        session->m_impl->requestStop();
    }
    for (const auto& session : *sessions) {
        session->m_impl->joinThreads();
    }
}

namespace {

/** True when invitation classes fit the per-epoch bounds of kMaxBackingClasses shapes and kMaxWriterSlots writer slots. */
[[nodiscard]] bool invitationClassesWithinBounds(const std::vector<GraphicsBackingClass>& classes) noexcept
{
    if (classes.size() > kMaxBackingClasses) return false;
    std::size_t total = 0U;
    for (const GraphicsBackingClass& cls : classes) {
        if (cls.slotCount > kMaxWriterSlots - total) return false;
        total += cls.slotCount;
    }
    return true;
}

} // namespace

std::unique_ptr<GraphicsPeerInvitation> GraphicsFramePlaneHost::createProducerInvitation(
    const GraphicsPeerId peerId,
    const GraphicsProducer& producer,
    std::vector<GraphicsBackingClass> classes,
    PlaneText* error)
{
    if (peerId == 0U || !producer.isActive()) {
        if (error) *error = GE_PLANE_TEXT("Invalid producer invitation parameters.");
        return nullptr;
    }
    if (!invitationClassesWithinBounds(classes)) {
        if (error) *error = GE_PLANE_TEXT("Invitation classes exceed the per-epoch metadata bounds.");
        return nullptr;
    }
    std::array<std::uint8_t, kNonceBytes> nonce{};
    if (!generateNonce128(nonce, error)) {
        return nullptr;
    }
    auto channel = PlaneChannel::createHost(error);
    if (!channel) {
        return nullptr;
    }
    return std::unique_ptr<GraphicsPeerInvitation>(new GraphicsPeerInvitation(
        std::move(channel), peerId, GraphicsPeerRole::Producer, &producer, std::move(classes), nonce, false));
}

std::unique_ptr<GraphicsPeerInvitation> GraphicsFramePlaneHost::createReadWriteInvitation(
    const GraphicsPeerId peerId,
    const GraphicsProducer& producer,
    std::vector<GraphicsBackingClass> classes,
    PlaneText* error)
{
    if (peerId == 0U || !producer.isActive()) {
        if (error) *error = GE_PLANE_TEXT("Invalid read-write invitation parameters.");
        return nullptr;
    }
    if (!invitationClassesWithinBounds(classes)) {
        if (error) *error = GE_PLANE_TEXT("Invitation classes exceed the per-epoch metadata bounds.");
        return nullptr;
    }
    std::array<std::uint8_t, kNonceBytes> nonce{};
    if (!generateNonce128(nonce, error)) {
        return nullptr;
    }
    auto channel = PlaneChannel::createHost(error);
    if (!channel) {
        return nullptr;
    }
    return std::unique_ptr<GraphicsPeerInvitation>(new GraphicsPeerInvitation(
        std::move(channel), peerId, GraphicsPeerRole::ReadWrite, &producer, std::move(classes), nonce, false));
}

std::unique_ptr<GraphicsPeerInvitation> GraphicsFramePlaneHost::createReaderInvitation(
    const GraphicsPeerId peerId,
    PlaneText* error)
{
    return createReaderInvitationImpl(peerId, true, error);
}

std::unique_ptr<GraphicsPeerInvitation> GraphicsFramePlaneHost::createOfferedReaderInvitation(
    const GraphicsPeerId peerId,
    PlaneText* error)
{
    return createReaderInvitationImpl(peerId, false, error);
}

std::unique_ptr<GraphicsPeerInvitation> GraphicsFramePlaneHost::createReaderInvitationImpl(
    const GraphicsPeerId peerId,
    const bool broadcast,
    PlaneText* error)
{
    if (peerId == 0U) {
        if (error) *error = GE_PLANE_TEXT("Invalid reader peer id.");
        return nullptr;
    }
    std::array<std::uint8_t, kNonceBytes> nonce{};
    if (!generateNonce128(nonce, error)) {
        return nullptr;
    }
    auto channel = PlaneChannel::createHost(error);
    if (!channel) {
        return nullptr;
    }
    return std::unique_ptr<GraphicsPeerInvitation>(new GraphicsPeerInvitation(
        std::move(channel), peerId, GraphicsPeerRole::Reader, nullptr, {}, nonce, broadcast));
}

GraphicsPeerAcceptResult GraphicsFramePlaneHost::accept(
    GraphicsPeerInvitation& invitation,
    const std::uint64_t expectedPid,
    const int timeoutMs)
{
    if (invitation.m_consumed || !invitation.m_channel) {
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::InvitationConsumed,
            GE_PLANE_TEXT("Invitation has already been consumed.")};
    }
    if (expectedPid == 0U) {
        invitation.consume();
        auto channel = std::move(invitation.m_channel);
        return rejectAndClose(
            channel.get(),
            GraphicsPeerRejectReason::ProcessIdMismatch,
            GE_PLANE_TEXT("Expected peer process id cannot be zero."));
    }

    PlaneText waitError;
    if (!invitation.m_channel->waitForPeer(static_cast<std::int64_t>(expectedPid), timeoutMs, &waitError)) {
        invitation.consume();
        invitation.m_channel->close();
        invitation.m_channel.reset();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            (waitError.size() == 0) ? GE_PLANE_TEXT("Peer failed to connect.") : waitError};
    }

    PlaneText pinError;
    auto pinned = GraphicsPeerProcess::pin(expectedPid, &pinError);
    if (!pinned) {
        invitation.consume();
        invitation.m_channel->close();
        invitation.m_channel.reset();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            (pinError.size() == 0) ? GE_PLANE_TEXT("Failed to pin peer process.") : pinError};
    }
    return handshake(invitation, std::move(pinned).value(), timeoutMs);
}

GraphicsPeerAcceptResult GraphicsFramePlaneHost::accept(
    GraphicsPeerInvitation& invitation,
    std::unique_ptr<GraphicsPeerProcess> pinnedProcess,
    const int timeoutMs)
{
    if (invitation.m_consumed || !invitation.m_channel) {
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::InvitationConsumed,
            GE_PLANE_TEXT("Invitation has already been consumed.")};
    }
    if (!pinnedProcess || pinnedProcess->osProcessId() == 0U) {
        invitation.consume();
        auto channel = std::move(invitation.m_channel);
        return rejectAndClose(
            channel.get(),
            GraphicsPeerRejectReason::ProcessIdMismatch,
            GE_PLANE_TEXT("Pinned peer process is invalid."));
    }

    PlaneText waitError;
    if (!invitation.m_channel->waitForPeer(static_cast<std::int64_t>(pinnedProcess->osProcessId()), timeoutMs, &waitError)) {
        invitation.consume();
        invitation.m_channel->close();
        invitation.m_channel.reset();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            (waitError.size() == 0) ? GE_PLANE_TEXT("Peer failed to connect.") : waitError};
    }
    return handshake(invitation, std::move(pinnedProcess), timeoutMs);
}

GraphicsPeerAcceptResult GraphicsFramePlaneHost::handshake(
    GraphicsPeerInvitation& invitation,
    std::unique_ptr<GraphicsPeerProcess> pinnedProcess,
    const int timeoutMs)
{
    // Finished sessions are pruned here, on a caller thread, so a join never runs on a session thread.
    {
        std::vector<std::shared_ptr<GraphicsFramePlaneHostSession>> finishedSessions;
        {
            std::lock_guard<std::mutex> lock(m_shared->mutex);
            auto sessions = std::make_shared<HostShared::SessionList>(m_shared->roster().copy());
            for (auto it = sessions->begin(); it != sessions->end();) {
                if ((*it)->m_impl->finished.load(std::memory_order_acquire)) {
                    finishedSessions.push_back(std::move(*it));
                    it = sessions->erase(it);
                } else {
                    ++it;
                }
            }
            std::shared_ptr<const HostShared::SessionList> published = std::move(sessions);
            std::atomic_store_explicit(&m_shared->m_roster, std::move(published), std::memory_order_release);
        }
        for (const auto& session : finishedSessions) {
            session->m_impl->joinThreads();
        }
    }

    std::unique_ptr<PlaneChannel> channel = std::move(invitation.m_channel);

    PlaneChannel::Message message;
    PlaneText rxError;
    const auto rxStatus = channel->receive(&message, timeoutMs, &rxError);
    if (rxStatus == PlaneChannel::ReceiveStatus::Timeout) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::Timeout, GE_PLANE_TEXT("Timed out waiting for Hello."));
    }
    if (rxStatus != PlaneChannel::ReceiveStatus::Message) {
        invitation.consume();
        channel->close();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            (rxError.size() == 0) ? GE_PLANE_TEXT("Channel closed before Hello.") : rxError};
    }
    if (message.descriptor.has_value()) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::InvalidMessage,
            GE_PLANE_TEXT("Hello cannot attach a region descriptor."));
    }

    HelloMessage hello;
    if (!decodeHello(message.payload, &hello)) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::InvalidMessage, GE_PLANE_TEXT("Invalid Hello message."));
    }
    if (hello.magic != kProtocolMagic) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BadMagic, GE_PLANE_TEXT("Hello magic does not match."));
    }
    if (hello.protocolVersion != kProtocolVersion) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::VersionMismatch, GE_PLANE_TEXT("Unsupported protocol version."));
    }
    if (!constantTimeEqual16(hello.nonce, invitation.m_nonce)) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BadNonce, GE_PLANE_TEXT("Nonce verification failed."));
    }
    if (hello.role != invitation.m_role) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::RoleMismatch, GE_PLANE_TEXT("Peer role does not match invitation."));
    }
    if (hello.osProcessId != pinnedProcess->osProcessId()) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::ProcessIdMismatch,
            GE_PLANE_TEXT("Hello process id does not match pinned peer process."));
    }

    // Single-use nonce consumed before epoch allocation and broker registration.
    invitation.consume();

    const auto epochRes = m_broker.allocateEpoch();
    if (!epochRes) {
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BrokerRejected,
            detail::formatText("Broker rejected epoch allocation (%1).", static_cast<int>(epochRes.error())));
    }
    const GraphicsConnectionEpoch epoch = epochRes.value();
    GraphicsBrokerResult<void> registered(GraphicsLeaseError::InvalidInput);
    if (roleCanWrite(invitation.m_role)) {
        if (!invitation.m_producer) {
            return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BrokerRejected, GE_PLANE_TEXT("Producer handle is null."));
        }
        registered = m_broker.registerPeer(invitation.m_peerId, epoch, *invitation.m_producer, invitation.m_classes);
    } else {
        registered = m_broker.registerReaderPeer(invitation.m_peerId, epoch);
    }
    if (!registered) {
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BrokerRejected,
            detail::formatText("Broker rejected peer registration (%1).", static_cast<int>(registered.error())));
    }

    WelcomeMessage welcome;
    welcome.peerId = invitation.m_peerId;
    welcome.epoch = epoch;
    welcome.domainId = (std::uint64_t{1} << 63U) | gNextSessionDomainId.fetch_add(1U, std::memory_order_relaxed);
    if (roleCanWrite(invitation.m_role)) {
        welcome.classes = invitation.m_classes;
    }

    PlaneText sendError;
    if (!channel->send(encodeWelcome(welcome), &sendError)) {
        (void)m_broker.markEpochDisconnectedUncertain(invitation.m_peerId, epoch);
        if (const auto proof = pinnedProcess->buildDeadEpochProof()) {
            (void)m_broker.declareEpochDead(invitation.m_peerId, epoch, *proof);
        }
        channel->close();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            (sendError.size() == 0) ? GE_PLANE_TEXT("Failed to send Welcome.") : sendError};
    }

    auto impl = std::make_unique<GraphicsFramePlaneHostSession::Impl>(
        m_shared, invitation.m_peerId, epoch, invitation.m_role, std::move(welcome.classes),
        std::move(channel), std::move(pinnedProcess), invitation.m_broadcast);
    std::shared_ptr<GraphicsFramePlaneHostSession> session(new GraphicsFramePlaneHostSession(std::move(impl)));
    {
        std::lock_guard<std::mutex> lock(m_shared->mutex);
        if (m_shared->stopping.load(std::memory_order_acquire)) {
            return GraphicsPeerAcceptResult{nullptr, GraphicsPeerRejectReason::ChannelError,
                GE_PLANE_TEXT("Host is shutting down.")};
        }
        auto sessions = std::make_shared<HostShared::SessionList>(m_shared->roster().copy());
        sessions->push_back(session);
        std::shared_ptr<const HostShared::SessionList> published = std::move(sessions);
        std::atomic_store_explicit(&m_shared->m_roster, std::move(published), std::memory_order_release);
        session->m_impl->start();
    }
    return GraphicsPeerAcceptResult{std::move(session), GraphicsPeerRejectReason::None, {}};
}

} // namespace GraphicsFramePlane
