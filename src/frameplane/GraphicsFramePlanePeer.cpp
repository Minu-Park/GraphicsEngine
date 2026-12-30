#include "frameplane/GraphicsFramePlanePeer.h"

#include "backend/GraphicsSharedAllocation.h"
#include "frameplane/GraphicsFramePlaneOutbox.h"
#include "frameplane/GraphicsFramePlaneStorage.h"
#include "backend/GraphicsFramePlaneTestProbe.h"
#include "frameplane/GraphicsFrameWire.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace GraphicsFramePlane {

namespace {

constexpr int kReceiveSliceMs = 60000;
constexpr int kGracefulGoodbyeTimeoutMs = 5000;
// Warm growth uses the initial allocation retry cadence; fast replies cannot bypass it.
constexpr auto kWarmDemandInterval = std::chrono::milliseconds(250);
constexpr std::uint64_t kWarmDemandPending = 1U;
static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<bool>::is_always_lock_free,
    "Warm demand signaling must be lock-free.");
// A failed reserve() asks the host for a credit; at most one request per class per interval goes out.
constexpr std::int64_t kMinCreditRequestIntervalNs = 1000000;
// Producer frames are bounded by granted credits; the headroom covers slots still returning on a releasing thread.
constexpr std::size_t kProducerContentPoolHeadroom = 2U;
// Bounded one-shot ClassRetired replies: declared classes plus Host-only inactive fences, with completion slack.
constexpr std::size_t kMaxClassRetiredReplies = 2U * kMaxBackingClasses + 16U;
// Peer-local high-bit namespace so admission domainIds never collide across hosts, sessions, or local GraphicsEngines.
std::atomic<std::uint64_t> gNextPeerSessionDomainId{1U};

[[nodiscard]] PlaneText failureText(const PlaneChannel::IpcFailure& failure)
{
    if (!failure.operation) return {};
    if (failure.nativeCode == 0U) return detail::textFromUtf8(failure.operation);
    return detail::formatText("%1 (%2)", detail::textFromUtf8(failure.operation), failure.nativeCode);
}

std::uint64_t currentOsProcessId() noexcept
{
#ifdef _WIN32
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

[[nodiscard]] bool fitsSize(const std::uint64_t value) noexcept
{
    return value <= static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)());
}

[[nodiscard]] bool toLayout(
    const std::uint64_t mappedBytes,
    const std::uint64_t payloadOffset,
    const std::uint64_t payloadCapacity,
    const std::uint64_t alignment,
    GraphicsSharedAllocation::SharedLayout* out) noexcept
{
    if (!fitsSize(mappedBytes) || !fitsSize(payloadOffset) || !fitsSize(payloadCapacity) || !fitsSize(alignment)) {
        return false;
    }
    out->mappedBytes = static_cast<std::size_t>(mappedBytes);
    out->payloadOffset = static_cast<std::size_t>(payloadOffset);
    out->payloadCapacity = static_cast<std::size_t>(payloadCapacity);
    out->alignment = static_cast<std::size_t>(alignment);
    return true;
}

[[nodiscard]] bool sameLayout(
    const GraphicsSharedAllocation::SharedLayout& layout,
    const std::uint64_t mappedBytes,
    const std::uint64_t payloadOffset,
    const std::uint64_t payloadCapacity,
    const std::uint64_t alignment) noexcept
{
    return layout.mappedBytes == mappedBytes && layout.payloadOffset == payloadOffset
        && layout.payloadCapacity == payloadCapacity && layout.alignment == alignment;
}

class FrameScopeAllocator;

struct FrameScopePoolState final
{
    ~FrameScopePoolState()
    {
        for (void* const block : freeControlBlocks) {
            ::operator delete(block);
        }
        freeControlBlocks.clear();
        for (FrameScopeAllocator* const slot : freeSlots) {
            deleteSlot(slot);
        }
        freeSlots.clear();
    }

    static void deleteSlot(FrameScopeAllocator* slot) noexcept;

    std::mutex mutex;
    std::vector<FrameScopeAllocator*> freeSlots;
    std::vector<void*> freeControlBlocks;
    std::size_t controlBlockSize = 0;
    std::size_t maxCachedSlots = 64U;
    std::function<void()> onSlotReturned;
};

class FrameScopeAllocator final : public GraphicsFrameAllocator
{
public:
    void resetForCredit(
        GraphicsAllocationRef backingIn,
        const std::size_t sampleLimitIn,
        const std::uint64_t domainIdIn,
        std::weak_ptr<GraphicsBorrowAuthority> borrowAuthorityIn) noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_backing = std::move(backingIn);
        m_sampleLimit = sampleLimitIn;
        m_usedBytes = 0U;
        m_domainId = domainIdIn;
        m_borrowAuthority = std::move(borrowAuthorityIn);
    }

    void releaseBacking() noexcept
    {
        GraphicsAllocationRef dropped;
        std::weak_ptr<GraphicsBorrowAuthority> droppedAuthority;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            dropped = std::move(m_backing);
            droppedAuthority = std::move(m_borrowAuthority);
            m_sampleLimit = 0U;
            m_usedBytes = 0U;
        }
        droppedAuthority.reset();
        dropped = {};
    }

    [[nodiscard]] GraphicsResult<GraphicsAllocationSlice> allocate(
        const std::size_t bytes, const std::size_t alignment) noexcept override
    {
        if (bytes == 0U || alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
            return GraphicsFrameError::InvalidInput;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_backing || !m_backing->base()) {
            return GraphicsFrameError::Disconnected;
        }
        const auto baseAddr = reinterpret_cast<std::uintptr_t>(m_backing->base());
        const auto curAddr = baseAddr + static_cast<std::uintptr_t>(m_usedBytes);
        const std::size_t alignMask = alignment - 1U;
        const std::size_t misalignment = static_cast<std::size_t>(curAddr & alignMask);
        const std::size_t pad = (misalignment == 0U) ? 0U : (alignment - misalignment);
        if (pad > m_sampleLimit || m_usedBytes + pad > m_sampleLimit
            || bytes > m_sampleLimit - (m_usedBytes + pad)) {
            return GraphicsFrameError::Capacity;
        }
        const std::size_t offset = m_usedBytes + pad;
        if (offset > m_backing->capacity() || bytes > m_backing->capacity() - offset) {
            return GraphicsFrameError::Capacity;
        }
        m_usedBytes = offset + bytes;
        return GraphicsAllocationSlice{m_backing, offset, bytes};
    }

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(
        GraphicsAllocationOrigin, std::size_t, ExternalAllocationFactory, void*) noexcept override
    {
        return GraphicsFrameError::InvalidInput;
    }

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(const GraphicsAllocationRef&) noexcept override
    {
        return GraphicsFrameError::InvalidInput;
    }

    [[nodiscard]] GraphicsImportDecision classifyImport(const GraphicsAllocation& allocation) const noexcept override
    {
        if (allocation.state() != GraphicsAllocationState::Published) {
            return {GraphicsImportAction::Invalid, GraphicsMaterializeReason::NotCopied};
        }
        std::shared_ptr<GraphicsBorrowAuthority> authority;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            authority = m_borrowAuthority.lock();
        }
        if (authority && authority->authorizes(allocation)) {
            return {GraphicsImportAction::Admitted, GraphicsMaterializeReason::NotCopied};
        }
        return {GraphicsImportAction::Materialize, GraphicsMaterializeReason::NotShareable};
    }

    [[nodiscard]] bool isManaged() const noexcept override { return true; }
    [[nodiscard]] std::uint64_t domainId() const noexcept override { return m_domainId; }

private:
    mutable std::mutex m_mutex;
    GraphicsAllocationRef m_backing;
    std::weak_ptr<GraphicsBorrowAuthority> m_borrowAuthority;
    std::size_t m_sampleLimit = 0;
    std::size_t m_usedBytes = 0;
    std::uint64_t m_domainId = 0;
};

void FrameScopePoolState::deleteSlot(FrameScopeAllocator* const slot) noexcept
{
    delete slot;
}

/**
 * The context frames offered to a Reader are decoded in. It owns no storage and has no payload path of its own: every
 * sample of a decoded frame stays in the read-only mapping of an authorized Reader lease of this peer and epoch, and
 * anything else is refused. It is admitted by provenance, never by domain alone.
 */
class ReaderViewAllocator final : public GraphicsFrameAllocator
{
public:
    ReaderViewAllocator(const std::uint64_t domainIdIn, const GraphicsConnectionEpoch epochIn) noexcept
        : m_domainId(domainIdIn)
        , m_epoch(epochIn)
    {
    }

    [[nodiscard]] GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t, std::size_t) noexcept override
    {
        return GraphicsFrameError::Allocation; // a reader view has nowhere to write: no Local fallback
    }

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(
        GraphicsAllocationOrigin, std::size_t, ExternalAllocationFactory, void*) noexcept override
    {
        return GraphicsFrameError::InvalidInput;
    }

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(const GraphicsAllocationRef& allocation) noexcept override
    {
        if (!allocation || classifyImport(*allocation.get()).action != GraphicsImportAction::Admitted) {
            return GraphicsFrameError::InvalidInput;
        }
        return allocation;
    }

    [[nodiscard]] GraphicsImportDecision classifyImport(const GraphicsAllocation& allocation) const noexcept override
    {
        if (allocation.state() != GraphicsAllocationState::Published) return {GraphicsImportAction::Invalid, GraphicsMaterializeReason::NotCopied};
        const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(&allocation);
        if (shared != nullptr) {
            const GraphicsSharedProvenance& provenance = shared->provenance();
            if (provenance.kind == GraphicsSharedProvenance::Kind::PeerReadLease && provenance.issuerId == m_epoch
                && allocation.domainId() == m_domainId) {
                return {GraphicsImportAction::Admitted, GraphicsMaterializeReason::NotCopied};
            }
        }
        return {GraphicsImportAction::Materialize, GraphicsMaterializeReason::ForeignDomain};
    }

    [[nodiscard]] std::uint64_t domainId() const noexcept override { return m_domainId; }

private:
    std::uint64_t m_domainId = 0;
    GraphicsConnectionEpoch m_epoch = 0;
};

struct FrameScopeDeleter final
{
    std::shared_ptr<FrameScopePoolState> pool;

    void operator()(FrameScopeAllocator* const slot) const noexcept
    {
        if (!slot) return;
        slot->releaseBacking();
        bool returned = false;
        if (pool) {
            {
                std::lock_guard<std::mutex> lock(pool->mutex);
                if (pool->freeSlots.size() < pool->maxCachedSlots) {
                    pool->freeSlots.push_back(slot);
                    returned = true;
                }
            }
            if (!returned) {
                delete slot;
            }
            if (pool->onSlotReturned) {
                pool->onSlotReturned();
            }
        } else {
            delete slot;
        }
    }
};

template <class T>
class FrameScopeControlAllocator final
{
public:
    using value_type = T;

    explicit FrameScopeControlAllocator(std::shared_ptr<FrameScopePoolState> poolIn) noexcept
        : pool(std::move(poolIn))
    {
    }

    template <class U>
    FrameScopeControlAllocator(const FrameScopeControlAllocator<U>& other) noexcept
        : pool(other.pool)
    {
    }

    [[nodiscard]] T* allocate(const std::size_t n)
    {
        if (pool && n == 1U) {
            std::lock_guard<std::mutex> lock(pool->mutex);
            if (pool->controlBlockSize == 0U || pool->controlBlockSize == sizeof(T)) {
                pool->controlBlockSize = sizeof(T);
                if (!pool->freeControlBlocks.empty()) {
                    void* const ptr = pool->freeControlBlocks.back();
                    pool->freeControlBlocks.pop_back();
                    return static_cast<T*>(ptr);
                }
            }
        }
        return static_cast<T*>(::operator new(n * sizeof(T)));
    }

    void deallocate(T* const ptr, const std::size_t n) noexcept
    {
        if (pool && n == 1U) {
            std::lock_guard<std::mutex> lock(pool->mutex);
            if (pool->controlBlockSize == sizeof(T)
                && pool->freeControlBlocks.size() < pool->maxCachedSlots) {
                pool->freeControlBlocks.push_back(static_cast<void*>(ptr));
                return;
            }
        }
        ::operator delete(static_cast<void*>(ptr));
    }

    template <class U>
    bool operator==(const FrameScopeControlAllocator<U>& other) const noexcept
    {
        return pool == other.pool;
    }

    template <class U>
    bool operator!=(const FrameScopeControlAllocator<U>& other) const noexcept
    {
        return pool != other.pool;
    }

    std::shared_ptr<FrameScopePoolState> pool;
};

/** One byte range [begin, end) of a backing a Reader lease was offered, in payload offsets. */
struct TxnExtent final
{
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};

/** One distinct storage a publication transaction names: its role, lease identity and addressable range. */
struct TxnEntry final
{
    StorageRole role = StorageRole::Writer;
    GraphicsAllocationId allocationId = 0;
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
    /** The span allocation that stands for the entry: the credit a Writer entry seals. */
    const GraphicsAllocation* allocation = nullptr;
    const std::uint8_t* base = nullptr;
    std::size_t capacity = 0;
    /** Reader entries only: the offered extents of the lease, a slice of the transaction's extent scratch. */
    std::size_t extentBegin = 0;
    std::size_t extentCount = 0;
};

/** Maps a span to the table entry whose range holds it; a Reader entry holds only spans inside its offered extents. */
class TransactionLocator final : public GraphicsSampleLocator
{
public:
    TransactionLocator(const TxnEntry* const entries, const std::size_t count, const TxnExtent* const extents) noexcept
        : m_entries(entries)
        , m_count(count)
        , m_extents(extents)
    {
    }

    GraphicsResult<GraphicsStoragePlace> locate(
        const void* const data, const std::size_t bytes, const std::size_t alignment) const noexcept override
    {
        const auto* const target = static_cast<const std::uint8_t*>(data);
        if (m_entries == nullptr || alignment == 0U || (reinterpret_cast<std::uintptr_t>(target) % alignment) != 0U) {
            return GraphicsFrameError::InvalidInput;
        }
        for (std::size_t index = 0; index < m_count; ++index) {
            const TxnEntry& entry = m_entries[index];
            if (entry.base == nullptr || target < entry.base) continue;
            const auto offset = static_cast<std::size_t>(target - entry.base);
            if (offset > entry.capacity || bytes > entry.capacity - offset) continue;
            if (entry.role == StorageRole::Reader) {
                bool inside = false;
                for (std::size_t k = 0; k < entry.extentCount && !inside; ++k) {
                    const TxnExtent& extent = m_extents[entry.extentBegin + k];
                    inside = offset >= extent.begin && offset + bytes <= extent.end;
                }
                if (!inside) continue;
            }
            return GraphicsStoragePlace{static_cast<std::uint32_t>(index), static_cast<std::uint64_t>(offset)};
        }
        return GraphicsFrameError::InvalidInput;
    }

private:
    const TxnEntry* m_entries = nullptr;
    std::size_t m_count = 0;
    const TxnExtent* m_extents = nullptr;
};

} // namespace

struct GraphicsFramePlanePeerSession::Core : std::enable_shared_from_this<Core>, GraphicsBorrowAuthority
{
    Core(const GraphicsPeerRole roleIn,
         const GraphicsPeerId peer,
         const GraphicsConnectionEpoch epochIn,
         const std::uint64_t domain,
         std::vector<GraphicsBackingClass> classesIn,
         std::unique_ptr<PlaneChannel> channelIn,
         GraphicsPeerOptions optionsIn)
        : role(roleIn)
        , canWrite(roleCanWrite(roleIn))
        , canRead(roleCanRead(roleIn))
        , peerId(peer)
        , epoch(epochIn)
        , domainId(domain)
        , classes(std::move(classesIn))
        , options(std::move(optionsIn))
        , channel(std::move(channelIn))
        , frameScopePool(std::make_shared<FrameScopePoolState>())
        , frameSourceImpl(this)
    {
        demandEntryStorage.reserve(2U * kMaxBackingClasses);
        demandEntries.reserve(2U * kMaxBackingClasses);
        freeDemandEntries.reserve(2U * kMaxBackingClasses);
        classRetiredReplies.reserve(kMaxClassRetiredReplies);
        rebuildSortedClassesLocked();
        goodbyeLink.bind(&outbox, this, OutboundKind::PeerGoodbye);
        outbox.setHooks(Outbox::Hooks{&Core::wakeThunk, this});

        if (canWrite) {
            txnRecords.reserve(options.maxTransactionRecords);
            txnFree.reserve(options.maxTransactionRecords);
        }
        publishFramesScratch.reserve(GraphicsFrameWire::kMaxFrames);
        readerFramesScratch.reserve(GraphicsFrameWire::kMaxFrames);
        readerFrameSlicesScratch.reserve(GraphicsFrameWire::kMaxFrames);

        std::size_t initialNodes = 32U;
        if (canWrite) {
            // Declared classes are metadata only; the producer pools grow with the writable backings installed.
            producerContentPool = GraphicsFrameContentPool::create(kProducerContentPoolHeadroom);
            ensureProducerCapacityLocked(0U);
            initialNodes = 16U;
            (void)allocPool.warmup(initialNodes);
        }
        if (canRead) {
            if (!canWrite) (void)allocPool.warmup(16U);
            framePool = GraphicsFrameContentPool::create(32U);
            // Not the Local heap context: a reader view admits only authorized Reader leases of this peer and epoch.
            decodeContext = GraphicsFrameContext(std::make_shared<ReaderViewAllocator>(domainId, epoch), framePool);
            readerBackingScratch.reserve(16U);
            readerViewsScratch.reserve(16U);
            readerLeasesScratch.reserve(16U);
        }
        ensureLeaseNodesLocked(initialNodes);
    }

    struct Installed
    {
        std::shared_ptr<Ipc::SharedRegion> mapping;
        GraphicsSharedAllocation::SharedLayout layout;
    };

    struct ClassDemandEntry final
    {
        std::size_t bytes = 0;
        std::size_t alignment = 0;
        OutboundLink link;
        OutboundLink creditRequestLink;
        std::int64_t lastCreditRequestNs = 0;
        bool creditRequestPending = false;
        bool declared = false;
        // A token was captured since the last fence, so retirement must keep this class for the new run.
        bool capturedSinceFence = false;
        // The low bit means a warm miss is pending; only the generation changes at an admission fence or retirement.
        std::atomic<std::uint64_t> admission{2U};
        std::atomic<bool> prepared{false};
        std::uint64_t queuedGeneration = 0;
        std::uint64_t pendingGeneration = 0;
        std::uint64_t pendingSequence = 0;
        std::uint64_t lastResolvedSequence = 0;
        // Per-entry demand identity, assigned under classStateMutex when a demand is queued (a warm-only demand
        // takes one at assignment). Zero means none; the counter skips zero on wrap. A wait matches its relied-on
        // demand by ticket, never by generation alone: a later demand of the same generation carries a new ticket,
        // so a superseded wait that never saw its sequence reports none instead of adopting the later demand.
        std::uint64_t nextDemandTicket = 1;
        std::uint64_t queuedTicket = 0;
        std::uint64_t pendingTicket = 0;
        std::uint64_t lastResolvedTicket = 0;
        std::chrono::steady_clock::time_point nextWarmDemand{};
        ClassDemandOutcome lastOutcome = ClassDemandOutcome::Closed;
        // Wallet reservationReleases when the pending or last demand was sent. A no-growth outcome only describes the
        // attempt that observed it: once a reserved credit of the class is submitted or dropped, it no longer applies.
        std::uint64_t demandReleaseSerial = 0;
        bool linkInFlight = false;
        // Peer-local provisioning failure: at least one installed writable backing of this class could not be
        // mapped here. Scoped to the admission generation and wallet reservation serial recorded at the first
        // failure, exactly like a host no-growth outcome, so retries follow the same eligibility rules.
        bool provisioningFailed = false;
        GraphicsResourceEvidence provisioningEvidence{};
        std::uint64_t provisioningFailureGeneration = 0;
        std::uint64_t provisioningFailureSerial = 0;
        // All failed writable backings currently held for this class, independent of the claim above:
        // a fence clears the claim but not this count, which drops only when a failed backing retires.
        std::size_t provisioningFailedBackings = 0;
        // Failed writable backings belonging to the current claim (its own failures): a Retire of one
        // of these decrements it, a Retire of a backing fenced out of the claim does not. The claim
        // ends when this reaches zero, or at a fence, whichever comes first.
        std::size_t provisioningClaimBackings = 0;
    };

    /** True when @p entry's peer-local provisioning failure still describes the current reservation (classStateMutex held). */
    [[nodiscard]] static bool provisioningFailureCurrent(const ClassDemandEntry& entry,
        const std::uint64_t releases) noexcept
    {
        return entry.provisioningFailed && entry.provisioningFailureGeneration != 0U
            && entry.provisioningFailureGeneration
                == (entry.admission.load(std::memory_order_acquire) & ~kWarmDemandPending)
            && entry.provisioningFailureSerial == releases;
    }

    /** The outcome a demand on @p entry effectively resolved with: a current provisioning failure replaces the host's. */
    [[nodiscard]] static ClassDemandOutcome effectiveOutcome(const ClassDemandEntry& entry,
        const std::uint64_t releases) noexcept
    {
        return provisioningFailureCurrent(entry, releases) ? ClassDemandOutcome::PlatformAllocation
                                                           : entry.lastOutcome;
    }

    /** True when @p entry holds a no-growth outcome that still describes the current reservation (classStateMutex held). */
    [[nodiscard]] static bool noGrowthCurrent(const ClassDemandEntry& entry, const std::uint64_t releases) noexcept
    {
        return entry.pendingSequence == 0U && entry.lastResolvedSequence != 0U
            && entry.pendingGeneration == (entry.admission.load(std::memory_order_acquire) & ~kWarmDemandPending)
            && (entry.lastOutcome != ClassDemandOutcome::GrantScheduled
                || provisioningFailureCurrent(entry, releases))
            && entry.demandReleaseSerial == releases;
    }

    struct ClassRefusalEntry final
    {
        std::size_t bytes = 0;
        std::size_t alignment = 0;
        PlaneText reason;
    };

    struct PeerLeaseRecord final
    {
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        OutboundLink publishLink;
        OutboundLink releaseLink;
        std::vector<std::uint8_t> publishBuffer;
        std::size_t publishFrameCount = 1;
        bool publishUsed = false;
        bool releaseQueuedOrDone = false;
        // A Reader lease: the backing it names and the byte ranges of that backing the offered frames referenced
        // (sorted, disjoint, merged). Guarded by leaseIndexMutex; the vector keeps its capacity across reuse.
        struct Extent final
        {
            std::uint64_t begin = 0;
            std::uint64_t end = 0;
        };
        bool readLease = false;
        GraphicsAllocationId readAllocationId = 0;
        // A writer lease: the backing it was granted on (the wire names a backing, a lease alone does not).
        GraphicsAllocationId writeAllocationId = 0;
        /** Non-zero when this writer lease belongs to a fixed buffer set; guarded by leaseIndexMutex. */
        GraphicsBufferSetId bufferSetId = 0;
        std::vector<Extent> extents;
    };
    using LeaseRecordMap = std::unordered_map<GraphicsLeaseId, std::unique_ptr<PeerLeaseRecord>>;

    /**
     * One bounded, reusable outbox record of a publication transaction. It owns the encoded message and is independent
     * of every writer lease the transaction names, so a reference-only batch needs no credit and a mixed batch is not
     * anchored to its first writer. The set of records is bounded by options.maxTransactionRecords.
     */
    struct TxnRecord final
    {
        OutboundLink link;
        std::vector<std::uint8_t> buffer;
        std::size_t frameCount = 0;
    };

    struct PendingCreateBufferSet final
    {
        std::uint64_t requestId = 0;
        std::size_t bytes = 0;
        std::size_t alignment = 0;
        std::size_t bufferCount = 0;
        GraphicsFixedBufferSet::SlotReturnedCallback onSlotReturned;
        OutboundLink link;
        bool linkDone = false;
        bool completed = false;
        GraphicsResult<std::unique_ptr<GraphicsFixedBufferSet>> result{GraphicsFrameError::Disconnected};
    };

    struct PendingReleaseBufferSet final
    {
        GraphicsBufferSetId setId = 0;
        OutboundLink link;
    };

    struct ClassRetiredReply final
    {
        std::uint64_t bytes = 0;
        std::uint64_t alignment = 0;
        std::uint64_t revision = 0;
        bool forgotten = false;
        OutboundLink link;
        ClassRetiredReply* nextFree = nullptr;
    };

    struct StagedFixedSlot final
    {
        std::uint32_t slotIndex = 0;
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        void* data = nullptr;
        GraphicsAllocationRef writableBacking;
        GraphicsAllocationRef writableAlias;
    };

    struct StagedBufferSet final
    {
        std::vector<StagedFixedSlot> slots;
        bool failed = false;
    };

    struct FixedBufferSlot final
    {
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        void* data = nullptr;
        GraphicsAllocationRef writableBacking;
        GraphicsAllocationRef writableAlias;
        bool inFlight = false;
    };

    struct FixedBufferSetState final
    {
        std::weak_ptr<Core> core;
        GraphicsBufferSetId setId = 0;
        std::size_t bytes = 0;
        std::size_t alignment = 0;
        std::size_t bufferCount = 0;

        mutable std::mutex slotMutex;
        std::vector<FixedBufferSlot> slots;

        std::mutex callbackMutex;
        std::condition_variable callbackCv;
        bool released = false;
        std::size_t callbacksInFlight = 0;
        std::thread::id callbackThread{};
        GraphicsFixedBufferSet::SlotReturnedCallback onSlotReturned;
    };

    class PeerFrameContextSource final : public GraphicsFrameContextSource
    {
    public:
        explicit PeerFrameContextSource(Core* const coreIn) noexcept
            : m_core(coreIn)
        {
        }

        [[nodiscard]] GraphicsResult<GraphicsFrameContext> beginFrame(
            const std::size_t sampleBytes) noexcept override
        {
            return beginFrame(sampleBytes, true);
        }

        [[nodiscard]] GraphicsResult<GraphicsFrameContext> beginFrame(
            const std::size_t sampleBytes, const bool requestOnMiss) noexcept
        {
            FRAMEPLANE_TEST_PROBE(FrameSourceBegin);
            if (!m_core || !m_core->canWrite || !m_core->wallet
                || m_core->closed.load(std::memory_order_acquire)) {
                return GraphicsFrameError::Disconnected;
            }
            if (sampleBytes == 0U) {
                return GraphicsFrameError::InvalidInput;
            }
            auto reserved = m_core->wallet->reserveFrameCredit(sampleBytes, requestOnMiss);
            if (!reserved) {
                return reserved.error();
            }
            FrameScopeAllocator* slot = nullptr;
            {
                std::lock_guard<std::mutex> poolLock(m_core->frameScopePool->mutex);
                if (!m_core->frameScopePool->freeSlots.empty()) {
                    slot = m_core->frameScopePool->freeSlots.back();
                    m_core->frameScopePool->freeSlots.pop_back();
                }
            }
            if (slot == nullptr) {
                slot = new (std::nothrow) FrameScopeAllocator();
                if (slot == nullptr) {
                    return GraphicsFrameError::Allocation;
                }
            }
            slot->resetForCredit(
                std::move(reserved).value().backing, sampleBytes, m_core->domainId, m_core->weak_from_this());
            std::shared_ptr<GraphicsFrameAllocator> alloc(
                slot,
                FrameScopeDeleter{m_core->frameScopePool},
                FrameScopeControlAllocator<char>{m_core->frameScopePool});
            return GraphicsFrameContext(std::move(alloc), m_core->producerContentPool);
        }

        [[nodiscard]] std::shared_ptr<GraphicsFrameContentPool> contentPool() const noexcept override
        {
            return m_core ? m_core->producerContentPool : nullptr;
        }

    private:
        Core* m_core = nullptr;
    };

    static void wakeThunk(void* const ctx) noexcept
    {
        static_cast<Core*>(ctx)->channel->wakeDuplex();
    }

    const GraphicsPeerRole role;
    const bool canWrite; // immutable capabilities of the session; they never decide a backing's mapping access
    const bool canRead;
    const GraphicsPeerId peerId;
    const GraphicsConnectionEpoch epoch;
    const std::uint64_t domainId;
    const GraphicsPeerOptions options;
    std::unique_ptr<PlaneChannel> channel;
    std::unique_ptr<GraphicsSharedCreditWallet> wallet; // producer only
    std::size_t writerPoolSlots = 0; // writable backings the producer pools can hold; I/O thread only

    mutable std::mutex classStateMutex;
    std::vector<GraphicsBackingClass> classes;
    std::vector<GraphicsBackingClass> sortedClasses;
    // Demand records are recycled through freeDemandEntries and never freed, because tokens hold raw pointers.
    // Declared classes share their stable records with demand admission. Cold discovery retains its separate bound.
    std::vector<std::unique_ptr<ClassDemandEntry>> demandEntryStorage;
    std::vector<ClassDemandEntry*> demandEntries;
    std::vector<ClassDemandEntry*> freeDemandEntries;
    std::size_t undeclaredDemandEntries = 0;
    std::uint64_t nextDemandSequence = 1;
    std::atomic<bool> demandWorkPending{false};
    std::chrono::steady_clock::time_point warmDemandDeadline = std::chrono::steady_clock::time_point::max();
    std::vector<ClassRefusalEntry> refusedClasses;

    mutable std::mutex creditWaitMutex;
    std::condition_variable creditCv;

    // Fixed buffer sets (separate from wallet and classStateMutex).
    mutable std::mutex bufferSetMutex;
    std::condition_variable bufferSetCv;
    std::uint64_t nextBufferSetRequestId = 1;
    std::unordered_map<std::uint64_t, std::shared_ptr<PendingCreateBufferSet>> pendingBufferSetCreates;
    std::unordered_map<PendingReleaseBufferSet*, std::unique_ptr<PendingReleaseBufferSet>> pendingBufferSetReleases;
    std::unordered_map<GraphicsBufferSetId, std::shared_ptr<FixedBufferSetState>> activeBufferSets;
    /** Released set IDs awaiting HostRetire of their installed allocations; guarded by leaseIndexMutex. */
    std::unordered_map<GraphicsBufferSetId, std::size_t> releasedBufferSets;
    std::unordered_map<GraphicsAllocationId, GraphicsBufferSetId> allocToReleasedSet;
    // I/O thread only: slots received ahead of BufferSetCreated in FIFO order.
    std::unordered_map<GraphicsBufferSetId, StagedBufferSet> stagedBufferSets;

    std::shared_ptr<FrameScopePoolState> frameScopePool;
    PeerFrameContextSource frameSourceImpl;

    std::thread ioThread;
    std::atomic<bool> closed{false};
    std::atomic<bool> localClose{false};

    // Lock order: publishMutex -> classStateMutex -> bufferSetMutex -> leaseIndexMutex -> outbox.mutex().
    // A set's slotMutex is taken inside bufferSetMutex and takes no other lock.
    // Never hold installMutex inside outbox.mutex(). installMutex is a leaf: it is taken inside
    // classStateMutex only to stamp a failed writable backing's failure generation, and no holder
    // of installMutex takes classStateMutex while holding it. waitForCredit() takes
    // creditWaitMutex -> classStateMutex -> wallet mutex, so notifyWaiters() must be called
    // with no other peer lock held.
    Outbox outbox;
    OutboundLink goodbyeLink;
    bool goodbyeQueued = false;
    bool localCloseRequested = false;
    std::atomic<bool> goodbyeStarted{false};

    mutable std::mutex leaseIndexMutex;
    LeaseRecordMap leaseRecords;
    std::vector<LeaseRecordMap::node_type> freeLeaseNodes;
    std::vector<std::vector<std::uint8_t>> freePublishBuffers;
    std::size_t maxPublishWireBytes = 0;

    // Transaction outbox records (leaseIndexMutex): every record the session owns, and the ones not in flight.
    std::vector<std::unique_ptr<TxnRecord>> txnRecords;
    std::vector<TxnRecord*> txnFree;
    std::size_t txnInFlight = 0;
    std::size_t txnInFlightPeak = 0;

    struct FixedSlotMatch final
    {
        FixedBufferSetState* state = nullptr;
        std::size_t slotIndex = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
    };

    std::mutex publishMutex;
    // Transaction scratch (publishMutex): reused across transactions, so a steady stream allocates only on growth.
    std::vector<TxnEntry> txnEntries;
    std::vector<TxnExtent> txnExtents;
    std::vector<PublishStorageRef> txnRefs;
    std::vector<const GraphicsAllocation*> txnWriterAllocations;
    std::vector<GraphicsSubmittedLease> txnLeases;
    std::size_t publishScratchCap = 0;
    std::vector<GraphicsSubmittedLease> publishLeasesScratch;
    std::vector<const GraphicsAllocation*> fixedAllocationsScratch;
    std::vector<FixedSlotMatch> fixedMatchesScratch;
    std::vector<GraphicsAllocationRef> sealedFixedRefsScratch;
    std::vector<LeaseSampleLocator::Range> publishRangesScratch;
    std::vector<const GraphicsFrame*> publishFramesScratch;
    GraphicsSharedAllocationPool allocPool;
    std::shared_ptr<GraphicsFrameContentPool> framePool; // reader only: decoded frame content
    GraphicsFrameContext decodeContext{nullptr};          // reader only: provenance-admitting context over framePool
    std::shared_ptr<GraphicsFrameContentPool> producerContentPool; // producer only: built frame content
    // Bounded ClassRetired reply records (I/O thread only).
    std::vector<std::unique_ptr<ClassRetiredReply>> classRetiredReplies;
    ClassRetiredReply* classRetiredFreeHead = nullptr;
    std::vector<Installed> readerBackingScratch;
    std::vector<GraphicsAllocationRef> readerViewsScratch;
    std::vector<FrameLeaseEntry> readerLeasesScratch;
    std::vector<FrameBodySlice> readerFrameSlicesScratch;
    std::vector<GraphicsFrame> readerFramesScratch;

    mutable std::mutex installMutex; // installs: the I/O thread maps and retires, publish() reads
    // One mapping per backing and access right: a backing the peer may write is mapped writable in `installs`, and the same
    // backing offered back for reading is mapped separately, read-only, in `readInstalls`. A Reader never gets the writable one.
    std::unordered_map<GraphicsAllocationId, Installed> installs;
    std::unordered_map<GraphicsAllocationId, Installed> readInstalls;
    // Backings whose Install could not be mapped here, per access right: allocationId -> (class bytes, alignment).
    // Grants and frames naming them are dropped without ending the session; a Retire clears the record. Bounded by
    // the epoch's writer-slot and broker lease accounting, never by caller demand.
    // A writable failure also carries the admission generation at which it was recorded (zero when the failure
    // was never accounted to a class entry), so a Retire can tell a backing belonging to the current
    // provisioning-failure claim from one a fence already removed from it.
    struct FailedWritableInstall final
    {
        std::size_t bytes = 0;
        std::size_t alignment = 0;
        std::uint64_t failureGeneration = 0;
    };
    std::unordered_map<GraphicsAllocationId, FailedWritableInstall> failedWritableInstalls;
    std::unordered_map<GraphicsAllocationId, std::pair<std::size_t, std::size_t>> failedReadInstalls;

    // I/O thread only.
    std::array<char, kMaxControlWireBytes> controlTxBuffer{};
    bool endSet = false;
    bool goodbyeWritten = false;
    std::uint64_t grantsReceivedIoThread = 0;
    std::chrono::steady_clock::time_point goodbyeDeadline{};
    GraphicsSessionEndReason endReason = GraphicsSessionEndReason::PeerClosed;
    GraphicsProtocolError protocolError = GraphicsProtocolError::None;
    PlaneText endDetail;

    std::atomic<std::uint64_t> statInstalls{0};
    std::atomic<std::uint64_t> statInstallFailures{0};
    std::atomic<std::uint64_t> statRetires{0};
    std::atomic<std::uint64_t> statGrants{0};
    std::atomic<std::uint64_t> statCreditRequests{0};
    std::atomic<std::uint64_t> statReclaims{0};
    std::atomic<std::uint64_t> statFrames{0};
    std::atomic<std::uint64_t> statReleases{0};
    std::atomic<std::uint64_t> statTransactionsSent{0};
    std::atomic<std::uint64_t> statTransactionsAborted{0};

    void warmupFrameScopePool(const std::size_t slotCount)
    {
        if (!frameScopePool || slotCount == 0U) return;
        const std::size_t target = std::max<std::size_t>(slotCount * 2U + 4U, 16U);
        {
            std::lock_guard<std::mutex> poolLock(frameScopePool->mutex);
            if (target > frameScopePool->maxCachedSlots) {
                frameScopePool->maxCachedSlots = target * 2U;
            }
            if (frameScopePool->freeSlots.size() >= target
                && frameScopePool->freeControlBlocks.size() >= target) {
                return;
            }
        }
        std::vector<std::shared_ptr<GraphicsFrameAllocator>> refs;
        refs.reserve(target);
        for (std::size_t i = 0; i < target; ++i) {
            auto* slot = new FrameScopeAllocator();
            refs.emplace_back(
                slot,
                FrameScopeDeleter{frameScopePool},
                FrameScopeControlAllocator<char>{frameScopePool});
        }
        refs.clear();
    }

    void rebuildSortedClassesLocked()
    {
        sortedClasses = classes;
        std::sort(sortedClasses.begin(), sortedClasses.end(),
            [](const GraphicsBackingClass& a, const GraphicsBackingClass& b) {
                return a.bytes != b.bytes ? a.bytes < b.bytes : a.alignment < b.alignment;
            });
        for (const auto& cls : sortedClasses) {
            (void)ensureDemandEntry(cls.bytes, cls.alignment, true);
        }
    }

    void ensureProducerCapacityLocked(const std::size_t totalSlots)
    {
        if (totalSlots > publishScratchCap) {
            publishScratchCap = totalSlots;
            publishLeasesScratch.resize(publishScratchCap);
            publishRangesScratch.reserve(publishScratchCap);
            fixedAllocationsScratch.resize(publishScratchCap);
            fixedMatchesScratch.resize(publishScratchCap);
            sealedFixedRefsScratch.reserve(publishScratchCap * 2U);
        }
        const std::size_t bufCount = std::max<std::size_t>(totalSlots + 2U, 4U);
        const std::size_t wantedWireBytes = std::max<std::size_t>(4096U, 16U + publishScratchCap * 24U + kMaxRouteBytes + 1024U);
        {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            if (wantedWireBytes > maxPublishWireBytes) {
                maxPublishWireBytes = wantedWireBytes;
            }
            for (auto& buf : freePublishBuffers) {
                if (buf.capacity() < maxPublishWireBytes) {
                    buf.reserve(maxPublishWireBytes);
                }
            }
            if (freePublishBuffers.capacity() < bufCount) {
                freePublishBuffers.reserve(bufCount);
            }
            while (freePublishBuffers.size() < bufCount) {
                std::vector<std::uint8_t> buf;
                buf.reserve(maxPublishWireBytes);
                freePublishBuffers.push_back(std::move(buf));
            }
        }
        warmupFrameScopePool(totalSlots);
        if (producerContentPool) producerContentPool->ensureCapacity(totalSlots + kProducerContentPoolHeadroom);
    }

    void ensureLeaseNodesLocked(const std::size_t targetNodes)
    {
        std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
        if (leaseRecords.bucket_count() < targetNodes * 2U) {
            leaseRecords.reserve(targetNodes);
        }
        const std::size_t currentFree = freeLeaseNodes.size();
        if (freeLeaseNodes.capacity() < targetNodes) {
            freeLeaseNodes.reserve(targetNodes);
        }
        if (currentFree < targetNodes) {
            const std::size_t toAdd = targetNodes - currentFree;
            LeaseRecordMap seed;
            for (std::size_t i = 0; i < toAdd; ++i) {
                auto rec = std::make_unique<PeerLeaseRecord>();
                rec->publishLink.bind(&outbox, rec.get(), OutboundKind::PeerPublish);
                rec->releaseLink.bind(&outbox, rec.get(), OutboundKind::PeerRelease);
                const GraphicsLeaseId fakeKey = i + 1U;
                seed.emplace(fakeKey, std::move(rec));
                freeLeaseNodes.push_back(seed.extract(fakeKey));
            }
        }
    }

    void notifyWaiters() noexcept
    {
        {
            std::lock_guard<std::mutex> waitLock(creditWaitMutex);
        }
        creditCv.notify_all();
    }

    void createWallet()
    {
        std::vector<GraphicsBackingClass> initialClasses;
        {
            std::lock_guard<std::mutex> clsLock(classStateMutex);
            initialClasses = classes;
        }
        wallet = std::make_unique<GraphicsSharedCreditWallet>(
            peerId, epoch, domainId, initialClasses,
            [weak = weak_from_this()](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
                if (const auto core = weak.lock()) core->requestCredit(bytes, alignment);
            });
        // A frame built on this wallet reuses an existing backing as it is only when this session's live leases authorize it.
        wallet->setBorrowAuthority(weak_from_this());
        // context() and frameSource() frames are both bounded by the granted credits, so they share one content pool.
        wallet->context() = wallet->context().withContentPool(producerContentPool);
        frameScopePool->onSlotReturned = [weak = weak_from_this()]() noexcept {
            if (const auto core = weak.lock()) {
                core->notifyWaiters();
            }
        };
    }

    PeerLeaseRecord* prepareAndInsertLeaseRecord(const GraphicsLeaseId leaseId, const std::uint32_t generation)
    {
        LeaseRecordMap::node_type node;
        {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            if (!freeLeaseNodes.empty()) {
                node = std::move(freeLeaseNodes.back());
                freeLeaseNodes.pop_back();
            }
        }
        if (node.empty()) {
            auto rec = std::make_unique<PeerLeaseRecord>();
            rec->publishLink.bind(&outbox, rec.get(), OutboundKind::PeerPublish);
            rec->releaseLink.bind(&outbox, rec.get(), OutboundKind::PeerRelease);
            LeaseRecordMap tmp;
            tmp.emplace(leaseId, std::move(rec));
            node = tmp.extract(leaseId);
        } else {
            PeerLeaseRecord* const rec = node.mapped().get();
            rec->publishBuffer.clear();
            node.key() = leaseId;
        }
        PeerLeaseRecord* const raw = node.mapped().get();
        raw->leaseId = leaseId;
        raw->generation = generation;
        raw->publishUsed = false;
        raw->releaseQueuedOrDone = false;
        raw->readLease = false;
        raw->readAllocationId = 0;
        raw->writeAllocationId = 0;
        raw->bufferSetId = 0;
        raw->extents.clear();

        std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
        const std::size_t nextSize = leaseRecords.size() + 1U;
        if (static_cast<float>(nextSize) > static_cast<float>(leaseRecords.bucket_count()) * leaseRecords.max_load_factor()) {
            leaseRecords.reserve(std::max<std::size_t>(nextSize * 2U, 32U));
        }
        const auto result = leaseRecords.insert(std::move(node));
        return result.inserted ? result.position->second.get() : nullptr;
    }

    void recycleLeaseRecordLocked(const GraphicsLeaseId leaseId) noexcept
    {
        const auto it = leaseRecords.find(leaseId);
        if (it == leaseRecords.end()) return;
        PeerLeaseRecord* const rec = it->second.get();
        if (!rec->publishLink.isIdle() || !rec->releaseLink.isIdle() || !rec->publishBuffer.empty()) {
            return;
        }
        LeaseRecordMap::node_type node = leaseRecords.extract(it);
        rec->leaseId = 0;
        rec->generation = 0;
        rec->publishUsed = false;
        rec->releaseQueuedOrDone = false;
        rec->readLease = false;
        rec->readAllocationId = 0;
        rec->writeAllocationId = 0;
        rec->extents.clear();
        if (freeLeaseNodes.size() < freeLeaseNodes.capacity()) {
            freeLeaseNodes.push_back(std::move(node));
        }
    }

    void start()
    {
        ioThread = std::thread([this] { run(); });
    }

    void join() noexcept
    {
        if (ioThread.joinable()) {
            if (ioThread.get_id() == std::this_thread::get_id()) {
                ioThread.detach();
            } else {
                ioThread.join();
            }
        }
    }

    // -- Sends (any thread) -----------------------------------------------------------------

    void requestCredit(const std::size_t bytes, const std::size_t alignment) noexcept
    {
        if (closed.load(std::memory_order_acquire)) return;
        bool shouldWake = false;
        {
            std::lock_guard<std::mutex> clsLock(classStateMutex);
            ClassDemandEntry* bestSlot = nullptr;
            for (const auto& cls : sortedClasses) {
                if (cls.bytes >= bytes && cls.alignment >= alignment) {
                    bestSlot = findDemandEntry(cls.bytes, cls.alignment);
                    break;
                }
            }
            if (bestSlot == nullptr) return;
            std::lock_guard<std::mutex> lock(outbox.mutex());
            if (bestSlot->creditRequestPending || outbox.isClosedLocked()) return;
            const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            if (now - bestSlot->lastCreditRequestNs < kMinCreditRequestIntervalNs) {
                return;
            }
            OutboundBatch batch;
            batch.push(bestSlot->creditRequestLink);
            if (outbox.commitLocked(batch, &shouldWake) == Outbox::CommitStatus::Committed) {
                bestSlot->creditRequestPending = true;
                bestSlot->lastCreditRequestNs = now;
            }
        }
        outbox.wakeOutsideLock(shouldWake);
    }

    [[nodiscard]] ClassDemandEntry* findDemandEntry(
        const std::size_t bytes, const std::size_t alignment) const noexcept
    {
        for (ClassDemandEntry* const entry : demandEntries) {
            if (entry->bytes == bytes && entry->alignment == alignment) return entry;
        }
        return nullptr;
    }

    /** Clears every field of @p entry except its admission generation and its bound outbox links. */
    static void resetDemandEntryState(ClassDemandEntry& entry) noexcept
    {
        entry.bytes = 0;
        entry.alignment = 0;
        entry.lastCreditRequestNs = 0;
        entry.creditRequestPending = false;
        entry.declared = false;
        entry.capturedSinceFence = false;
        entry.prepared.store(false, std::memory_order_release);
        entry.queuedGeneration = 0;
        entry.pendingGeneration = 0;
        entry.pendingSequence = 0;
        entry.lastResolvedSequence = 0;
        entry.nextDemandTicket = 1;
        entry.queuedTicket = 0;
        entry.pendingTicket = 0;
        entry.lastResolvedTicket = 0;
        entry.nextWarmDemand = {};
        entry.lastOutcome = ClassDemandOutcome::Closed;
        entry.demandReleaseSerial = 0;
        entry.linkInFlight = false;
        entry.provisioningFailed = false;
        entry.provisioningEvidence = {};
        entry.provisioningFailureGeneration = 0;
        entry.provisioningFailureSerial = 0;
        entry.provisioningFailedBackings = 0;
        entry.provisioningClaimBackings = 0;
    }

    /** Recycles @p entry for another shape, raising its admission generation and clearing the warm bit. */
    void recycleDemandEntryLocked(ClassDemandEntry& entry) noexcept
    {
        const auto oldGeneration = entry.admission.load(std::memory_order_relaxed) & ~kWarmDemandPending;
        entry.admission.store(oldGeneration + 2U, std::memory_order_release);
        resetDemandEntryState(entry);
    }

    [[nodiscard]] ClassDemandEntry* ensureDemandEntry(
        const std::size_t bytes, const std::size_t alignment, const bool declared = false)
    {
        if (auto* entry = findDemandEntry(bytes, alignment)) {
            if (declared && !entry->declared) {
                entry->declared = true;
                entry->prepared.store(!isRefusedClass(bytes, alignment), std::memory_order_release);
                --undeclaredDemandEntries;
            }
            return entry;
        }
        if (!declared && undeclaredDemandEntries >= kMaxBackingClasses) return nullptr;

        ClassDemandEntry* entry = nullptr;
        if (!freeDemandEntries.empty()) {
            entry = freeDemandEntries.back();
            freeDemandEntries.pop_back();
            const auto admission = entry->admission.load(std::memory_order_relaxed);
            entry->admission.store(admission & ~kWarmDemandPending, std::memory_order_release);
            resetDemandEntryState(*entry);
        } else {
            auto item = std::make_unique<ClassDemandEntry>();
            entry = item.get();
            entry->link.bind(&outbox, entry, OutboundKind::PeerClassDemand);
            entry->creditRequestLink.bind(&outbox, entry, OutboundKind::PeerCreditRequest);
            demandEntryStorage.push_back(std::move(item));
        }
        entry->bytes = bytes;
        entry->alignment = alignment;
        entry->declared = declared;
        entry->prepared.store(declared && !isRefusedClass(bytes, alignment), std::memory_order_release);
        demandEntries.push_back(entry);
        if (!declared) ++undeclaredDemandEntries;
        return entry;
    }

    [[nodiscard]] bool isRefusedClass(const std::size_t bytes, const std::size_t alignment) const noexcept
    {
        return std::any_of(refusedClasses.begin(), refusedClasses.end(), [&](const auto& ref) {
            return ref.bytes == bytes && ref.alignment == alignment;
        });
    }

    [[nodiscard]] static bool validDemandShape(const std::size_t bytes, const std::size_t alignment) noexcept
    {
        return bytes != 0U && alignment != 0U && (alignment & (alignment - 1U)) == 0U;
    }

    [[nodiscard]] std::optional<std::uint64_t> fenceClassDemand(const std::size_t bytes, const std::size_t alignment)
    {
        if (!canWrite || !validDemandShape(bytes, alignment)) return std::nullopt;
        std::uint64_t cutoff;
        try {
            std::lock_guard<std::mutex> lock(classStateMutex);
            if (closed.load(std::memory_order_acquire)) return std::nullopt;
            auto* entry = ensureDemandEntry(bytes, alignment);
            if (!entry) return std::nullopt;
            const auto generation = entry->admission.load(std::memory_order_relaxed) & ~kWarmDemandPending;
            if (generation == 0U || generation > (std::numeric_limits<std::uint64_t>::max)() - 2U)
                return std::nullopt;
            entry->admission.store(generation + 2U, std::memory_order_release);
            entry->capturedSinceFence = false;
            entry->queuedGeneration = 0U;
            entry->queuedTicket = 0U;
            // A fenced run starts with no provisioning-failure claim; a later failed install re-records it
            // under the new generation. The failed backings themselves stay recorded (and counted) until
            // Retire, but none of them belongs to the fenced-out claim any more.
            entry->provisioningFailed = false;
            entry->provisioningEvidence = {};
            entry->provisioningFailureGeneration = 0U;
            entry->provisioningFailureSerial = 0U;
            entry->provisioningClaimBackings = 0U;
            cutoff = nextDemandSequence == 0U ? (std::numeric_limits<std::uint64_t>::max)() : nextDemandSequence - 1U;
        } catch (const std::bad_alloc&) {
            return std::nullopt;
        }
        // I/O wakes blocked waits after the fence. The ACK itself never waits for a cold caller to resume.
        demandWorkPending.store(true, std::memory_order_release);
        channel->wakeDuplex();
        return cutoff;
    }

    void signalWarmMiss(ClassDemandEntry& entry, std::uint64_t generation) noexcept
    {
        if (!entry.prepared.load(std::memory_order_acquire)) return;
        if (entry.admission.compare_exchange_strong(generation, generation | kWarmDemandPending,
                std::memory_order_acq_rel, std::memory_order_relaxed)) {
            demandWorkPending.store(true, std::memory_order_release);
            channel->wakeDuplex();
        }
    }

    [[nodiscard]] GraphicsClassDemandStatus queueDemand(
        ClassDemandEntry& entry, const std::uint64_t generation, bool* const newlyQueued = nullptr,
        std::uint64_t* const queuedTicketOut = nullptr)
    {
        using Status = GraphicsClassDemandStatus;
        {
            std::lock_guard<std::mutex> lock(classStateMutex);
            if (closed.load(std::memory_order_acquire) || goodbyeStarted.load(std::memory_order_acquire)
                || nextDemandSequence == 0U) return Status::Closed;
            if ((entry.admission.load(std::memory_order_acquire) & ~kWarmDemandPending) != generation)
                return Status::Cancelled;
            if (isRefusedClass(entry.bytes, entry.alignment)) return Status::Refused;
            if (entry.queuedGeneration == generation
                || (entry.pendingSequence != 0U && entry.pendingGeneration == generation)) {
                if (queuedTicketOut != nullptr) {
                    *queuedTicketOut = entry.pendingSequence != 0U && entry.pendingGeneration == generation
                        ? entry.pendingTicket : entry.queuedTicket;
                }
                return Status::Queued;
            }
            entry.queuedGeneration = generation;
            entry.queuedTicket = entry.nextDemandTicket++;
            if (entry.nextDemandTicket == 0U) entry.nextDemandTicket = 1U;
            if (queuedTicketOut != nullptr) *queuedTicketOut = entry.queuedTicket;
            if (newlyQueued) *newlyQueued = true;
        }
        demandWorkPending.store(true, std::memory_order_release);
        channel->wakeDuplex();
        return Status::Queued;
    }

    void serviceClassDemands()
    {
        const auto now = std::chrono::steady_clock::now();
        if (!demandWorkPending.exchange(false, std::memory_order_acq_rel) && now < warmDemandDeadline) return;
        warmDemandDeadline = std::chrono::steady_clock::time_point::max();
        if (goodbyeStarted.load(std::memory_order_acquire) || closed.load(std::memory_order_acquire)) return;

        bool wake = false;
        {
            std::lock_guard<std::mutex> lock(classStateMutex);
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
            GraphicsFramePlaneTestProbe::waitDemandScanGate();
#endif
            if (nextDemandSequence == 0U) return;
            for (const auto& ptr : demandEntries) {
                auto& entry = *ptr;
                const auto admission = entry.admission.load(std::memory_order_acquire);
                const auto generation = admission & ~kWarmDemandPending;
                const bool cold = entry.queuedGeneration != 0U && entry.queuedGeneration == generation;
                const bool warm = (admission & kWarmDemandPending) != 0U;
                if ((!cold && !warm) || entry.pendingSequence != 0U || entry.linkInFlight) continue;
                if (!cold && now < entry.nextWarmDemand) {
                    warmDemandDeadline = std::min(warmDemandDeadline, entry.nextWarmDemand);
                    continue;
                }
                const auto probe = wallet->probeClass(entry.bytes, entry.alignment);
                const bool refused = probe.refused || isRefusedClass(entry.bytes, entry.alignment);
                const std::uint64_t demandTicket = entry.queuedTicket;
                entry.admission.fetch_and(~kWarmDemandPending, std::memory_order_acq_rel);
                entry.queuedGeneration = 0U;
                entry.queuedTicket = 0U;
                if (refused
                    || (!cold && (!probe.prepared || probe.freeCredits != 0U
                        || provisioningFailureCurrent(entry, probe.reservationReleases)))) continue;

                std::lock_guard<std::mutex> outLock(outbox.mutex());
                OutboundBatch batch;
                batch.push(entry.link);
                bool shouldWake = false;
                if (outbox.commitLocked(batch, &shouldWake) == Outbox::CommitStatus::Committed) {
                    entry.pendingSequence = nextDemandSequence++;
                    entry.pendingGeneration = generation;
                    // The queued demand carries its ticket into the pending state; a warm-only demand takes a
                    // fresh ticket here so every pending sequence is ticketed exactly once.
                    entry.pendingTicket = demandTicket != 0U ? demandTicket : entry.nextDemandTicket++;
                    if (demandTicket == 0U && entry.nextDemandTicket == 0U) entry.nextDemandTicket = 1U;
                    entry.demandReleaseSerial = probe.reservationReleases;
                    entry.linkInFlight = true;
                    if (!cold) entry.nextWarmDemand = now + kWarmDemandInterval;
                    wake = wake || shouldWake;
                    if (nextDemandSequence == 0U) break;
                }
            }
        }
        outbox.wakeOutsideLock(wake);
        notifyWaiters();
    }

    [[nodiscard]] GraphicsClassState classState(
        const std::size_t bytes, const std::size_t alignment) const noexcept
    {
        if (!canWrite || !wallet || bytes == 0U || alignment == 0U
            || (alignment & (alignment - 1U)) != 0U) {
            return GraphicsClassState::NotPrepared;
        }
        std::lock_guard<std::mutex> clsLock(classStateMutex);
        for (const auto& ref : refusedClasses) {
            if (ref.bytes == bytes && ref.alignment == alignment) {
                return GraphicsClassState::Refused;
            }
        }
        const GraphicsWalletClassProbe probe = wallet->probeClass(bytes, alignment);
        if (probe.refused) {
            return GraphicsClassState::Refused;
        }
        if (probe.prepared) {
            if (probe.freeCredits > 0U) return GraphicsClassState::Ready;
            if (probe.everGranted) return GraphicsClassState::Pinned;
            return GraphicsClassState::Cold;
        }
        for (const auto& entry : demandEntries) {
            if (entry->bytes == bytes && entry->alignment == alignment
                && (entry->pendingSequence != 0U || entry->queuedGeneration != 0U)) {
                return GraphicsClassState::Demanded;
            }
        }
        return GraphicsClassState::NotPrepared;
    }

    [[nodiscard]] PlaneText classRefusalReason(const std::size_t bytes, const std::size_t alignment) const
    {
        std::lock_guard<std::mutex> clsLock(classStateMutex);
        for (const auto& ref : refusedClasses) {
            if (ref.bytes == bytes && ref.alignment == alignment) {
                return ref.reason;
            }
        }
        return {};
    }

    [[nodiscard]] GraphicsCreditProgress creditProgress(
        const std::size_t bytes, const std::size_t alignment, const std::size_t provisionalHeld) const noexcept
    {
        if (!canWrite || !wallet || bytes == 0U || alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
            return GraphicsCreditProgress::InvalidInput;
        }
        if (closed.load(std::memory_order_acquire)) return GraphicsCreditProgress::Closed;
        {
            std::lock_guard<std::mutex> clsLock(classStateMutex);
            for (const auto& ref : refusedClasses) {
                if (ref.bytes == bytes && ref.alignment == alignment) return GraphicsCreditProgress::Refused;
            }
        }
        const GraphicsWalletClassProbe probe = wallet->probeClass(bytes, alignment);
        if (probe.refused) return GraphicsCreditProgress::Refused;
        if (!probe.prepared) return GraphicsCreditProgress::ColdClass;
        if (probe.freeCredits > 0U) return GraphicsCreditProgress::Ready;
        bool noGrowth = false;
        {
            std::lock_guard<std::mutex> lock(classStateMutex);
            for (const auto& entry : demandEntries) {
                if (entry->bytes == bytes && entry->alignment == alignment) {
                    noGrowth = noGrowthCurrent(*entry, probe.reservationReleases);
                    break;
                }
            }
        }
        if (noGrowth && probe.reservedCredits >= probe.slotCount && provisionalHeld >= probe.reservedCredits) {
            return GraphicsCreditProgress::SelfDependent;
        }
        return GraphicsCreditProgress::WaitIndependent;
    }

    [[nodiscard]] GraphicsCreditWaitStatus waitForCredit(
        ClassDemandEntry& entry,
        const std::uint64_t generation,
        const std::chrono::steady_clock::time_point deadline,
        const std::atomic<bool>* const cancel,
        const std::size_t provisionalHeld,
        GraphicsCreditWaitDemand* const waitedDemand)
    {
        std::size_t bytes = 0U;
        std::size_t alignment = 0U;
        {
            std::lock_guard<std::mutex> lock(classStateMutex);
            if ((entry.admission.load(std::memory_order_acquire) & ~kWarmDemandPending) != generation) {
                if (waitedDemand != nullptr) {
                    *waitedDemand = {peerId, epoch, 0U, 0U, 0U, std::nullopt};
                }
                return GraphicsCreditWaitStatus::Cancelled;
            }
            bytes = entry.bytes;
            alignment = entry.alignment;
        }
        // The demand this wait relies on, identified by a per-entry ticket taken at this wait's own decision
        // points under classStateMutex. Until this wait queues a demand of its own, the relied-on demand is
        // the one currently standing in for its demand: the class's current pending or queued demand (its
        // ticket), or its current no-growth result (that result's ticket). That reliance is re-evaluated on
        // every wake while the wait has queued nothing of its own, so a later demand queued by another
        // thread in the meantime becomes the relied-on demand: it is the demand whose pending state kept
        // this wait from queueing, and whose outcome explains the wait's result. Once this wait queues its
        // own demand, only that ticket counts from then on: a later demand carries a different ticket and
        // is never adopted, so a wait whose own ticketed demand was assigned and superseded before it
        // could be observed reports sequence zero (unknown). The switch to its own ticket happens where
        // the needsDemand rule below queues this wait's demand for itself, mirroring that rule.
        GraphicsCreditWaitDemand relied{peerId, epoch, bytes, alignment, 0U, std::nullopt};
        bool relying = false;
        std::uint64_t reliedTicket = 0;
        const auto refreshRelied = [&] {
            if (waitedDemand == nullptr || !relying || reliedTicket == 0U) return;
            std::lock_guard<std::mutex> lock(classStateMutex);
            if ((entry.admission.load(std::memory_order_acquire) & ~kWarmDemandPending) != generation) return;
            const auto releases = wallet->probeClass(bytes, alignment).reservationReleases;
            if (entry.pendingTicket == reliedTicket && entry.pendingSequence != 0U
                && entry.pendingGeneration == generation) {
                relied.demandSequence = entry.pendingSequence;
                relied.demandOutcome = std::nullopt;
            } else if (entry.lastResolvedTicket == reliedTicket) {
                relied.demandSequence = entry.lastResolvedSequence;
                // A current peer-local provisioning failure replaces the host outcome for this wait:
                // the host scheduled grants whose backings this peer could not map.
                relied.demandOutcome = effectiveOutcome(entry, releases);
            }
        };
        const auto finish = [&](GraphicsCreditWaitStatus status) {
            bool generationStale = false;
            {
                std::lock_guard<std::mutex> lock(classStateMutex);
                generationStale =
                    (entry.admission.load(std::memory_order_acquire) & ~kWarmDemandPending) != generation;
            }
            if (generationStale) {
                if (status != GraphicsCreditWaitStatus::Closed) status = GraphicsCreditWaitStatus::Cancelled;
            } else {
                refreshRelied();
            }
            if (status == GraphicsCreditWaitStatus::Refused) {
                // The header promises sequence zero when the class was refused: a demand this
                // wait coalesced onto (pending or resolved) is not its deciding demand then.
                relied.demandSequence = 0U;
                relied.demandOutcome = std::nullopt;
            }
            if (waitedDemand != nullptr) *waitedDemand = relied;
            return status;
        };
        bool requested = false;
        std::unique_lock<std::mutex> waitLock(creditWaitMutex);
        for (;;) {
            if (cancel != nullptr && cancel->load(std::memory_order_acquire)) {
                return finish(GraphicsCreditWaitStatus::Cancelled);
            }
            if (closed.load(std::memory_order_acquire)) {
                return finish(GraphicsCreditWaitStatus::Closed);
            }
            if ((entry.admission.load(std::memory_order_acquire) & ~kWarmDemandPending) != generation)
                return finish(GraphicsCreditWaitStatus::Cancelled);
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
            {
                // Staging gate for tests: freeze this wait before its reliance refresh, without holding the wait
                // lock the I/O thread needs to assign and resolve the demands being staged around it.
                waitLock.unlock();
                GraphicsFramePlaneTestProbe::waitCreditWaitRefreshGate();
                waitLock.lock();
            }
#endif
            refreshRelied();
            const GraphicsClassState st = classState(bytes, alignment);
            if (st == GraphicsClassState::Refused) {
                return finish(GraphicsCreditWaitStatus::Refused);
            }
            if (wallet->availableCreditsFor(bytes, alignment) > 0U) {
                return finish(GraphicsCreditWaitStatus::Ready);
            }
            if (!requested) {
                const auto releases = wallet->probeClass(bytes, alignment).reservationReleases;
                bool needsDemand = false;
                bool generationLost = false;
                {
                    std::lock_guard<std::mutex> lock(classStateMutex);
                    if ((entry.admission.load(std::memory_order_acquire) & ~kWarmDemandPending) != generation) {
                        generationLost = true;
                    } else {
                        needsDemand = entry.queuedGeneration != generation
                            && (entry.pendingSequence == 0U || entry.pendingGeneration != generation)
                            && !noGrowthCurrent(entry, releases);
                        if (waitedDemand != nullptr && !needsDemand) {
                            relying = true;
                            if (entry.pendingSequence != 0U && entry.pendingGeneration == generation) {
                                reliedTicket = entry.pendingTicket;
                                relied.demandSequence = entry.pendingSequence;
                                relied.demandOutcome = std::nullopt;
                            } else if (entry.queuedGeneration == generation) {
                                reliedTicket = entry.queuedTicket;
                                relied.demandSequence = 0U;
                                relied.demandOutcome = std::nullopt;
                            } else {
                                reliedTicket = entry.lastResolvedTicket;
                                relied.demandSequence = entry.lastResolvedSequence;
                                relied.demandOutcome = effectiveOutcome(entry, releases);
                            }
                        }
                    }
                }
                if (generationLost) return finish(GraphicsCreditWaitStatus::Cancelled);
                if (needsDemand) {
                    // Queueing can race a fence. Drop the wait lock and validate the token under the sequence lock.
                    waitLock.unlock();
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
                    GraphicsFramePlaneTestProbe::waitColdDemandGate();
#endif
                    std::uint64_t queuedTicket = 0;
                    const auto status = queueDemand(entry, generation, &requested,
                        waitedDemand != nullptr ? &queuedTicket : nullptr);
                    if (status == GraphicsClassDemandStatus::Cancelled) return finish(GraphicsCreditWaitStatus::Cancelled);
                    if (status == GraphicsClassDemandStatus::Closed) return finish(GraphicsCreditWaitStatus::Closed);
                    if (status == GraphicsClassDemandStatus::Refused) return finish(GraphicsCreditWaitStatus::Refused);
                    if (waitedDemand != nullptr) {
                        // This wait queued its own demand (requested, so only that ticket counts from now
                        // on), or coalesced onto the demand already queued or pending in the race with
                        // queueDemand (requested stays false, so the stand-in reliance above still applies
                        // on later wakes). Either way it relies on that ticket now, whose sequence the I/O
                        // thread may not have assigned yet. The previous resolved sequence is not its decision.
                        relying = true;
                        reliedTicket = queuedTicket;
                        relied.demandSequence = 0U;
                        relied.demandOutcome = std::nullopt;
                    }
                    waitLock.lock();
                    continue; // Recheck wallet and fence before sleeping after dropping the wait lock.
                }
            }
            if (provisionalHeld != 0U
                && creditProgress(bytes, alignment, provisionalHeld) == GraphicsCreditProgress::SelfDependent) {
                return finish(GraphicsCreditWaitStatus::SelfDependent);
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return finish(GraphicsCreditWaitStatus::Timeout);
            }
            auto sliceUntil = deadline;
            if (cancel != nullptr) {
                const auto cancelSlice = now + std::chrono::milliseconds(10);
                if (cancelSlice < sliceUntil) {
                    sliceUntil = cancelSlice;
                }
            }
            (void)creditCv.wait_until(waitLock, sliceUntil);
        }
    }

    /** Called when the last local holder of a backing's lease drops; links Release into the intrusive outbox. */
    void enqueueRelease(const GraphicsLeaseId leaseId, const std::uint32_t generation) noexcept
    {
        FRAMEPLANE_TEST_PROBE(Release);
        if (closed.load(std::memory_order_acquire)) return;
        bool shouldWake = false;
        {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            const auto it = leaseRecords.find(leaseId);
            if (it == leaseRecords.end()) return;
            PeerLeaseRecord* const rec = it->second.get();
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            if (rec->generation != generation || outbox.isClosedLocked()) {
                return;
            }
            if (rec->releaseQueuedOrDone) {
                // Suppressed by an already-committed ReleaseBufferSet: recycle local record if idle.
                if (rec->releaseLink.isIdle()) recycleLeaseRecordLocked(leaseId);
                return;
            }
            OutboundBatch batch;
            batch.push(rec->releaseLink);
            if (outbox.commitLocked(batch, &shouldWake) == Outbox::CommitStatus::Committed) {
                rec->releaseQueuedOrDone = true;
            }
        }
        outbox.wakeOutsideLock(shouldWake);
    }

    static void releaseThunk(
        const std::weak_ptr<void>& owner, const std::uint64_t leaseId, const std::uint32_t generation) noexcept
    {
        if (const auto locked = owner.lock())
        {
            std::static_pointer_cast<Core>(locked)->enqueueRelease(leaseId, generation);
        }
    }

    [[nodiscard]] GraphicsSharedAllocation::FinalReleaseAction releaseHook(
        const PeerLeaseRecord& record) noexcept
    {
        return GraphicsSharedAllocation::FinalReleaseAction{
            weak_from_this(),
            record.leaseId,
            record.generation,
            &Core::releaseThunk
        };
    }

    [[nodiscard]] GraphicsPublishResult publishImpl(
        const Span<const GraphicsFrame* const> frames,
        const Span<const std::uint8_t> routeBytes)
    {
        FRAMEPLANE_TEST_PROBE(PeerPublish);
        if (!canWrite || !wallet) return GraphicsPublishResult::NotProducer;
        if (closed.load(std::memory_order_acquire)) return GraphicsPublishResult::Closed;
        if (routeBytes.size() > kMaxRouteBytes) return GraphicsPublishResult::RouteTooLarge;
        if (frames.empty() || frames.size() > GraphicsFrameWire::kMaxFrames) {
            return GraphicsPublishResult::InvalidBatch;
        }
        for (std::size_t i = 0; i < frames.size(); ++i) {
            if (frames[i] == nullptr) return GraphicsPublishResult::InvalidBatch;
        }

        std::lock_guard<std::mutex> pubLock(publishMutex);
        std::size_t leaseCount = wallet->takeSubmittedLeasesBatch(
            frames.data(), frames.size(), publishLeasesScratch.data(), publishScratchCap);
        std::size_t fixedMatchCount = 0U;
        if (leaseCount == 0U) {
            // Inspect fixed buffer slots without sealing them: encode and validate the full wire
            // payload first, and seal only when the outbox commit succeeds.
            leaseCount = inspectFixedSetLeases(
                frames.data(), frames.size(), publishLeasesScratch.data(), publishScratchCap,
                fixedMatchCount);
        }
        if (leaseCount == 0U) return GraphicsPublishResult::NoGrantedStorage;

        publishRangesScratch.clear();
        {
            std::lock_guard<std::mutex> lock(installMutex);
            for (std::size_t i = 0; i < leaseCount; ++i) {
                const GraphicsSubmittedLease& lease = publishLeasesScratch[i];
                const auto it = installs.find(lease.allocationId);
                if (it == installs.end() || it->second.mapping->data() == nullptr) {
                    return GraphicsPublishResult::EncodeFailed;
                }
                publishRangesScratch.push_back(LeaseSampleLocator::Range{
                    static_cast<const std::uint8_t*>(it->second.mapping->data()) + it->second.layout.payloadOffset,
                    it->second.layout.payloadCapacity});
            }
        }
        LeaseSampleLocator locator(publishRangesScratch.data(), publishRangesScratch.size());

        std::vector<std::uint8_t> wireBuf;
        std::size_t reserveTarget = 0U;
        {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            if (!freePublishBuffers.empty()) {
                wireBuf = std::move(freePublishBuffers.back());
                freePublishBuffers.pop_back();
            }
            reserveTarget = maxPublishWireBytes;
        }
        wireBuf.clear();
        if (wireBuf.capacity() < reserveTarget) {
            wireBuf.reserve(reserveTarget);
        }

        const auto returnBuffer = [&](std::vector<std::uint8_t>&& buf) noexcept {
            buf.clear();
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            if (freePublishBuffers.size() < freePublishBuffers.capacity()) {
                freePublishBuffers.push_back(std::move(buf));
            }
        };

        beginPublishMessage(
            wireBuf, publishLeasesScratch.data(), leaseCount,
            routeBytes.data(), routeBytes.size(), frames.size());
        for (std::size_t i = 0; i < frames.size(); ++i) {
            const std::size_t sizeOffset = beginPublishFrame(wireBuf);
            const auto bodyResult = writeGraphicsFrameRecord(*frames[i], locator, wireBuf);
            if (!bodyResult) {
                returnBuffer(std::move(wireBuf));
                return GraphicsPublishResult::EncodeFailed;
            }
            finishPublishFrame(wireBuf, sizeOffset, bodyResult.value());
        }

        bool shouldWake = false;
        Outbox::CommitStatus commitStatus = Outbox::CommitStatus::Closed;
        const GraphicsLeaseId leaderLeaseId = publishLeasesScratch[0].leaseId;
        const std::uint32_t leaderGeneration = publishLeasesScratch[0].generation;
        auto& sealedFixedRefs = sealedFixedRefsScratch;
        if (fixedMatchCount > 0U) {
            std::lock_guard<std::mutex> setLock(bufferSetMutex);
            bool allStillReady = true;
            for (std::size_t k = 0U; k < fixedMatchCount; ++k) {
                const FixedSlotMatch& m = fixedMatchesScratch[k];
                if (activeBufferSets.find(m.state->setId) == activeBufferSets.end()) {
                    allStillReady = false;
                    break;
                }
                std::lock_guard<std::mutex> slotLock(m.state->slotMutex);
                const FixedBufferSlot& slot = m.state->slots[m.slotIndex];
                if (slot.inFlight || !slot.writableAlias || slot.leaseId != m.leaseId
                    || slot.generation != m.generation) {
                    allStillReady = false;
                    break;
                }
            }
            if (allStillReady) {
                {
                    std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
                    if (wireBuf.size() > maxPublishWireBytes) {
                        maxPublishWireBytes = wireBuf.size();
                    }
                    const auto it = leaseRecords.find(leaderLeaseId);
                    if (it != leaseRecords.end()) {
                        PeerLeaseRecord* const rec = it->second.get();
                        std::lock_guard<std::mutex> outLock(outbox.mutex());
                        if (rec->generation == leaderGeneration && !rec->publishUsed && rec->publishLink.isIdle()) {
                            rec->publishBuffer = std::move(wireBuf);
                            rec->publishFrameCount = frames.size();
                            OutboundBatch batch;
                            batch.push(rec->publishLink);
                            commitStatus = outbox.commitLocked(batch, &shouldWake);
                            if (commitStatus == Outbox::CommitStatus::Committed) {
                                rec->publishUsed = true;
                            } else {
                                wireBuf = std::move(rec->publishBuffer);
                            }
                        }
                    }
                }
                if (commitStatus == Outbox::CommitStatus::Committed) {
                    for (std::size_t k = 0U; k < fixedMatchCount; ++k) {
                        const FixedSlotMatch& m = fixedMatchesScratch[k];
                        std::lock_guard<std::mutex> slotLock(m.state->slotMutex);
                        FixedBufferSlot& slot = m.state->slots[m.slotIndex];
                        slot.inFlight = true;
                        slot.leaseId = 0U;
                        slot.generation = 0U;
                        sealedFixedRefs.push_back(std::move(slot.writableAlias));
                        sealedFixedRefs.push_back(std::move(slot.writableBacking));
                    }
                }
            }
        } else {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            if (wireBuf.size() > maxPublishWireBytes) {
                maxPublishWireBytes = wireBuf.size();
            }
            const auto it = leaseRecords.find(leaderLeaseId);
            if (it != leaseRecords.end()) {
                PeerLeaseRecord* const rec = it->second.get();
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                if (rec->generation == leaderGeneration && !rec->publishUsed && rec->publishLink.isIdle()) {
                    rec->publishBuffer = std::move(wireBuf);
                    rec->publishFrameCount = frames.size();
                    OutboundBatch batch;
                    batch.push(rec->publishLink);
                    commitStatus = outbox.commitLocked(batch, &shouldWake);
                    if (commitStatus == Outbox::CommitStatus::Committed) {
                        rec->publishUsed = true;
                    } else {
                        wireBuf = std::move(rec->publishBuffer);
                    }
                }
            }
        }
        sealedFixedRefs.clear();
        if (!wireBuf.empty()) {
            returnBuffer(std::move(wireBuf));
        }
        outbox.wakeOutsideLock(shouldWake);
        if (commitStatus == Outbox::CommitStatus::StateViolation) {
            return GraphicsPublishResult::SendFailed;
        }
        if (commitStatus != Outbox::CommitStatus::Committed) {
            return GraphicsPublishResult::Closed;
        }
        return GraphicsPublishResult::Sent;
    }

    struct FixedAllocationCollect final
    {
        Span<const GraphicsAllocation*> items;
        std::size_t count = 0;
        bool overflow = false;

        template <typename T>
        void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
        {
            if (span.empty() || overflow) return;
            const GraphicsAllocation* const alloc = span.allocation().get();
            if (alloc == nullptr) {
                overflow = true;
                return;
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (items[i] == alloc) return;
            }
            if (count >= items.size()) {
                overflow = true;
                return;
            }
            items[count++] = alloc;
        }
    };

    [[nodiscard]] std::size_t inspectFixedSetLeases(
        const GraphicsFrame* const* const frames,
        const std::size_t frameCount,
        GraphicsSubmittedLease* const outLeases,
        const std::size_t maxLeases,
        std::size_t& outMatchCount) noexcept
    {
        outMatchCount = 0U;
        if (frames == nullptr || frameCount == 0U || outLeases == nullptr || maxLeases == 0U) return 0U;

        FixedAllocationCollect collected{{fixedAllocationsScratch.data(), maxLeases}};
        for (std::size_t i = 0; i < frameCount; ++i) {
            if (frames[i] == nullptr) return 0U;
            const std::size_t before = collected.count;
            graphics_frame_detail::forEachSpan(*frames[i], collected);
            if (collected.overflow || collected.count == before) return 0U;
        }
        if (collected.count == 0U || collected.count > maxLeases) return 0U;

        std::size_t outCount = 0U;
        {
            std::lock_guard<std::mutex> setLock(bufferSetMutex);
            if (activeBufferSets.empty()) return 0U;
            for (std::size_t k = 0; k < collected.count; ++k) {
                bool found = false;
                for (const auto& [setId, statePtr] : activeBufferSets) {
                    (void)setId;
                    std::lock_guard<std::mutex> slotLock(statePtr->slotMutex);
                    for (std::size_t idx = 0; idx < statePtr->slots.size(); ++idx) {
                        const FixedBufferSlot& slot = statePtr->slots[idx];
                        if (!slot.inFlight && slot.writableAlias
                            && slot.writableAlias.get() == collected.items[k]) {
                            fixedMatchesScratch[outMatchCount++] = FixedSlotMatch{
                                statePtr.get(), idx, slot.leaseId, slot.generation};
                            outLeases[outCount++] = GraphicsSubmittedLease{
                                slot.allocationId, slot.leaseId, slot.generation};
                            found = true;
                            break;
                        }
                    }
                    if (found) break;
                }
                if (!found) {
                    outMatchCount = 0U;
                    return 0U;
                }
            }
        }
        return outCount;
    }

    [[nodiscard]] GraphicsResult<std::unique_ptr<GraphicsFixedBufferSet>> createBufferSet(
        const std::size_t bytes,
        const std::size_t alignment,
        const std::size_t bufferCount,
        GraphicsFixedBufferSet::SlotReturnedCallback onSlotReturned)
    {
        if (!canWrite || bytes == 0U || alignment == 0U || (alignment & (alignment - 1U)) != 0U
            || bufferCount == 0U || bufferCount > (std::numeric_limits<std::uint32_t>::max)()) {
            return GraphicsFrameError::InvalidInput;
        }
        if (closed.load(std::memory_order_acquire) || goodbyeStarted.load(std::memory_order_acquire)) {
            return GraphicsFrameError::Disconnected;
        }
        // The reply arrives on the I/O thread, so a call from there would wait for itself.
        if (std::this_thread::get_id() == ioThread.get_id()) return GraphicsFrameError::InvalidInput;

        auto pending = std::make_shared<PendingCreateBufferSet>();
        pending->bytes = bytes;
        pending->alignment = alignment;
        pending->bufferCount = bufferCount;
        pending->onSlotReturned = std::move(onSlotReturned);

        bool shouldWake = false;
        Outbox::CommitStatus commitStatus = Outbox::CommitStatus::Closed;
        {
            std::lock_guard<std::mutex> lock(bufferSetMutex);
            if (closed.load(std::memory_order_acquire) || goodbyeStarted.load(std::memory_order_acquire)) {
                return GraphicsFrameError::Disconnected;
            }
            pending->requestId = nextBufferSetRequestId++;
            pending->link.bind(&outbox, pending.get(), OutboundKind::PeerCreateBufferSet);
            pendingBufferSetCreates.emplace(pending->requestId, pending);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            OutboundBatch batch;
            batch.push(pending->link);
            commitStatus = outbox.commitLocked(batch, &shouldWake);
            if (commitStatus != Outbox::CommitStatus::Committed) {
                pendingBufferSetCreates.erase(pending->requestId);
            }
        }
        outbox.wakeOutsideLock(shouldWake);
        if (commitStatus != Outbox::CommitStatus::Committed) {
            return GraphicsFrameError::Disconnected;
        }

#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        GraphicsFramePlaneTestProbe::bufferSetRequested.wait();
#endif
        // Closing completes the request as well. This thread never drops it: its link stays in the outbox until
        // the I/O thread has sent or unlinked it, and only then may the record go.
        std::unique_lock<std::mutex> lock(bufferSetMutex);
        bufferSetCv.wait(lock, [&] { return pending->completed; });
        return std::move(pending->result);
    }

    /**
     * Atomically retires @p setId against Publish and per-slot Release:
     *  - Under publishMutex -> bufferSetMutex -> leaseIndexMutex -> outbox.mutex(), erases the set
     *    from activeBufferSets, records @p setId in releasedBufferSets, marks every lease of @p setId
     *    as already released (suppressing any later per-slot Release after ReleaseBufferSet), and
     *    commits ReleaseBufferSet(@p setId) to the FIFO outbox in the same critical section.
     *  - Any Publish or per-slot Release committed earlier is strictly ahead of ReleaseBufferSet on
     *    the wire; any lease dropped afterwards (or any crossing BufferSetGrant) sends no Release.
     */
    void commitReleaseBufferSet(
        const GraphicsBufferSetId setId,
        const std::vector<GraphicsAllocationId>& slotAllocIds) noexcept
    {
        if (setId == 0U) return;
        bool shouldWake = false;
        {
            std::lock_guard<std::mutex> pubLock(publishMutex);
            std::lock_guard<std::mutex> setLock(bufferSetMutex);
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
            GraphicsFramePlaneTestProbe::bufferSetReleasing.wait();
#endif
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            activeBufferSets.erase(setId);
            std::size_t tracked = 0U;
            for (const GraphicsAllocationId allocId : slotAllocIds) {
                if (allocId == 0U) continue;
                if (allocToReleasedSet.emplace(allocId, setId).second) ++tracked;
            }
            if (tracked > 0U) releasedBufferSets[setId] += tracked;
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            for (auto& [leaseId, recPtr] : leaseRecords) {
                (void)leaseId;
                if (recPtr && recPtr->bufferSetId == setId) {
                    recPtr->releaseQueuedOrDone = true;
                }
            }
            if (!closed.load(std::memory_order_acquire) && !outbox.isClosedLocked()) {
                auto rec = std::make_unique<PendingReleaseBufferSet>();
                rec->setId = setId;
                PendingReleaseBufferSet* const raw = rec.get();
                rec->link.bind(&outbox, raw, OutboundKind::PeerReleaseBufferSet);
                auto inserted = pendingBufferSetReleases.emplace(raw, std::move(rec));
                OutboundBatch batch;
                batch.push(inserted.first->second->link);
                if (outbox.commitLocked(batch, &shouldWake) != Outbox::CommitStatus::Committed) {
                    pendingBufferSetReleases.erase(inserted.first);
                }
            }
        }
        outbox.wakeOutsideLock(shouldWake);
    }

    void releaseBufferSetState(const std::shared_ptr<FixedBufferSetState>& state) noexcept
    {
        if (!state) return;
        GraphicsFixedBufferSet::SlotReturnedCallback droppedCb;
        {
            std::unique_lock<std::mutex> cbLock(state->callbackMutex);
            if (state->released) return;
            state->released = true;
            if (state->callbackThread != std::this_thread::get_id()) {
                state->callbackCv.wait(cbLock, [&] { return state->callbacksInFlight == 0U; });
            }
            droppedCb = std::move(state->onSlotReturned);
        }
        droppedCb = {};

        const GraphicsBufferSetId setId = state->setId;
        std::vector<GraphicsAllocationId> slotAllocIds;
        {
            std::lock_guard<std::mutex> slotLock(state->slotMutex);
            slotAllocIds.reserve(state->slots.size());
            for (const auto& slot : state->slots) {
                if (slot.allocationId != 0U) slotAllocIds.push_back(slot.allocationId);
            }
        }
        // Commit ReleaseBufferSet atomically before dropping slot allocations: any per-slot Release
        // already queued stays ahead of ReleaseBufferSet in FIFO order, and none may follow it.
        commitReleaseBufferSet(setId, slotAllocIds);

        std::vector<GraphicsAllocationRef> droppedAllocations;
        {
            std::lock_guard<std::mutex> slotLock(state->slotMutex);
            droppedAllocations.reserve(state->slots.size() * 2U);
            for (auto& slot : state->slots) {
                slot.inFlight = true;
                slot.leaseId = 0U;
                slot.generation = 0U;
                if (slot.writableAlias) droppedAllocations.push_back(std::move(slot.writableAlias));
                if (slot.writableBacking) droppedAllocations.push_back(std::move(slot.writableBacking));
            }
        }
        droppedAllocations.clear();
    }

    [[nodiscard]] GraphicsResult<GraphicsFrameContext> beginFixedSlot(
        const std::shared_ptr<FixedBufferSetState>& state, const std::size_t index) noexcept
    {
        if (!state || closed.load(std::memory_order_acquire)) return GraphicsFrameError::Disconnected;
        GraphicsAllocationRef alias;
        {
            std::lock_guard<std::mutex> slotLock(state->slotMutex);
            if (index >= state->slots.size()) return GraphicsFrameError::InvalidInput;
            const FixedBufferSlot& slot = state->slots[index];
            if (slot.inFlight || !slot.writableAlias
                || slot.writableAlias->state() != GraphicsAllocationState::Writable) {
                return GraphicsFrameError::NoReadyCredit;
            }
            alias = slot.writableAlias;
        }
        FrameScopeAllocator* scopeSlot = nullptr;
        {
            std::lock_guard<std::mutex> poolLock(frameScopePool->mutex);
            if (!frameScopePool->freeSlots.empty()) {
                scopeSlot = frameScopePool->freeSlots.back();
                frameScopePool->freeSlots.pop_back();
            }
        }
        if (scopeSlot == nullptr) {
            scopeSlot = new (std::nothrow) FrameScopeAllocator();
            if (scopeSlot == nullptr) return GraphicsFrameError::Allocation;
        }
        scopeSlot->resetForCredit(std::move(alias), state->bytes, domainId, weak_from_this());
        std::shared_ptr<GraphicsFrameAllocator> alloc(
            scopeSlot,
            FrameScopeDeleter{frameScopePool},
            FrameScopeControlAllocator<char>{frameScopePool});
        return GraphicsFrameContext(std::move(alloc), producerContentPool);
    }

    [[nodiscard]] bool resetFixedSlot(
        const std::shared_ptr<FixedBufferSetState>& state, const std::size_t index) noexcept
    {
        if (!state) return false;
        GraphicsAllocationRef oldAlias;
        {
            std::lock_guard<std::mutex> slotLock(state->slotMutex);
            if (index >= state->slots.size()) return false;
            FixedBufferSlot& slot = state->slots[index];
            if (slot.inFlight || !slot.writableBacking) return false;
            if (slot.writableAlias && slot.writableAlias->state() == GraphicsAllocationState::Writable) {
                return true;
            }
            auto renewed = allocPool.createWritableAlias(slot.writableBacking);
            if (!renewed) return false;
            oldAlias = std::move(slot.writableAlias);
            slot.writableAlias = std::move(renewed).value();
        }
        oldAlias = {};
        return true;
    }

    [[nodiscard]] GraphicsPublishResult publish(
        const GraphicsFrame& frame,
        const Span<const std::uint8_t> routeBytes)
    {
        const GraphicsFrame* ptr = &frame;
        return publishImpl(Span<const GraphicsFrame* const>(&ptr, 1U), routeBytes);
    }

    [[nodiscard]] GraphicsPublishResult publishBatch(
        const Span<const GraphicsFrame* const> frames,
        const Span<const std::uint8_t> routeBytes)
    {
        return publishImpl(frames, routeBytes);
    }

    // -- Publication transaction ---------------------------------------------------------------

    /** Finds or adds the entry of the lease @p leaseId; null when the table is full. publishMutex held. */
    [[nodiscard]] TxnEntry* findOrAddTxnEntry(const GraphicsLeaseId leaseId)
    {
        for (TxnEntry& entry : txnEntries) {
            if (entry.leaseId == leaseId) return &entry;
        }
        if (txnEntries.size() >= GraphicsFrameWire::kMaxStorageRefs) return nullptr;
        txnEntries.emplace_back();
        txnEntries.back().leaseId = leaseId;
        return &txnEntries.back();
    }

    /** Classifies one span of the transaction and records its storage; Sent means accepted. publishMutex held. */
    [[nodiscard]] GraphicsPublishResult classifySpan(
        const GraphicsAllocationRef& allocation, const void* const data, const std::size_t bytes)
    {
        const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(allocation.get());
        if (shared == nullptr) return GraphicsPublishResult::NotShareable;
        if (shared->isReadOnlyView()) {
            const GraphicsSharedProvenance& provenance = shared->provenance();
            if (provenance.kind != GraphicsSharedProvenance::Kind::PeerReadLease) return GraphicsPublishResult::NotShareable;
            if (checkBorrowed(allocation, data, bytes) != GraphicsBorrowCheck::Authorized) {
                return GraphicsPublishResult::ReferenceNotAuthorized;
            }
            TxnEntry* const existing = findOrAddTxnEntry(provenance.leaseId);
            if (existing == nullptr) return GraphicsPublishResult::InvalidBatch;
            if (existing->allocation == nullptr) {
                existing->role = StorageRole::Reader;
                existing->allocationId = provenance.allocationId;
                existing->generation = provenance.generation;
                existing->allocation = allocation.get();
                existing->base = reinterpret_cast<const std::uint8_t*>(shared->base());
                existing->capacity = shared->capacity();
                existing->extentBegin = txnExtents.size();
                std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
                const auto it = leaseRecords.find(provenance.leaseId);
                if (it == leaseRecords.end() || !it->second->readLease) return GraphicsPublishResult::ReferenceNotAuthorized;
                for (const PeerLeaseRecord::Extent& extent : it->second->extents) {
                    txnExtents.push_back(TxnExtent{extent.begin, extent.end});
                }
                existing->extentCount = txnExtents.size() - existing->extentBegin;
            } else if (existing->role != StorageRole::Reader || existing->allocation != allocation.get()) {
                return GraphicsPublishResult::InvalidBatch;
            }
            return GraphicsPublishResult::Sent;
        }

        if (shared->domainId() != domainId || !shared->belongsToReleaseOwner(weak_from_this())) {
            return GraphicsPublishResult::NotShareable;
        }
        std::uint64_t leaseId = 0;
        std::uint32_t generation = 0;
        if (!shared->peerWriterLease(&leaseId, &generation)) return GraphicsPublishResult::NotShareable;
        TxnEntry* const existing = findOrAddTxnEntry(leaseId);
        if (existing == nullptr) return GraphicsPublishResult::InvalidBatch;
        if (existing->allocation == nullptr) {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            const auto it = leaseRecords.find(leaseId);
            if (it == leaseRecords.end() || it->second->generation != generation || it->second->writeAllocationId == 0U
                || it->second->releaseQueuedOrDone) {
                return GraphicsPublishResult::NoGrantedStorage;
            }
            existing->role = it->second->publishUsed ? StorageRole::Published : StorageRole::Writer;
            existing->allocationId = it->second->writeAllocationId;
            existing->generation = generation;
            existing->allocation = allocation.get();
            existing->base = reinterpret_cast<const std::uint8_t*>(shared->base());
            existing->capacity = shared->capacity();
        } else if (existing->role == StorageRole::Reader || existing->allocation != allocation.get()) {
            return GraphicsPublishResult::InvalidBatch;
        }
        return GraphicsPublishResult::Sent;
    }

    struct TxnCollect final
    {
        Core* core = nullptr;
        GraphicsPublishResult error = GraphicsPublishResult::Sent;

        template <typename T>
        void operator()(const GraphicsSpan<T>& span, const std::size_t, const std::size_t) noexcept
        {
            if (span.empty() || error != GraphicsPublishResult::Sent) return;
            if (!span.allocation()) {
                error = GraphicsPublishResult::NotShareable;
                return;
            }
            try {
                error = core->classifySpan(span.allocation(), span.data(), span.sizeBytes());
            } catch (const std::bad_alloc&) {
                error = GraphicsPublishResult::InvalidBatch;
            }
        }
    };

    [[nodiscard]] TxnRecord* acquireTxnRecord()
    {
        std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
        TxnRecord* record = nullptr;
        if (!txnFree.empty()) {
            record = txnFree.back();
            txnFree.pop_back();
        } else if (txnRecords.size() < options.maxTransactionRecords) {
            auto fresh = std::make_unique<TxnRecord>();
            fresh->link.bind(&outbox, fresh.get(), OutboundKind::PeerTransaction);
            record = fresh.get();
            txnRecords.push_back(std::move(fresh));
        } else {
            return nullptr;
        }
        ++txnInFlight;
        if (txnInFlight > txnInFlightPeak) txnInFlightPeak = txnInFlight;
        return record;
    }

    /** Gives back a record whose message was never committed. */
    void releaseUncommittedTxnRecord(TxnRecord* const record) noexcept
    {
        std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
        record->buffer.clear();
        record->frameCount = 0;
        if (txnInFlight > 0U) --txnInFlight;
        if (txnFree.size() < txnFree.capacity()) txnFree.push_back(record);
    }

    [[nodiscard]] GraphicsPublishResult publishTransaction(
        const Span<const GraphicsFrame* const> frames,
        const Span<const std::uint8_t> routeBytes)
    {
        if (!canWrite || !wallet) return GraphicsPublishResult::NotProducer;
        if (closed.load(std::memory_order_acquire)) return GraphicsPublishResult::Closed;
        if (routeBytes.size() > kMaxRouteBytes) return GraphicsPublishResult::RouteTooLarge;
        if (frames.empty() || frames.size() > GraphicsFrameWire::kMaxFrames) return GraphicsPublishResult::InvalidBatch;
        for (std::size_t i = 0; i < frames.size(); ++i) {
            if (frames[i] == nullptr) return GraphicsPublishResult::InvalidBatch;
        }

        std::lock_guard<std::mutex> pubLock(publishMutex);
        const auto aborted = [this](const GraphicsPublishResult result) noexcept {
            statTransactionsAborted.fetch_add(1U, std::memory_order_relaxed);
            return result;
        };

        // 1. Classify every span and check every reference. Nothing is consumed, sealed or sent yet.
        txnEntries.clear();
        txnExtents.clear();
        try {
            TxnCollect collect{this};
            for (std::size_t i = 0; i < frames.size(); ++i) {
                graphics_frame_detail::forEachSpan(*frames[i], collect);
                if (collect.error != GraphicsPublishResult::Sent) return aborted(collect.error);
            }
        } catch (const std::bad_alloc&) {
            return aborted(GraphicsPublishResult::InvalidBatch);
        }
        if (txnEntries.empty()) return aborted(GraphicsPublishResult::InvalidBatch);

        // 2. A bounded outbox record of the transaction's own; it never borrows a writer lease.
        TxnRecord* const record = acquireTxnRecord();
        if (record == nullptr) return aborted(GraphicsPublishResult::OutboxFull);

        // 3. Encode the whole message against the table. Any structural failure still leaves everything untouched.
        txnWriterAllocations.clear();
        try {
            txnRefs.clear();
            for (const TxnEntry& entry : txnEntries) {
                txnRefs.push_back(PublishStorageRef{
                    GraphicsSubmittedLease{entry.allocationId, entry.leaseId, entry.generation}, entry.role});
                if (entry.role == StorageRole::Writer) txnWriterAllocations.push_back(entry.allocation);
            }
            beginPublishMessage(
                record->buffer, txnRefs.data(), txnRefs.size(), routeBytes.data(), routeBytes.size(), frames.size());
            const TransactionLocator locator(txnEntries.data(), txnEntries.size(), txnExtents.data());
            for (std::size_t i = 0; i < frames.size(); ++i) {
                const std::size_t sizeOffset = beginPublishFrame(record->buffer);
                const auto bodyResult = writeGraphicsFrameRecord(*frames[i], locator, record->buffer);
                if (!bodyResult) {
                    releaseUncommittedTxnRecord(record);
                    return aborted(GraphicsPublishResult::EncodeFailed);
                }
                finishPublishFrame(record->buffer, sizeOffset, bodyResult.value());
            }
        } catch (const std::bad_alloc&) {
            releaseUncommittedTxnRecord(record);
            return aborted(GraphicsPublishResult::EncodeFailed);
        }
        if (FRAMEPLANE_TEST_FAULT(PeerBeforeSeal)) {
            releaseUncommittedTxnRecord(record);
            return aborted(GraphicsPublishResult::Aborted);
        }

        // 4. The seal: all of this transaction's new writer credits or none, submit-once.
        const std::size_t writerCount = txnWriterAllocations.size();
        if (writerCount > 0U) {
            try {
                if (txnLeases.size() < writerCount) txnLeases.resize(writerCount);
            } catch (const std::bad_alloc&) {
                releaseUncommittedTxnRecord(record);
                return aborted(GraphicsPublishResult::EncodeFailed);
            }
            if (FRAMEPLANE_TEST_FAULT(PeerSeal)
                || wallet->takeSubmittedLeasesExact(
                       txnWriterAllocations.data(), writerCount, txnLeases.data(), txnLeases.size()) != writerCount) {
                releaseUncommittedTxnRecord(record);
                return aborted(GraphicsPublishResult::NoGrantedStorage);
            }
        }

        // 5. Commit the one record to the outbox. From here the credits are sealed: a refusal is SealedNotSent.
        bool shouldWake = false;
        Outbox::CommitStatus commitStatus = Outbox::CommitStatus::Closed;
        const bool injectedRefusal = FRAMEPLANE_TEST_FAULT(PeerEnqueue);
        {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            if (!injectedRefusal) {
                record->frameCount = frames.size();
                OutboundBatch batch;
                batch.push(record->link);
                commitStatus = outbox.commitLocked(batch, &shouldWake);
            }
            if (commitStatus == Outbox::CommitStatus::Committed) {
                for (const TxnEntry& entry : txnEntries) {
                    if (entry.role != StorageRole::Writer) continue;
                    const auto it = leaseRecords.find(entry.leaseId);
                    if (it != leaseRecords.end()) it->second->publishUsed = true;
                }
            }
        }
        outbox.wakeOutsideLock(shouldWake);
        if (commitStatus != Outbox::CommitStatus::Committed) {
            releaseUncommittedTxnRecord(record);
            statTransactionsAborted.fetch_add(1U, std::memory_order_relaxed);
            if (commitStatus == Outbox::CommitStatus::StateViolation) return GraphicsPublishResult::SendFailed;
            return writerCount > 0U ? GraphicsPublishResult::SealedNotSent
                                    : (injectedRefusal ? GraphicsPublishResult::Aborted : GraphicsPublishResult::Closed);
        }
        statTransactionsSent.fetch_add(1U, std::memory_order_relaxed);
        return GraphicsPublishResult::Sent;
    }

    /** Authority for a wallet-built frame to reuse an existing backing as it is; see GraphicsBorrowAuthority. */
    [[nodiscard]] bool authorizes(const GraphicsAllocation& allocation) const noexcept override
    {
        if (closed.load(std::memory_order_acquire)) return false;
        const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(&allocation);
        if (shared == nullptr || shared->domainId() != domainId || !shared->belongsToReleaseOwner(weak_from_this())) {
            return false;
        }
        std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
        if (shared->isReadOnlyView()) {
            const GraphicsSharedProvenance& provenance = shared->provenance();
            if (provenance.kind != GraphicsSharedProvenance::Kind::PeerReadLease || provenance.issuerId != epoch) return false;
            const auto it = leaseRecords.find(provenance.leaseId);
            return it != leaseRecords.end() && it->second->readLease && !it->second->releaseQueuedOrDone
                && it->second->readAllocationId == provenance.allocationId
                && it->second->generation == provenance.generation;
        }
        std::uint64_t leaseId = 0;
        std::uint32_t generation = 0;
        if (!shared->peerWriterLease(&leaseId, &generation)) return false;
        const auto it = leaseRecords.find(leaseId);
        return it != leaseRecords.end() && it->second->generation == generation && it->second->writeAllocationId != 0U
            && !it->second->releaseQueuedOrDone;
    }

    void goodbye() noexcept
    {
        {
            std::lock_guard<std::mutex> lock(outbox.mutex());
            if (goodbyeQueued || localCloseRequested || closed.load(std::memory_order_acquire)) return;
            goodbyeQueued = true;
            goodbyeStarted.store(true, std::memory_order_release);
            outbox.closePublishAndRequestAdmissionLocked();
        }
        // Dropping the unused credits emits their final-release hooks ahead of Goodbye before closing Release admission.
        if (wallet) wallet->shutdown();
        notifyWaiters();
        bool enqueueGoodbye = false;
        {
            std::lock_guard<std::mutex> lock(outbox.mutex());
            enqueueGoodbye = !localCloseRequested && !closed.load(std::memory_order_acquire);
            if (!enqueueGoodbye) {
                outbox.closeAllAdmissionLocked();
            }
        }
        if (enqueueGoodbye) {
            (void)outbox.commitGoodbyeAndCloseReleaseAdmission(goodbyeLink);
        }
    }

    /** Resolve locally when the transport can no longer deliver a terminal result. */
    void resolvePendingClosed() noexcept
    {
        {
            std::lock_guard<std::mutex> lock(classStateMutex);
            for (const auto& entry : demandEntries) {
                entry->admission.store(0U, std::memory_order_release);
                entry->queuedGeneration = 0U;
                entry->queuedTicket = 0U;
                if (entry->pendingSequence != 0U) {
                    entry->lastResolvedSequence = entry->pendingSequence;
                    entry->lastResolvedTicket = entry->pendingTicket;
                    entry->pendingSequence = 0U;
                    entry->pendingTicket = 0U;
                    entry->lastOutcome = ClassDemandOutcome::Closed;
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(bufferSetMutex);
            for (auto& [reqId, pending] : pendingBufferSetCreates) {
                (void)reqId;
                if (!pending->completed) {
                    pending->result = GraphicsFrameError::Disconnected;
                    pending->completed = true;
                }
            }
        }
        bufferSetCv.notify_all();
        notifyWaiters();
    }

    void close() noexcept
    {
        {
            std::lock_guard<std::mutex> lock(outbox.mutex());
            if (!closed.load(std::memory_order_acquire)) {
                localCloseRequested = true;
                localClose.store(true, std::memory_order_release);
            }
            outbox.closeAllAdmissionLocked();
        }
        closed.store(true, std::memory_order_release);
        resolvePendingClosed();
        if (wallet) wallet->shutdown();
        channel->close();
    }

    // -- I/O loop ----------------------------------------------------------------------------------

    bool fail(const GraphicsSessionEndReason reason, const GraphicsProtocolError error, PlaneText text = {})
    {
        if (!endSet) {
            endSet = true;
            endReason = reason;
            protocolError = error;
            endDetail = std::move(text);
        }
        // Closing at once keeps the release hooks of anything dropped during cleanup from sending.
        closed.store(true, std::memory_order_release);
        channel->close();
        return false;
    }

    bool protocolFail(const GraphicsProtocolError error, PlaneText text = {})
    {
        return fail(GraphicsSessionEndReason::ProtocolError, error, std::move(text));
    }

    [[nodiscard]] GraphicsSessionEndReason closedReason() const
    {
        if (localClose.load(std::memory_order_acquire)) return GraphicsSessionEndReason::LocalClose;
        if (goodbyeWritten) return GraphicsSessionEndReason::CleanGoodbye;
        return GraphicsSessionEndReason::PeerClosed;
    }

    void armStartedLink(OutboundLink& link, PlaneChannel::TxCursor& tx) noexcept
    {
        tx.reset();
        switch (link.kind) {
        case OutboundKind::PeerCreditRequest: {
            const auto* const slot = static_cast<const ClassDemandEntry*>(link.record);
            const std::size_t wireBytes = encodeCreditRequestInline(
                controlTxBuffer.data(), slot->bytes, slot->alignment);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::PeerClassDemand: {
            const auto* const entry = static_cast<const ClassDemandEntry*>(link.record);
            const std::size_t wireBytes = encodeClassDemandInline(
                controlTxBuffer.data(), entry->bytes, entry->alignment, entry->pendingSequence);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::PeerPublish: {
            const auto* const rec = static_cast<const PeerLeaseRecord*>(link.record);
            tx.slices[0] = PlaneChannel::TxSlice{
                reinterpret_cast<const char*>(rec->publishBuffer.data()),
                rec->publishBuffer.size()};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::PeerTransaction: {
            const auto* const rec = static_cast<const TxnRecord*>(link.record);
            tx.slices[0] = PlaneChannel::TxSlice{
                reinterpret_cast<const char*>(rec->buffer.data()),
                rec->buffer.size()};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::PeerRelease: {
            const auto* const rec = static_cast<const PeerLeaseRecord*>(link.record);
            const std::size_t wireBytes = encodeReleaseInline(
                controlTxBuffer.data(), rec->leaseId, rec->generation);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::PeerGoodbye: {
            const std::size_t wireBytes = encodeGoodbyeInline(controlTxBuffer.data(), grantsReceivedIoThread);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::PeerCreateBufferSet: {
            const auto* const req = static_cast<const PendingCreateBufferSet*>(link.record);
            const std::size_t wireBytes = encodeCreateBufferSetInline(
                controlTxBuffer.data(), req->requestId, req->bytes, req->alignment,
                static_cast<std::uint32_t>(req->bufferCount));
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::PeerReleaseBufferSet: {
            const auto* const rel = static_cast<const PendingReleaseBufferSet*>(link.record);
            const std::size_t wireBytes = encodeReleaseBufferSetInline(controlTxBuffer.data(), rel->setId);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::PeerClassRetired: {
            const auto* const reply = static_cast<const ClassRetiredReply*>(link.record);
            const std::size_t wireBytes = encodeClassRetiredInline(
                controlTxBuffer.data(), reply->bytes, reply->alignment, reply->revision, reply->forgotten);
            tx.slices[0] = PlaneChannel::TxSlice{controlTxBuffer.data(), wireBytes};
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
        case OutboundKind::PeerCreditRequest: {
            auto* const slot = static_cast<ClassDemandEntry*>(link.record);
            {
                std::lock_guard<std::mutex> clsLock(classStateMutex);
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                outbox.completeLocked(link);
                slot->creditRequestPending = false;
            }
            statCreditRequests.fetch_add(1U, std::memory_order_relaxed);
            break;
        }
        case OutboundKind::PeerClassDemand: {
            auto* const entry = static_cast<ClassDemandEntry*>(link.record);
            {
                std::lock_guard<std::mutex> clsLock(classStateMutex);
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                outbox.completeLocked(link);
                entry->linkInFlight = false;
            }
            break;
        }
        case OutboundKind::PeerPublish: {
            FRAMEPLANE_TEST_PROBE(PeerPublish);
            auto* const rec = static_cast<PeerLeaseRecord*>(link.record);
            const GraphicsLeaseId lid = rec->leaseId;
            const std::size_t frameCount = rec->publishFrameCount;
            std::vector<std::uint8_t> recycledBuf;
            {
                std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    outbox.completeLocked(link);
                    recycledBuf = std::move(rec->publishBuffer);
                }
                recycledBuf.clear();
                if (!recycledBuf.capacity()) {
                    // Nothing to pool.
                } else if (freePublishBuffers.size() < freePublishBuffers.capacity()) {
                    freePublishBuffers.push_back(std::move(recycledBuf));
                }
                if (rec->releaseQueuedOrDone) {
                    recycleLeaseRecordLocked(lid);
                }
            }
            statFrames.fetch_add(frameCount, std::memory_order_relaxed);
            break;
        }
        case OutboundKind::PeerTransaction: {
            auto* const rec = static_cast<TxnRecord*>(link.record);
            const std::size_t frameCount = rec->frameCount;
            {
                std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    outbox.completeLocked(link);
                }
                rec->buffer.clear();
                rec->frameCount = 0;
                if (txnInFlight > 0U) --txnInFlight;
                if (txnFree.size() < txnFree.capacity()) txnFree.push_back(rec);
            }
            statFrames.fetch_add(frameCount, std::memory_order_relaxed);
            break;
        }
        case OutboundKind::PeerRelease: {
            FRAMEPLANE_TEST_PROBE(PeerPublish);
            auto* const rec = static_cast<PeerLeaseRecord*>(link.record);
            const GraphicsLeaseId lid = rec->leaseId;
            {
                std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    outbox.completeLocked(link);
                }
                if (rec->releaseQueuedOrDone) {
                    recycleLeaseRecordLocked(lid);
                }
            }
            statReleases.fetch_add(1U, std::memory_order_relaxed);
            break;
        }
        case OutboundKind::PeerGoodbye:
            outbox.complete(link);
            goodbyeWritten = true;
            goodbyeDeadline = std::chrono::steady_clock::now()
                + std::chrono::milliseconds(kGracefulGoodbyeTimeoutMs);
            break;
        case OutboundKind::PeerCreateBufferSet: {
            auto* const req = static_cast<PendingCreateBufferSet*>(link.record);
            std::shared_ptr<PendingCreateBufferSet> dropped;
            {
                std::lock_guard<std::mutex> lock(bufferSetMutex);
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    outbox.completeLocked(link);
                }
                req->linkDone = true;
                if (req->completed) {
                    const auto it = pendingBufferSetCreates.find(req->requestId);
                    if (it != pendingBufferSetCreates.end()) {
                        dropped = std::move(it->second);
                        pendingBufferSetCreates.erase(it);
                    }
                }
            }
            dropped.reset();
            break;
        }
        case OutboundKind::PeerReleaseBufferSet: {
            auto* const rel = static_cast<PendingReleaseBufferSet*>(link.record);
            std::unique_ptr<PendingReleaseBufferSet> dropped;
            {
                std::lock_guard<std::mutex> lock(bufferSetMutex);
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    outbox.completeLocked(link);
                }
                const auto it = pendingBufferSetReleases.find(rel);
                if (it != pendingBufferSetReleases.end()) {
                    dropped = std::move(it->second);
                    pendingBufferSetReleases.erase(it);
                }
            }
            dropped.reset();
            break;
        }
        case OutboundKind::PeerClassRetired: {
            auto* const reply = static_cast<ClassRetiredReply*>(link.record);
            outbox.complete(link);
            reply->nextFree = classRetiredFreeHead;
            classRetiredFreeHead = reply;
            break;
        }
        default:
            outbox.complete(link);
            break;
        }
    }

    void reapOutboxAndRecords(PlaneChannel::TxCursor* const activeTx) noexcept
    {
        closed.store(true, std::memory_order_release);
        outbox.closeAllAdmission();
        channel->close();
        if (activeTx != nullptr) {
            activeTx->reset();
        }
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        GraphicsFramePlaneTestProbe::peerReap.wait();
#endif
        LeaseRecordMap droppedLeases;
        std::vector<LeaseRecordMap::node_type> droppedFreeNodes;
        std::unordered_map<std::uint64_t, std::shared_ptr<PendingCreateBufferSet>> droppedCreates;
        std::unordered_map<PendingReleaseBufferSet*, std::unique_ptr<PendingReleaseBufferSet>> droppedReleases;
        {
            std::lock_guard<std::mutex> clsLock(classStateMutex);
            std::lock_guard<std::mutex> setLock(bufferSetMutex);
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            OutboundLink* detached = outbox.unlinkAllLocked();
            while (detached != nullptr) {
                OutboundLink* const nxt = detached->batchNext;
                detached->batchNext = nullptr;
                detached = nxt;
            }
            for (const auto& owned : demandEntryStorage) {
                owned->creditRequestPending = false;
                owned->linkInFlight = false;
            }
            droppedLeases.swap(leaseRecords);
            droppedFreeNodes.swap(freeLeaseNodes);
            for (auto& [reqId, pending] : pendingBufferSetCreates) {
                (void)reqId;
                if (!pending->completed) {
                    pending->result = GraphicsFrameError::Disconnected;
                    pending->completed = true;
                }
            }
            droppedCreates.swap(pendingBufferSetCreates);
            droppedReleases.swap(pendingBufferSetReleases);
        }
        stagedBufferSets.clear();
        droppedLeases.clear();
        droppedFreeNodes.clear();
        droppedCreates.clear();
        droppedReleases.clear();
        bufferSetCv.notify_all();
        notifyWaiters();
    }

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
        bool running = !outbox.hasStateViolation();

        while (running) {
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
            GraphicsFramePlaneTestProbe::waitPeerPumpGate();
#endif
            if (outbox.hasStateViolation()) {
                protocolFail(GraphicsProtocolError::OutboundStateViolation,
                    GE_PLANE_TEXT("Outbound link state violation."));
                break;
            }
            if (canWrite) serviceClassDemands();
            if (startedLink == nullptr) {
                startedLink = outbox.startNext();
                if (startedLink != nullptr) {
                    armStartedLink(*startedLink, activeTx);
                }
            }

            PlaneChannel::DuplexDeadline deadline{kReceiveSliceMs};
            if (warmDemandDeadline != std::chrono::steady_clock::time_point::max()) {
                const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
                    warmDemandDeadline - std::chrono::steady_clock::now()).count();
                deadline.timeoutMs = static_cast<int>(std::clamp<std::int64_t>(remaining, 0, kReceiveSliceMs));
            }
            if (goodbyeWritten && startedLink == nullptr) {
                const auto remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    goodbyeDeadline - std::chrono::steady_clock::now()).count();
                if (remainingMs <= 0) {
                    fail(GraphicsSessionEndReason::CleanGoodbye, GraphicsProtocolError::None);
                    break;
                }
                deadline.timeoutMs = std::min(deadline.timeoutMs, static_cast<int>(remainingMs));
            }

            PlaneChannel::RxFrameView rx{};
            PlaneChannel::IpcFailure failure{};
            const auto events = channel->pumpDuplex(
                startedLink != nullptr ? &activeTx : nullptr, &rx, deadline, &failure);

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

    bool handleMessage(PlaneChannel::RxFrameView& rx)
    {
        const auto payload = detail::borrowBytes(rx.data, rx.size);
        MessageType type{};
        switch (peekMessageHeader(payload, &type)) {
        case MessageHeaderStatus::Ok:
            break;
        case MessageHeaderStatus::UnknownType:
            rx.descriptor.reset();
            return protocolFail(GraphicsProtocolError::UnknownMessageType, GE_PLANE_TEXT("Unknown message type."));
        case MessageHeaderStatus::Truncated:
        case MessageHeaderStatus::BadFlags:
            rx.descriptor.reset();
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed message header."));
        }
        if (type != MessageType::Install && rx.descriptor.has_value()) {
            rx.descriptor.reset();
            return protocolFail(GraphicsProtocolError::UnsolicitedDescriptor, GE_PLANE_TEXT("Unexpected region descriptor."));
        }
        switch (type) {
        case MessageType::Install:
            return handleInstall(rx, payload);
        case MessageType::Retire:
            return handleRetire(payload);
        case MessageType::Grant:
            if (canWrite) return handleGrant(payload);
            break;
        case MessageType::Frame:
            if (canRead) return handleFrame(payload);
            break;
        case MessageType::Reclaim:
            if (canWrite) return handleReclaim(payload);
            break;
        case MessageType::ClassUpdate:
            if (canWrite) return handleClassUpdate(payload);
            break;
        case MessageType::ClassDemandResult:
            if (canWrite) return handleClassDemandResult(payload);
            break;
        case MessageType::ClassRefused:
            if (canWrite) return handleClassRefused(payload);
            break;
        case MessageType::ClassRetire:
            if (canWrite) return handleClassRetire(payload);
            break;
        case MessageType::BufferSetGrant:
            if (canWrite) return handleBufferSetGrant(payload);
            break;
        case MessageType::BufferSetCreated:
            if (canWrite) return handleBufferSetCreated(payload);
            break;
        default:
            break;
        }
        return protocolFail(GraphicsProtocolError::UnexpectedMessage,
            detail::formatText("Message type %1 is not valid here.", static_cast<int>(type)));
    }

    /**
     * Records one backing that could not be mapped here as a typed per-class provisioning failure. The session,
     * every other class and every other route keep working: a later Grant or Frame naming the backing is dropped,
     * the host lease stays outstanding and charged on both sides (so the target stays bounded and nothing retries
     * the same backing), and the class carries PlatformAllocation evidence scoped like a host no-growth outcome.
     * I/O thread only.
     */
    void recordInstallProvisioningFailure(const GraphicsAllocationId allocationId, const bool writable,
        const std::size_t bytes, const std::size_t alignment)
    {
        statInstallFailures.fetch_add(1U, std::memory_order_relaxed);
        bool inserted = false;
        {
            std::lock_guard<std::mutex> lock(installMutex);
            if (writable) {
                inserted = failedWritableInstalls.try_emplace(
                    allocationId, FailedWritableInstall{bytes, alignment, 0U}).second;
            } else {
                inserted = failedReadInstalls.try_emplace(allocationId, bytes, alignment).second;
            }
        }
        std::uint64_t pendingSequence = 0;
        if (writable && wallet) {
            try {
                std::lock_guard<std::mutex> lock(classStateMutex);
                if (inserted) {
                    bool declared = false;
                    for (const GraphicsBackingClass& cls : classes) {
                        if (cls.bytes == bytes && cls.alignment == alignment) {
                            declared = true;
                            break;
                        }
                    }
                    if (ClassDemandEntry* entry = ensureDemandEntry(bytes, alignment, declared)) {
                        const std::uint64_t failureGeneration =
                            entry->admission.load(std::memory_order_acquire) & ~kWarmDemandPending;
                        {
                            // Stamp this backing with its failure generation, under the class lock that
                            // serializes it against a fence, so its Retire later decrements exactly the
                            // claim (if any) this failure belongs to.
                            std::lock_guard<std::mutex> installLock(installMutex);
                            const auto failedIt = failedWritableInstalls.find(allocationId);
                            if (failedIt != failedWritableInstalls.end())
                                failedIt->second.failureGeneration = failureGeneration;
                        }
                        ++entry->provisioningFailedBackings;
                        if (!entry->provisioningFailed) {
                            entry->provisioningFailed = true;
                            entry->provisioningEvidence = {GraphicsResourceComponent::Peer,
                                GraphicsResourceCause::PlatformAllocation};
                            entry->provisioningFailureGeneration = failureGeneration;
                            entry->provisioningFailureSerial =
                                wallet->probeClass(bytes, alignment).reservationReleases;
                            entry->provisioningClaimBackings = 1U;
                        } else {
                            ++entry->provisioningClaimBackings;
                        }
                        pendingSequence = entry->pendingSequence;
                    }
                }
            } catch (const std::bad_alloc&) {
            }
        }
        if (options.onResourceObservation) {
            GraphicsFrameResourceObservation observation;
            observation.transition = GraphicsResourceTransition::InstallFailed;
            observation.evidence = {GraphicsResourceComponent::Peer,
                GraphicsResourceCause::PlatformAllocation};
            observation.peerId = peerId;
            observation.epoch = epoch;
            observation.bytes = bytes;
            observation.alignment = alignment;
            if (pendingSequence != 0U) observation.demandSequence = pendingSequence;
            observation.demandOutcome = ClassDemandOutcome::PlatformAllocation;
            options.onResourceObservation(observation);
        }
        notifyWaiters();
    }

    bool handleInstall(PlaneChannel::RxFrameView& rx, PlaneBytesView payload)
    {
        if (!rx.descriptor.has_value()) {
            return protocolFail(GraphicsProtocolError::MissingDescriptor, GE_PLANE_TEXT("Install carries no descriptor."));
        }
        InstallMessage install;
        if (!decodeInstall(payload, &install)) {
            rx.descriptor.reset();
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed Install."));
        }
        GraphicsSharedAllocation::SharedLayout layout;
        if (!toLayout(install.mappedBytes, install.payloadOffset, install.payloadCapacity, install.alignment, &layout)) {
            rx.descriptor.reset();
            return protocolFail(GraphicsProtocolError::InstallRejected, GE_PLANE_TEXT("Install layout is out of range."));
        }
        const bool writable = install.access == GraphicsBackingAccess::Writable;
        if (writable ? !canWrite : !canRead) {
            rx.descriptor.reset();
            return protocolFail(GraphicsProtocolError::InstallRejected,
                GE_PLANE_TEXT("Install access is outside the capabilities of this session."));
        }
        auto& table = writable ? installs : readInstalls;
        {
            std::lock_guard<std::mutex> lock(installMutex);
            if (table.count(install.allocationId) != 0U) {
                rx.descriptor.reset();
                return protocolFail(GraphicsProtocolError::InstallRejected,
                    detail::formatText("Backing %1 is installed twice.", install.allocationId));
            }
            const bool alreadyFailed = writable
                ? failedWritableInstalls.count(install.allocationId) != 0U
                : failedReadInstalls.count(install.allocationId) != 0U;
            if (alreadyFailed) {
                rx.descriptor.reset();
                return true; // this backing already carries its provisioning failure; drop the repeat
            }
        }
        // The one map this backing will ever need on this peer for this access right. Its writability is the Install's
        // access right and nothing else; the descriptor the host sent carries the same right, so the OS enforces it.
        auto mapping = GraphicsSharedAllocation::mapBacking(std::move(*rx.descriptor), layout, writable);
        if (!mapping) {
            // Layout and access were validated above, so this is a platform mapping failure of this one backing:
            // a typed per-class provisioning failure, never the end of the session or of any other class.
            recordInstallProvisioningFailure(install.allocationId, writable,
                static_cast<std::size_t>(install.payloadCapacity),
                static_cast<std::size_t>(install.alignment));
            return true;
        }
        std::size_t writableInstalls = 0U;
        {
            std::lock_guard<std::mutex> lock(installMutex);
            table.emplace(install.allocationId, Installed{std::move(mapping).value(), layout});
            writableInstalls = installs.size();
        }
        statInstalls.fetch_add(1U, std::memory_order_relaxed);
        if (writable && !growWriterPools(writableInstalls)) {
            return fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None,
                GE_PLANE_TEXT("The producer pools could not grow for an installed backing."));
        }
        return true;
    }

    /**
     * Grows the producer pools (wallet credit storage, publish buffers and scratch, lease records, allocation and frame
     * scope objects) so @p installedBackings writable backings can be held, published and released at once. Every
     * writer credit names a distinct installed backing, so the installed count bounds what the pools must hold; they
     * grow geometrically to that high-water mark ahead of the Grant that deposits the credit, and never for a declared
     * class alone. I/O thread only.
     */
    [[nodiscard]] bool growWriterPools(const std::size_t installedBackings)
    {
        if (installedBackings <= writerPoolSlots) return true;
        const std::size_t poolSlots = std::min<std::size_t>(GraphicsFrameWire::kMaxStorageRefs,
            std::max({installedBackings, writerPoolSlots * 2U, std::size_t{4U}}));
        if (wallet && !wallet->ensureCreditCapacity(poolSlots)) return false;
        {
            std::lock_guard<std::mutex> pubLock(publishMutex);
            ensureProducerCapacityLocked(poolSlots);
        }
        const std::size_t targetNodes = std::max<std::size_t>(poolSlots * 2U + 4U, 16U);
        (void)allocPool.warmup(targetNodes);
        ensureLeaseNodesLocked(targetNodes);
        writerPoolSlots = poolSlots;
        return true;
    }

    bool handleRetire(PlaneBytesView payload)
    {
        RetireMessage retire;
        if (!decodeRetire(payload, &retire)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed Retire."));
        }
        Installed dropped; // unmapped after the lock is released, once no local holder remains
        bool failedRetired = false;
        std::pair<std::size_t, std::size_t> failedClass{0U, 0U};
        std::uint64_t failedGeneration = 0U; // writable failures only: generation this failure was recorded under
        {
            std::lock_guard<std::mutex> lock(installMutex);
            auto& table = retire.access == GraphicsBackingAccess::Writable ? installs : readInstalls;
            const auto it = table.find(retire.allocationId);
            if (it == table.end()) {
                if (retire.access == GraphicsBackingAccess::Writable) {
                    const auto failedIt = failedWritableInstalls.find(retire.allocationId);
                    if (failedIt == failedWritableInstalls.end()) {
                        return protocolFail(GraphicsProtocolError::UnknownBacking,
                            detail::formatText("Retire names backing %1, which is not installed.", retire.allocationId));
                    }
                    failedClass = {failedIt->second.bytes, failedIt->second.alignment};
                    failedGeneration = failedIt->second.failureGeneration;
                    failedWritableInstalls.erase(failedIt);
                } else {
                    const auto failedIt = failedReadInstalls.find(retire.allocationId);
                    if (failedIt == failedReadInstalls.end()) {
                        return protocolFail(GraphicsProtocolError::UnknownBacking,
                            detail::formatText("Retire names backing %1, which is not installed.", retire.allocationId));
                    }
                    failedClass = failedIt->second;
                    failedReadInstalls.erase(failedIt);
                }
                failedRetired = true;
            } else {
                dropped = std::move(it->second);
                table.erase(it);
            }
        }
        if (retire.access == GraphicsBackingAccess::Writable) {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            const auto aIt = allocToReleasedSet.find(retire.allocationId);
            if (aIt != allocToReleasedSet.end()) {
                const GraphicsBufferSetId retiredSetId = aIt->second;
                allocToReleasedSet.erase(aIt);
                const auto rIt = releasedBufferSets.find(retiredSetId);
                if (rIt != releasedBufferSets.end() && --rIt->second == 0U) {
                    releasedBufferSets.erase(rIt);
                }
            }
        }
        if (failedRetired && retire.access == GraphicsBackingAccess::Writable && wallet) {
            std::lock_guard<std::mutex> lock(classStateMutex);
            if (ClassDemandEntry* entry = findDemandEntry(failedClass.first, failedClass.second)) {
                // A zero generation was never accounted to this entry, so it decrements nothing. Any
                // other retired failure drops the held-failed count, while the claim drops only when
                // this backing is one of the claim's own failures and the last of them retires: a
                // backing fenced out of the claim leaves a later claim standing.
                if (failedGeneration != 0U) {
                    if (entry->provisioningFailedBackings > 0U) --entry->provisioningFailedBackings;
                    if (entry->provisioningFailed
                        && entry->provisioningFailureGeneration == failedGeneration
                        && entry->provisioningClaimBackings > 0U
                        && --entry->provisioningClaimBackings == 0U) {
                        entry->provisioningFailed = false;
                        entry->provisioningEvidence = {};
                        entry->provisioningFailureGeneration = 0U;
                        entry->provisioningFailureSerial = 0U;
                    }
                }
            }
        }
        statRetires.fetch_add(1U, std::memory_order_relaxed);
        return true;
    }

    bool handleGrant(PlaneBytesView payload)
    {
        FRAMEPLANE_TEST_PROBE(PeerPublish);
        GrantMessage grant;
        if (!decodeGrant(payload, &grant)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed Grant."));
        }
        if (goodbyeStarted.load(std::memory_order_acquire)) {
            return true; // late grant after Goodbye is discarded; the host releases unseen grants on Goodbye
        }
        Installed installed;
        {
            std::lock_guard<std::mutex> lock(installMutex);
            const auto it = installs.find(grant.allocationId);
            if (it == installs.end()) {
                if (failedWritableInstalls.count(grant.allocationId) != 0U) {
                    // The backing could not be mapped here: deposit nothing and count nothing as
                    // received, so the host releases this never-received grant at Goodbye. The lease
                    // stays outstanding and charged until then; the target stays bounded and the
                    // same backing is never retried in a loop.
                    return true;
                }
                return protocolFail(GraphicsProtocolError::UnknownBacking,
                    detail::formatText("Grant names backing %1, which is not installed.", grant.allocationId));
            }
            installed = it->second;
        }
        if (!sameLayout(installed.layout, grant.mappedBytes, grant.payloadOffset, grant.classBytes, grant.alignment)) {
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("Grant does not match its installed backing."));
        }
        PeerLeaseRecord* const leaseRec = prepareAndInsertLeaseRecord(grant.leaseId, grant.generation);
        if (leaseRec == nullptr) {
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("Duplicate grant lease id."));
        }
        {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            leaseRec->writeAllocationId = grant.allocationId;
        }
        // A new allocation object over the existing mapping: no map, unmap or protection call per grant.
        auto bound = allocPool.bindWritable(
            installed.mapping, installed.layout, grant.generation, domainId, releaseHook(*leaseRec));
        if (!bound) {
            {
                std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
                recycleLeaseRecordLocked(grant.leaseId);
            }
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("The grant could not be bound."));
        }
        GraphicsWriterGrant writerGrant;
        writerGrant.allocationId = grant.allocationId;
        writerGrant.leaseId = grant.leaseId;
        writerGrant.generation = grant.generation;
        writerGrant.peerId = peerId;
        writerGrant.epoch = epoch;
        writerGrant.classBytes = installed.layout.payloadCapacity;
        writerGrant.alignment = installed.layout.alignment;
        writerGrant.mappedBytes = installed.layout.mappedBytes;
        writerGrant.payloadOffset = installed.layout.payloadOffset;
        GraphicsAllocationRef rollbackGuard = bound.value();
        if (!wallet->depositCredit(writerGrant, std::move(bound).value())) {
            const bool duringGoodbye = goodbyeStarted.load(std::memory_order_acquire);
            const bool result = duringGoodbye
                ? true
                : protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("The wallet refused the credit."));
            {
                std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
                recycleLeaseRecordLocked(grant.leaseId);
            }
            rollbackGuard = {};
            return result;
        }
        ++grantsReceivedIoThread;
        statGrants.fetch_add(1U, std::memory_order_relaxed);
        rollbackGuard = {};
        notifyWaiters();
        return true;
    }

    bool handleBufferSetGrant(PlaneBytesView payload)
    {
        BufferSetGrantMessage grant;
        if (!decodeBufferSetGrant(payload, &grant)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed BufferSetGrant."));
        }
        if (goodbyeStarted.load(std::memory_order_acquire)) {
            return true;
        }

        std::shared_ptr<FixedBufferSetState> activeSet;
        bool alreadyReleased = false;
        {
            std::lock_guard<std::mutex> lock(bufferSetMutex);
            const auto it = activeBufferSets.find(grant.setId);
            if (it != activeBufferSets.end()) {
                activeSet = it->second;
            }
        }
        if (!activeSet) {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            alreadyReleased = releasedBufferSets.count(grant.setId) != 0U;
        }

        if (alreadyReleased) {
            // A BufferSetGrant that crossed ReleaseBufferSet on the wire: count it for Goodbye
            // accounting only; the Host releases every lease of this set atomically on ReleaseBufferSet,
            // so sending a per-slot Release after ReleaseBufferSet would be a protocol violation.
            ++grantsReceivedIoThread;
            statGrants.fetch_add(1U, std::memory_order_relaxed);
            return true;
        }

        Installed installed;
        {
            std::lock_guard<std::mutex> lock(installMutex);
            const auto it = installs.find(grant.allocationId);
            if (it == installs.end()) {
                if (failedWritableInstalls.count(grant.allocationId) != 0U) {
                    if (!activeSet) stagedBufferSets[grant.setId].failed = true;
                    ++grantsReceivedIoThread;
                    statGrants.fetch_add(1U, std::memory_order_relaxed);
                    return true;
                }
                return protocolFail(GraphicsProtocolError::UnknownBacking,
                    detail::formatText("BufferSetGrant names backing %1, which is not installed.", grant.allocationId));
            }
            installed = it->second;
        }
        if (!sameLayout(installed.layout, grant.mappedBytes, grant.payloadOffset, grant.payloadCapacity, grant.alignment)) {
            return protocolFail(GraphicsProtocolError::GrantRejected,
                GE_PLANE_TEXT("BufferSetGrant does not match its installed backing."));
        }

        PeerLeaseRecord* const leaseRec = prepareAndInsertLeaseRecord(grant.leaseId, grant.generation);
        if (leaseRec == nullptr) {
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("Duplicate fixed grant lease id."));
        }
        {
            std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
            leaseRec->writeAllocationId = grant.allocationId;
            leaseRec->bufferSetId = grant.setId;
            if (releasedBufferSets.count(grant.setId) != 0U) {
                // release() raced between the initial check and inserting this lease record.
                leaseRec->releaseQueuedOrDone = true;
                recycleLeaseRecordLocked(grant.leaseId);
                ++grantsReceivedIoThread;
                statGrants.fetch_add(1U, std::memory_order_relaxed);
                return true;
            }
        }

        auto bound = allocPool.bindWritable(
            installed.mapping, installed.layout, grant.generation, domainId, releaseHook(*leaseRec));
        if (!bound) {
            {
                std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
                recycleLeaseRecordLocked(grant.leaseId);
            }
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("Fixed grant could not be bound."));
        }
        auto alias = allocPool.createWritableAlias(bound.value());
        if (!alias) {
            bound.value() = {};
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("Fixed grant alias could not be bound."));
        }

        ++grantsReceivedIoThread;
        statGrants.fetch_add(1U, std::memory_order_relaxed);
        void* const payloadPtr = static_cast<std::uint8_t*>(installed.mapping->data()) + installed.layout.payloadOffset;

        if (!activeSet) {
            auto& staged = stagedBufferSets[grant.setId];
            staged.slots.push_back(StagedFixedSlot{
                grant.slotIndex, grant.allocationId, grant.leaseId, grant.generation,
                payloadPtr, std::move(bound).value(), std::move(alias).value()});
            return true;
        }

        if (grant.slotIndex >= activeSet->bufferCount) {
            alias.value() = {};
            bound.value() = {};
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("BufferSetGrant slot out of range."));
        }

        GraphicsAllocationRef oldBacking;
        GraphicsAllocationRef oldAlias;
        {
            std::lock_guard<std::mutex> slotLock(activeSet->slotMutex);
            FixedBufferSlot& slot = activeSet->slots[grant.slotIndex];
            oldBacking = std::move(slot.writableBacking);
            oldAlias = std::move(slot.writableAlias);
            slot.allocationId = grant.allocationId;
            slot.leaseId = grant.leaseId;
            slot.generation = grant.generation;
            slot.data = payloadPtr;
            slot.writableBacking = std::move(bound).value();
            slot.writableAlias = std::move(alias).value();
            slot.inFlight = false;
        }
        oldAlias = {};
        oldBacking = {};

        GraphicsFixedBufferSet::SlotReturnedCallback cb;
        {
            std::lock_guard<std::mutex> cbLock(activeSet->callbackMutex);
            if (activeSet->released || !activeSet->onSlotReturned) return true;
            cb = activeSet->onSlotReturned;
            ++activeSet->callbacksInFlight;
            activeSet->callbackThread = std::this_thread::get_id();
        }
        // Run the user's slot-returned callback with zero GraphicsEngine locks held.
        try {
            cb(static_cast<std::size_t>(grant.slotIndex));
        } catch (...) {
        }
        {
            std::lock_guard<std::mutex> cbLock(activeSet->callbackMutex);
            activeSet->callbackThread = std::thread::id{};
            if (activeSet->callbacksInFlight > 0U && --activeSet->callbacksInFlight == 0U) {
                activeSet->callbackCv.notify_all();
            }
        }
        return true;
    }

    bool handleBufferSetCreated(PlaneBytesView payload)
    {
        BufferSetCreatedMessage reply;
        if (!decodeBufferSetCreated(payload, &reply)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed BufferSetCreated."));
        }

        StagedBufferSet staged;
        if (reply.setId != 0U) {
            const auto sIt = stagedBufferSets.find(reply.setId);
            if (sIt != stagedBufferSets.end()) {
                staged = std::move(sIt->second);
                stagedBufferSets.erase(sIt);
            }
        }

        std::shared_ptr<PendingCreateBufferSet> pending;
        {
            std::lock_guard<std::mutex> lock(bufferSetMutex);
            const auto it = pendingBufferSetCreates.find(reply.requestId);
            if (it != pendingBufferSetCreates.end()) {
                pending = it->second;
            }
        }
        if (!pending) {
            // Caller gone; commit ReleaseBufferSet atomically before dropping staged slots so no
            // per-slot Release follows ReleaseBufferSet.
            if (reply.setId != 0U) {
                std::vector<GraphicsAllocationId> allocIds;
                allocIds.reserve(staged.slots.size());
                for (const auto& s : staged.slots) allocIds.push_back(s.allocationId);
                commitReleaseBufferSet(reply.setId, allocIds);
            }
            staged.slots.clear();
            return true;
        }

        if (reply.setId == 0U) {
            const auto err = static_cast<GraphicsFrameError>(reply.error);
            std::lock_guard<std::mutex> lock(bufferSetMutex);
            pending->result = GraphicsResult<std::unique_ptr<GraphicsFixedBufferSet>>(err, reply.reason);
            pending->completed = true;
            if (pending->linkDone) pendingBufferSetCreates.erase(reply.requestId);
            bufferSetCv.notify_all();
            return true;
        }

        const bool allMapped = !staged.failed && staged.slots.size() == pending->bufferCount;
        std::vector<FixedBufferSlot> orderedSlots;
        bool indicesValid = allMapped;
        if (indicesValid) {
            orderedSlots.resize(pending->bufferCount);
            std::vector<bool> seen(pending->bufferCount, false);
            for (auto& item : staged.slots) {
                if (item.slotIndex >= pending->bufferCount || seen[item.slotIndex]) {
                    indicesValid = false;
                    break;
                }
                seen[item.slotIndex] = true;
                FixedBufferSlot& dst = orderedSlots[item.slotIndex];
                dst.allocationId = item.allocationId;
                dst.leaseId = item.leaseId;
                dst.generation = item.generation;
                dst.data = item.data;
                dst.writableBacking = std::move(item.writableBacking);
                dst.writableAlias = std::move(item.writableAlias);
                dst.inFlight = false;
            }
        }

        if (!indicesValid) {
            if (reply.setId != 0U) {
                std::vector<GraphicsAllocationId> allocIds;
                allocIds.reserve(staged.slots.size());
                for (const auto& s : staged.slots) allocIds.push_back(s.allocationId);
                commitReleaseBufferSet(reply.setId, allocIds);
            }
            orderedSlots.clear();
            staged.slots.clear();
            {
                std::lock_guard<std::mutex> lock(bufferSetMutex);
                pending->result = GraphicsResult<std::unique_ptr<GraphicsFixedBufferSet>>(
                    GraphicsFrameError::Allocation, "One or more fixed buffers could not be mapped in the worker.");
                pending->completed = true;
                if (pending->linkDone) pendingBufferSetCreates.erase(reply.requestId);
            }
            bufferSetCv.notify_all();
            return true;
        }

        auto state = std::make_shared<FixedBufferSetState>();
        state->core = weak_from_this();
        state->setId = reply.setId;
        state->bytes = pending->bytes;
        state->alignment = pending->alignment;
        state->bufferCount = pending->bufferCount;
        state->slots = std::move(orderedSlots);
        state->onSlotReturned = std::move(pending->onSlotReturned);

        auto handle = makeFixedBufferSetHandle(state);
        {
            std::lock_guard<std::mutex> lock(bufferSetMutex);
            activeBufferSets.emplace(reply.setId, std::move(state));
            pending->result = std::move(handle);
            pending->completed = true;
            if (pending->linkDone) pendingBufferSetCreates.erase(reply.requestId);
        }
        bufferSetCv.notify_all();
        return true;
    }

    static std::unique_ptr<GraphicsFixedBufferSet> makeFixedBufferSetHandle(
        std::shared_ptr<FixedBufferSetState> state);

    bool handleClassUpdate(PlaneBytesView payload)
    {
        ClassUpdateMessage update;
        if (!decodeClassUpdate(payload, &update) || update.classes.empty()) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed ClassUpdate."));
        }
        if (goodbyeStarted.load(std::memory_order_acquire) || !wallet) {
            return true;
        }
        if (!wallet->prepareClasses(update.classes.data(), update.classes.size())) {
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("Wallet rejected ClassUpdate."));
        }
        {
            std::lock_guard<std::mutex> clsLock(classStateMutex);
            for (const GraphicsBackingClass& incoming : update.classes) {
                bool found = false;
                for (GraphicsBackingClass& existing : classes) {
                    if (existing.bytes == incoming.bytes && existing.alignment == incoming.alignment) {
                        if (incoming.slotCount > existing.slotCount) {
                            existing.slotCount = incoming.slotCount;
                        }
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    classes.push_back(incoming);
                }
            }
            rebuildSortedClassesLocked();
        }
        // Metadata only: the pools grow when backings are installed (growWriterPools).
        notifyWaiters();
        return true;
    }

    bool handleClassDemandResult(PlaneBytesView payload)
    {
        ClassDemandResultMessage result;
        if (!decodeClassDemandResult(payload, &result) || !fitsSize(result.bytes) || !fitsSize(result.alignment))
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed ClassDemandResult."));
        bool matched = false;
        {
            std::lock_guard<std::mutex> lock(classStateMutex);
            for (const auto& entry : demandEntries) {
                if (entry->bytes == result.bytes && entry->alignment == result.alignment
                    && entry->pendingSequence == result.sequence) {
                    entry->lastResolvedTicket = entry->pendingTicket;
                    entry->pendingTicket = 0U;
                    entry->pendingSequence = 0;
                    entry->lastResolvedSequence = result.sequence;
                    entry->lastOutcome = result.outcome;
                    if (entry->queuedGeneration != 0U
                        || (entry->admission.load(std::memory_order_acquire) & kWarmDemandPending) != 0U)
                        demandWorkPending.store(true, std::memory_order_release);
                    matched = true;
                    break;
                }
            }
        }
        if (!matched) return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Unexpected demand result sequence."));
        // Host commits Install/Grant before the result; FIFO and sequential I/O mean deposit has already completed.
        notifyWaiters();
        return true;
    }

    bool handleClassRefused(PlaneBytesView payload)
    {
        ClassRefusedMessage refused;
        if (!decodeClassRefused(payload, &refused)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed ClassRefused."));
        }
        if (refused.bytes == 0U || refused.alignment == 0U
            || (refused.alignment & (refused.alignment - 1U)) != 0U
            || !fitsSize(refused.bytes) || !fitsSize(refused.alignment)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Invalid ClassRefused shape."));
        }
        const auto bytes = static_cast<std::size_t>(refused.bytes);
        const auto alignment = static_cast<std::size_t>(refused.alignment);
        bool overflow = false;
        {
            std::lock_guard<std::mutex> clsLock(classStateMutex);
            bool found = false;
            const PlaneText reasonStr = detail::textFromUtf8(refused.reason);
            if (auto* entry = findDemandEntry(bytes, alignment)) {
                entry->prepared.store(false, std::memory_order_release);
                entry->admission.fetch_and(~kWarmDemandPending, std::memory_order_acq_rel);
                entry->queuedGeneration = 0U;
                entry->queuedTicket = 0U;
            }
            for (auto& existing : refusedClasses) {
                if (existing.bytes == bytes && existing.alignment == alignment) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                if (refusedClasses.size() >= kMaxBackingClasses) overflow = true;
                else refusedClasses.push_back(ClassRefusalEntry{bytes, alignment, reasonStr});
            }
        }
        if (overflow) return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Too many refused classes."));
        if (wallet) wallet->markClassRefused(bytes, alignment);
        notifyWaiters();
        return true;
    }

    [[nodiscard]] ClassRetiredReply* acquireClassRetiredReply()
    {
        if (classRetiredFreeHead != nullptr) {
            ClassRetiredReply* const reply = classRetiredFreeHead;
            classRetiredFreeHead = reply->nextFree;
            reply->nextFree = nullptr;
            return reply;
        }
        if (classRetiredReplies.size() >= kMaxClassRetiredReplies) return nullptr;
        try {
            auto fresh = std::make_unique<ClassRetiredReply>();
            fresh->link.bind(&outbox, fresh.get(), OutboundKind::PeerClassRetired);
            ClassRetiredReply* const raw = fresh.get();
            classRetiredReplies.push_back(std::move(fresh));
            return raw;
        } catch (const std::bad_alloc&) {
            return nullptr;
        }
    }

    bool sendClassRetiredReply(const std::size_t bytes, const std::size_t alignment,
        const std::uint64_t revision, const bool forgotten)
    {
        ClassRetiredReply* const reply = acquireClassRetiredReply();
        if (reply == nullptr) {
            return protocolFail(GraphicsProtocolError::MalformedMessage,
                GE_PLANE_TEXT("Too many pending class retirement replies."));
        }
        reply->bytes = bytes;
        reply->alignment = alignment;
        reply->revision = revision;
        reply->forgotten = forgotten;
        bool shouldWake = false;
        Outbox::CommitStatus status = Outbox::CommitStatus::Closed;
        {
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            OutboundBatch batch;
            batch.push(reply->link);
            status = outbox.commitLocked(batch, &shouldWake);
        }
        outbox.wakeOutsideLock(shouldWake);
        if (status != Outbox::CommitStatus::Committed) {
            reply->nextFree = classRetiredFreeHead;
            classRetiredFreeHead = reply;
            if (status == Outbox::CommitStatus::StateViolation) {
                return protocolFail(GraphicsProtocolError::OutboundStateViolation,
                    GE_PLANE_TEXT("Outbound link state violation on class retirement."));
            }
            return false;
        }
        return true;
    }

    bool handleClassRetire(PlaneBytesView payload)
    {
        ClassRetireMessage retire;
        if (!decodeClassRetire(payload, &retire)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed ClassRetire."));
        }
        const auto bytes = static_cast<std::size_t>(retire.bytes);
        const auto alignment = static_cast<std::size_t>(retire.alignment);
        bool keep = false;
        bool removedEntry = false;
        {
            std::lock_guard<std::mutex> clsLock(classStateMutex);
            ClassDemandEntry* const entry = findDemandEntry(bytes, alignment);
            if (entry != nullptr) {
                const auto admission = entry->admission.load(std::memory_order_relaxed);
                const auto generation = admission & ~kWarmDemandPending;
                keep = entry->capturedSinceFence
                    || entry->queuedGeneration != 0U
                    || entry->pendingSequence != 0U
                    || (admission & kWarmDemandPending) != 0U
                    || entry->linkInFlight
                    || entry->creditRequestPending
                    || !entry->link.isIdle()
                    || !entry->creditRequestLink.isIdle()
                    || generation == 0U
                    || generation > (std::numeric_limits<std::uint64_t>::max)() - 2U;
            }
            if (!keep && wallet != nullptr && !wallet->forgetClass(bytes, alignment)) {
                keep = true;
            }
            if (!keep) {
                if (entry != nullptr) {
                    const bool wasUndeclared = !entry->declared;
                    if (wasUndeclared && undeclaredDemandEntries > 0U) --undeclaredDemandEntries;
                    demandEntries.erase(
                        std::remove(demandEntries.begin(), demandEntries.end(), entry), demandEntries.end());
                    recycleDemandEntryLocked(*entry);
                    try {
                        freeDemandEntries.push_back(entry);
                    } catch (const std::bad_alloc&) {
                    }
                    removedEntry = true;
                }
                const auto removeShape = [&](std::vector<GraphicsBackingClass>& list) {
                    list.erase(std::remove_if(list.begin(), list.end(), [&](const GraphicsBackingClass& cls) {
                        return cls.bytes == bytes && cls.alignment == alignment;
                    }), list.end());
                };
                removeShape(classes);
                removeShape(sortedClasses);
            }
        }
        if (removedEntry) notifyWaiters();
        return sendClassRetiredReply(retire.bytes, retire.alignment, retire.revision, !keep);
    }

    bool handleReclaim(PlaneBytesView payload)
    {
        ReclaimMessage reclaim;
        if (!decodeReclaim(payload, &reclaim)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed Reclaim."));
        }
        statReclaims.fetch_add(1U, std::memory_order_relaxed);
        if (goodbyeStarted.load(std::memory_order_acquire) || !wallet) {
            return true;
        }
        if (!fitsSize(reclaim.classBytes) || !fitsSize(reclaim.alignment) || !fitsSize(reclaim.count)) {
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("Reclaim values are out of range."));
        }
        const auto classBytes = static_cast<std::size_t>(reclaim.classBytes);
        const auto alignment = static_cast<std::size_t>(reclaim.alignment);
        bool knownClass = false;
        {
            std::lock_guard<std::mutex> clsLock(classStateMutex);
            for (const GraphicsBackingClass& cls : sortedClasses) {
                if (cls.bytes == classBytes && cls.alignment == alignment) {
                    knownClass = true;
                    break;
                }
            }
        }
        if (!knownClass) {
            return protocolFail(GraphicsProtocolError::GrantRejected, GE_PLANE_TEXT("Reclaim names an unknown class."));
        }
        (void)wallet->reclaimCredits(classBytes, alignment, static_cast<std::size_t>(reclaim.count));
        return true;
    }

    /** Adds [begin, end) to a lease's sorted, disjoint extents, merging overlapping and adjacent ranges. leaseIndexMutex held. */
    static void addExtentLocked(std::vector<PeerLeaseRecord::Extent>& extents, std::uint64_t begin, std::uint64_t end)
    {
        auto it = std::lower_bound(extents.begin(), extents.end(), begin,
            [](const PeerLeaseRecord::Extent& extent, const std::uint64_t value) { return extent.end < value; });
        while (it != extents.end() && it->begin <= end) {
            begin = std::min(begin, it->begin);
            end = std::max(end, it->end);
            it = extents.erase(it);
        }
        extents.insert(it, PeerLeaseRecord::Extent{begin, end});
    }

    struct ExtentRecorder final
    {
        Core* core = nullptr;
        bool failed = false;

        template <typename T>
        void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
        {
            if (failed || span.empty()) return;
            const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(span.allocation().get());
            if (shared == nullptr || shared->provenance().kind != GraphicsSharedProvenance::Kind::PeerReadLease) {
                failed = true;
                return;
            }
            const auto it = core->leaseRecords.find(shared->provenance().leaseId);
            const auto* const base = reinterpret_cast<const std::uint8_t*>(shared->base());
            const auto* const data = reinterpret_cast<const std::uint8_t*>(span.data());
            if (it == core->leaseRecords.end() || !it->second->readLease || data < base) {
                failed = true;
                return;
            }
            try {
                addExtentLocked(
                    it->second->extents, static_cast<std::uint64_t>(data - base),
                    static_cast<std::uint64_t>(data - base) + span.sizeBytes());
            } catch (const std::bad_alloc&) {
                failed = true;
            }
        }
    };

    /** Records, per Reader lease, the byte ranges the decoded frames of this message reference: the offer's exact extents. */
    [[nodiscard]] bool recordOfferedExtents()
    {
        std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
        ExtentRecorder recorder{this};
        for (const GraphicsFrame& frame : readerFramesScratch) {
            graphics_frame_detail::forEachSpan(frame, recorder);
            if (recorder.failed) return false;
        }
        return true;
    }

    [[nodiscard]] GraphicsBorrowCheck checkBorrowed(
        const GraphicsAllocationRef& allocation, const void* const data, const std::size_t bytes) const noexcept
    {
        const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(allocation.get());
        if (shared == nullptr) return GraphicsBorrowCheck::NotOffered;
        const GraphicsSharedProvenance& provenance = shared->provenance();
        if (provenance.kind != GraphicsSharedProvenance::Kind::PeerReadLease) return GraphicsBorrowCheck::NotOffered;
        if (provenance.issuerId != epoch || shared->domainId() != domainId
            || !shared->belongsToReleaseOwner(weak_from_this())) {
            return GraphicsBorrowCheck::ForeignPeer;
        }
        if (closed.load(std::memory_order_acquire)) return GraphicsBorrowCheck::LeaseNotLive;
        const auto* const base = reinterpret_cast<const std::uint8_t*>(shared->base());
        const auto* const bytesPtr = static_cast<const std::uint8_t*>(data);
        std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
        const auto it = leaseRecords.find(provenance.leaseId);
        if (it == leaseRecords.end() || !it->second->readLease || it->second->releaseQueuedOrDone) {
            return GraphicsBorrowCheck::LeaseNotLive;
        }
        const PeerLeaseRecord& record = *it->second;
        if (record.readAllocationId != provenance.allocationId || record.generation != provenance.generation
            || shared->generation() != provenance.generation) {
            return GraphicsBorrowCheck::LeaseMismatch;
        }
        if (bytesPtr == nullptr || bytes == 0U || bytesPtr < base) return GraphicsBorrowCheck::OutsideOfferedExtents;
        const auto begin = static_cast<std::uint64_t>(bytesPtr - base);
        const std::uint64_t end = begin + bytes;
        if (end < begin) return GraphicsBorrowCheck::OutsideOfferedExtents;
        for (const PeerLeaseRecord::Extent& extent : record.extents) {
            if (begin >= extent.begin && end <= extent.end) return GraphicsBorrowCheck::Authorized;
        }
        return GraphicsBorrowCheck::OutsideOfferedExtents;
    }

    bool handleFrame(PlaneBytesView payload)
    {
        const std::uint8_t* routeData = nullptr;
        std::size_t routeSize = 0U;
        const DecodePayloadStatus status = decodeFrameView(
            detail::byteData(payload), static_cast<std::size_t>(payload.size()),
            readerLeasesScratch, &routeData, &routeSize, readerFrameSlicesScratch);
        if (status == DecodePayloadStatus::RouteTooLarge) {
            return protocolFail(GraphicsProtocolError::RouteTooLarge, GE_PLANE_TEXT("Frame route metadata exceeds maximum."));
        }
        if (status == DecodePayloadStatus::InvalidBatch) {
            return protocolFail(GraphicsProtocolError::InvalidBatch, GE_PLANE_TEXT("Invalid Frame batch."));
        }
        if (status != DecodePayloadStatus::Ok || readerFrameSlicesScratch.empty()) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, GE_PLANE_TEXT("Malformed Frame."));
        }

        readerBackingScratch.clear();
        {
            std::lock_guard<std::mutex> lock(installMutex);
            for (const FrameLeaseEntry& entry : readerLeasesScratch) {
                const auto it = readInstalls.find(entry.allocationId);
                if (it == readInstalls.end()) {
                    if (failedReadInstalls.count(entry.allocationId) != 0U) {
                        // This backing could not be mapped read-only here: drop the whole batch (no
                        // lease record is inserted, nothing is delivered) and keep the session alive.
                        // The host reader lease stays outstanding until the backing retires.
                        return true;
                    }
                    return protocolFail(GraphicsProtocolError::UnknownBacking,
                        detail::formatText("Frame names backing %1, which is not installed read-only.", entry.allocationId));
                }
                if (!sameLayout(it->second.layout, entry.mappedBytes, entry.payloadOffset, entry.payloadCapacity, entry.alignment)) {
                    return protocolFail(GraphicsProtocolError::InstallRejected, GE_PLANE_TEXT("Frame does not match its installed backing."));
                }
                readerBackingScratch.push_back(it->second);
            }
        }

        readerViewsScratch.clear();
        for (std::size_t i = 0; i < readerLeasesScratch.size(); ++i) {
            const FrameLeaseEntry& entry = readerLeasesScratch[i];
            PeerLeaseRecord* const leaseRec = prepareAndInsertLeaseRecord(entry.leaseId, entry.generation);
            if (leaseRec == nullptr) {
                const bool failOk = protocolFail(GraphicsProtocolError::DuplicateLease, GE_PLANE_TEXT("Duplicate reader lease id."));
                readerViewsScratch.clear();
                return failOk;
            }
            {
                std::lock_guard<std::mutex> idxLock(leaseIndexMutex);
                leaseRec->readLease = true;
                leaseRec->readAllocationId = entry.allocationId;
            }
            // A read-only view over the existing mapping, stamped with this peer's domain and the lease it belongs to;
            // its final release sends this lease's Release.
            GraphicsSharedProvenance provenance;
            provenance.kind = GraphicsSharedProvenance::Kind::PeerReadLease;
            provenance.issuerId = epoch;
            provenance.allocationId = entry.allocationId;
            provenance.leaseId = entry.leaseId;
            provenance.generation = entry.generation;
            auto view = allocPool.bindReadOnly(
                readerBackingScratch[i].mapping, readerBackingScratch[i].layout, entry.generation, releaseHook(*leaseRec),
                {}, domainId, provenance);
            if (!view) {
                const bool failOk = protocolFail(GraphicsProtocolError::FrameDecodeFailed, GE_PLANE_TEXT("A backing is not sealed at the frame's generation."));
                readerViewsScratch.clear();
                return failOk;
            }
            readerViewsScratch.push_back(std::move(view).value());
        }

        const LeaseSampleProvider provider(readerViewsScratch.data(), readerViewsScratch.size());
        readerFramesScratch.clear();
        bool decodeFailed = false;
        for (const FrameBodySlice& slice : readerFrameSlicesScratch) {
            auto decoded = readGraphicsFrameRecord(slice.data, slice.size, provider, decodeContext);
            if (!decoded) {
                decodeFailed = true;
                break;
            }
            readerFramesScratch.push_back(std::move(decoded).value());
        }
        readerViewsScratch.clear();
        readerBackingScratch.clear();
        if (decodeFailed) {
            readerFramesScratch.clear();
            return protocolFail(
                provider.sawIndexOutOfRange() ? GraphicsProtocolError::StorageIndexOutOfRange
                                              : GraphicsProtocolError::FrameDecodeFailed,
                GE_PLANE_TEXT("The frame body was refused."));
        }
        if (!recordOfferedExtents()) {
            readerFramesScratch.clear();
            return protocolFail(GraphicsProtocolError::FrameDecodeFailed, GE_PLANE_TEXT("The offered extents could not be recorded."));
        }
        statFrames.fetch_add(readerFrameSlicesScratch.size(), std::memory_order_relaxed);
        if (options.onFrame) {
            const GraphicsFrameBatchView batchView(
                readerFramesScratch.data(), readerFramesScratch.size(), routeData, routeSize);
            options.onFrame(batchView);
        }
        readerFramesScratch.clear();
        return true;
    }

    void finish()
    {
        closed.store(true, std::memory_order_release);
        resolvePendingClosed();
        channel->close();
        if (wallet) wallet->shutdown(); // reserve() now reports Disconnected; frames already published stay valid
        notifyWaiters();
        if (!endSet) endReason = closedReason();
        if (options.onSessionEvent) {
            GraphicsSessionEvent event;
            event.kind = GraphicsSessionEvent::Kind::Ended;
            event.peerId = peerId;
            event.epoch = epoch;
            event.role = role;
            event.reason = endReason;
            event.protocolError = protocolError;
            event.detail = endDetail;
            options.onSessionEvent(event);
        }
    }
};

struct GraphicsFixedBufferSet::State final
{
    std::shared_ptr<GraphicsFramePlanePeerSession::Core::FixedBufferSetState> inner;
};

std::unique_ptr<GraphicsFixedBufferSet> GraphicsFramePlanePeerSession::Core::makeFixedBufferSetHandle(
    std::shared_ptr<FixedBufferSetState> state)
{
    auto wrapper = std::make_shared<GraphicsFixedBufferSet::State>();
    wrapper->inner = std::move(state);
    return std::unique_ptr<GraphicsFixedBufferSet>(new GraphicsFixedBufferSet(std::move(wrapper)));
}

GraphicsFixedBufferSet::GraphicsFixedBufferSet(std::shared_ptr<State> state) noexcept
    : m_state(std::move(state))
{
}

GraphicsFixedBufferSet::~GraphicsFixedBufferSet()
{
    release();
}

GraphicsFixedBufferSet::GraphicsFixedBufferSet(GraphicsFixedBufferSet&& other) noexcept = default;
GraphicsFixedBufferSet& GraphicsFixedBufferSet::operator=(GraphicsFixedBufferSet&& other) noexcept
{
    if (this != &other) {
        release();
        m_state = std::move(other.m_state);
    }
    return *this;
}

GraphicsBufferSetId GraphicsFixedBufferSet::id() const noexcept
{
    return (m_state && m_state->inner) ? m_state->inner->setId : 0U;
}

std::size_t GraphicsFixedBufferSet::size() const noexcept
{
    return (m_state && m_state->inner) ? m_state->inner->bufferCount : 0U;
}

std::size_t GraphicsFixedBufferSet::bytes() const noexcept
{
    return (m_state && m_state->inner) ? m_state->inner->bytes : 0U;
}

std::size_t GraphicsFixedBufferSet::alignment() const noexcept
{
    return (m_state && m_state->inner) ? m_state->inner->alignment : 0U;
}

void* GraphicsFixedBufferSet::data(const std::size_t index) const noexcept
{
    if (!m_state || !m_state->inner) return nullptr;
    auto& inner = *m_state->inner;
    std::lock_guard<std::mutex> lock(inner.slotMutex);
    return index < inner.slots.size() ? inner.slots[index].data : nullptr;
}

GraphicsResult<GraphicsFrameContext> GraphicsFixedBufferSet::beginSlot(const std::size_t index) noexcept
{
    if (!m_state || !m_state->inner) return GraphicsFrameError::Disconnected;
    const auto core = m_state->inner->core.lock();
    if (!core) return GraphicsFrameError::Disconnected;
    return core->beginFixedSlot(m_state->inner, index);
}

bool GraphicsFixedBufferSet::resetSlot(const std::size_t index) noexcept
{
    if (!m_state || !m_state->inner) return false;
    const auto core = m_state->inner->core.lock();
    if (!core) return false;
    return core->resetFixedSlot(m_state->inner, index);
}

void GraphicsFixedBufferSet::release() noexcept
{
    if (!m_state || !m_state->inner) return;
    auto inner = std::move(m_state->inner);
    m_state.reset();
    if (const auto core = inner->core.lock()) {
        core->releaseBufferSetState(inner);
    }
}

GraphicsFramePlanePeerSession::GraphicsFramePlanePeerSession(std::shared_ptr<Core> core) noexcept
    : m_core(std::move(core))
{
}

GraphicsFramePlanePeerSession::~GraphicsFramePlanePeerSession()
{
    if (m_core) {
        m_core->close();
        m_core->join();
    }
}

GraphicsPeerId GraphicsFramePlanePeerSession::peerId() const noexcept { return m_core->peerId; }
GraphicsConnectionEpoch GraphicsFramePlanePeerSession::epoch() const noexcept { return m_core->epoch; }
GraphicsPeerRole GraphicsFramePlanePeerSession::role() const noexcept { return m_core->role; }
std::uint64_t GraphicsFramePlanePeerSession::domainId() const noexcept { return m_core->domainId; }
std::vector<GraphicsBackingClass> GraphicsFramePlanePeerSession::classes() const
{
    std::lock_guard<std::mutex> clsLock(m_core->classStateMutex);
    return m_core->classes;
}
bool GraphicsFramePlanePeerSession::isClosed() const noexcept { return m_core->closed.load(std::memory_order_acquire); }
void GraphicsFramePlanePeerSession::goodbye() noexcept { m_core->goodbye(); }
void GraphicsFramePlanePeerSession::close() noexcept { m_core->close(); }

GraphicsPublishResult GraphicsFramePlanePeerSession::publish(
    const GraphicsFrame& frame,
    const Span<const std::uint8_t> routeBytes)
{
    return m_core->publish(frame, routeBytes);
}

GraphicsPublishResult GraphicsFramePlanePeerSession::publishTransaction(
    const Span<const GraphicsFrame* const> frames, const Span<const std::uint8_t> routeBytes)
{
    return m_core->publishTransaction(frames, routeBytes);
}

GraphicsCreditProgress GraphicsFramePlanePeerSession::creditProgress(
    const std::size_t bytes, const std::size_t alignment, const std::size_t provisionalHeld) const noexcept
{
    return m_core->creditProgress(bytes, alignment, provisionalHeld);
}

GraphicsPublishResult GraphicsFramePlanePeerSession::publishBatch(
    const Span<const GraphicsFrame* const> frames,
    const Span<const std::uint8_t> routeBytes)
{
    return m_core->publishBatch(frames, routeBytes);
}

GraphicsFrameContext* GraphicsFramePlanePeerSession::context() noexcept
{
    return m_core->wallet ? &m_core->wallet->context() : nullptr;
}

GraphicsFrameContextSource& GraphicsFramePlanePeerSession::frameSource() noexcept
{
    return m_core->frameSourceImpl;
}

GraphicsResult<GraphicsFrameContext> GraphicsFramePlanePeerSession::tryBeginFrame(const std::size_t sampleBytes) noexcept
{
    return m_core->frameSourceImpl.beginFrame(sampleBytes, false);
}

std::size_t GraphicsFramePlanePeerSession::availableCredits() const noexcept
{
    return m_core->wallet ? m_core->wallet->availableCredits() : 0U;
}

std::size_t GraphicsFramePlanePeerSession::availableCreditsFor(
    const std::size_t bytes, const std::size_t alignment) const noexcept
{
    return m_core->wallet ? m_core->wallet->availableCreditsFor(bytes, alignment) : 0U;
}

GraphicsClassState GraphicsFramePlanePeerSession::classState(
    const std::size_t bytes, const std::size_t alignment) const noexcept
{
    return m_core->classState(bytes, alignment);
}

PlaneText GraphicsFramePlanePeerSession::classRefusalReason(
    const std::size_t bytes, const std::size_t alignment) const
{
    return m_core->classRefusalReason(bytes, alignment);
}

std::optional<GraphicsClassDemandObservation> GraphicsFramePlanePeerSession::classDemandObservation(
    const std::size_t bytes, const std::size_t alignment) const noexcept
{
    std::lock_guard<std::mutex> lock(m_core->classStateMutex);
    const auto* entry = m_core->findDemandEntry(bytes, alignment);
    if (!entry) return std::nullopt;
    GraphicsClassDemandObservation observation{m_core->peerId, m_core->epoch, bytes, alignment,
        entry->pendingSequence, entry->lastResolvedSequence, std::nullopt};
    if (entry->lastResolvedSequence != 0U) {
        observation.resolvedOutcome = entry->lastOutcome;
        if (entry->provisioningFailed && entry->pendingSequence == 0U) {
            // The host's grants for this class could not be mapped here: the class's effective
            // terminal outcome is the peer-local provisioning failure, whatever the host replied.
            observation.resolvedOutcome = ClassDemandOutcome::PlatformAllocation;
        }
    }
    // The held-failed count is reported whether or not a claim stands: a fence clears the claim
    // (and with it the evidence and the outcome replacement above) but not the count.
    observation.provisioningFailedBackings = entry->provisioningFailedBackings;
    if (entry->provisioningFailed) {
        observation.provisioningEvidence = entry->provisioningEvidence;
    }
    return observation;
}

GraphicsClassDemandToken GraphicsFramePlanePeerSession::captureClassDemand(
    const std::size_t bytes, const std::size_t alignment)
{
    GraphicsClassDemandToken token;
    if (!m_core->canWrite || !Core::validDemandShape(bytes, alignment)) return token;
    std::lock_guard<std::mutex> lock(m_core->classStateMutex);
    if (isClosed() || m_core->goodbyeStarted.load(std::memory_order_acquire)) return token;
    try {
        if (auto* entry = m_core->ensureDemandEntry(bytes, alignment)) {
            entry->capturedSinceFence = true;
            token.m_session = m_core;
            token.m_entry = entry;
            token.m_generation = entry->admission.load(std::memory_order_acquire) & ~kWarmDemandPending;
        }
        return token;
    } catch (const std::bad_alloc&) {
        return {};
    }
}

std::optional<std::uint64_t> GraphicsFramePlanePeerSession::fenceClassDemand(
    const std::size_t bytes, const std::size_t alignment)
{
    return m_core->fenceClassDemand(bytes, alignment);
}

void GraphicsFramePlanePeerSession::signalWarmMiss(const GraphicsClassDemandToken& token) noexcept
{
    if (token && token.belongsTo(m_core))
        m_core->signalWarmMiss(*static_cast<Core::ClassDemandEntry*>(token.m_entry), token.m_generation);
}

GraphicsClassDemandStatus GraphicsFramePlanePeerSession::demandClass(const GraphicsClassDemandToken& token)
{
    if (isClosed()) return GraphicsClassDemandStatus::Closed;
    if (!token || !token.belongsTo(m_core)) return GraphicsClassDemandStatus::Invalid;
    return m_core->queueDemand(*static_cast<Core::ClassDemandEntry*>(token.m_entry), token.m_generation);
}

bool GraphicsFramePlanePeerSession::demandClass(const std::size_t bytes, const std::size_t alignment)
{
    return demandClass(captureClassDemand(bytes, alignment)) == GraphicsClassDemandStatus::Queued;
}

GraphicsCreditWaitStatus GraphicsFramePlanePeerSession::waitForCredit(
    const std::size_t bytes,
    const std::size_t alignment,
    const std::chrono::steady_clock::time_point deadline,
    const std::atomic<bool>* const cancel,
    const std::size_t provisionalHeld,
    GraphicsCreditWaitDemand* const waitedDemand)
{
    return waitForCredit(captureClassDemand(bytes, alignment), deadline, cancel, provisionalHeld, waitedDemand);
}

GraphicsCreditWaitStatus GraphicsFramePlanePeerSession::waitForCredit(
    const GraphicsClassDemandToken& token,
    const std::chrono::steady_clock::time_point deadline,
    const std::atomic<bool>* const cancel,
    const std::size_t provisionalHeld,
    GraphicsCreditWaitDemand* const waitedDemand)
{
    const auto clearWaited = [&] {
        if (waitedDemand != nullptr) {
            *waitedDemand = {m_core->peerId, m_core->epoch, 0U, 0U, 0U, std::nullopt};
        }
    };
    if (cancel && cancel->load(std::memory_order_acquire)) {
        clearWaited();
        return GraphicsCreditWaitStatus::Cancelled;
    }
    if (isClosed()) {
        clearWaited();
        return GraphicsCreditWaitStatus::Closed;
    }
    if (!token || !token.belongsTo(m_core)) {
        clearWaited();
        return GraphicsCreditWaitStatus::InvalidInput;
    }
    return m_core->waitForCredit(*static_cast<Core::ClassDemandEntry*>(token.m_entry),
        token.m_generation, deadline, cancel, provisionalHeld, waitedDemand);
}

void GraphicsFramePlanePeerSession::notifyCreditWaiters() noexcept
{
    m_core->notifyWaiters();
}

GraphicsResult<std::unique_ptr<GraphicsFixedBufferSet>> GraphicsFramePlanePeerSession::createBufferSet(
    const std::size_t bytes,
    const std::size_t alignment,
    const std::size_t bufferCount,
    GraphicsFixedBufferSet::SlotReturnedCallback onSlotReturned)
{
    return m_core->createBufferSet(bytes, alignment, bufferCount, std::move(onSlotReturned));
}

GraphicsBorrowCheck GraphicsFramePlanePeerSession::checkBorrowedSpan(
    const GraphicsAllocationRef& allocation, const void* const data, const std::size_t bytes) const noexcept
{
    return m_core->checkBorrowed(allocation, data, bytes);
}

GraphicsFramePlaneStats GraphicsFramePlanePeerSession::stats() const
{
    GraphicsFramePlaneStats stats;
    stats.installs = m_core->statInstalls.load(std::memory_order_relaxed);
    stats.installFailures = m_core->statInstallFailures.load(std::memory_order_relaxed);
    stats.retires = m_core->statRetires.load(std::memory_order_relaxed);
    stats.grants = m_core->statGrants.load(std::memory_order_relaxed);
    stats.creditRequests = m_core->statCreditRequests.load(std::memory_order_relaxed);
    stats.reclaims = m_core->statReclaims.load(std::memory_order_relaxed);
    stats.frames = m_core->statFrames.load(std::memory_order_relaxed);
    stats.releases = m_core->statReleases.load(std::memory_order_relaxed);
    stats.transactionsSent = m_core->statTransactionsSent.load(std::memory_order_relaxed);
    stats.transactionsAborted = m_core->statTransactionsAborted.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(m_core->leaseIndexMutex);
        stats.transactionRecordsPeak = m_core->txnInFlightPeak;
        stats.transactionRecordsCreated = m_core->txnRecords.size();
    }
    {
        std::lock_guard<std::mutex> lock(m_core->installMutex);
        stats.mappedBackings = m_core->installs.size() + m_core->readInstalls.size();
    }
    for (const auto* const pool : {m_core->producerContentPool.get(), m_core->framePool.get()}) {
        if (pool != nullptr) stats.contentPoolFallbacks += pool->stats().fallbacks;
    }
    return stats;
}

std::size_t GraphicsFramePlanePeerSession::releasedBufferSetCount() const
{
    std::lock_guard<std::mutex> idxLock(m_core->leaseIndexMutex);
    return m_core->releasedBufferSets.size();
}

// ---------------------------------------------------------------------------
// GraphicsFramePlanePeer
// ---------------------------------------------------------------------------

GraphicsPeerConnectResult GraphicsFramePlanePeer::connect(
    const PlaneText& invitationToken,
    const GraphicsPeerRole role,
    GraphicsPeerOptions options)
{
    PlaneText endpoint;
    std::array<std::uint8_t, kNonceBytes> nonce{};
    PlaneText parseError;
    if (!decodeInvitationToken(invitationToken, &endpoint, &nonce, &parseError)) {
        return GraphicsPeerConnectResult{nullptr, GraphicsPeerRejectReason::InvalidMessage, parseError};
    }

    PlaneText connectError;
    auto channel = PlaneChannel::connectChild(endpoint, &connectError);
    if (!channel) {
        return GraphicsPeerConnectResult{nullptr, GraphicsPeerRejectReason::ChannelError, connectError};
    }

    HelloMessage hello;
    hello.magic = kProtocolMagic;
    hello.protocolVersion = kProtocolVersion;
    hello.role = role;
    hello.nonce = nonce;
    hello.osProcessId = currentOsProcessId();

    PlaneText sendError;
    if (!channel->send(encodeHello(hello), &sendError)) {
        channel->close();
        return GraphicsPeerConnectResult{nullptr, GraphicsPeerRejectReason::ChannelError, sendError};
    }

    PlaneChannel::Message message;
    PlaneText rxError;
    const auto status = channel->receive(&message, options.handshakeTimeoutMs, &rxError);
    if (status == PlaneChannel::ReceiveStatus::Timeout) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr, GraphicsPeerRejectReason::Timeout, GE_PLANE_TEXT("Timed out waiting for Welcome.")};
    }
    if (status != PlaneChannel::ReceiveStatus::Message || message.descriptor.has_value()) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            (rxError.size() == 0) ? GE_PLANE_TEXT("Channel closed during handshake.") : rxError};
    }

    MessageType type{};
    if (peekMessageHeader(message.payload, &type) != MessageHeaderStatus::Ok) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr, GraphicsPeerRejectReason::InvalidMessage, GE_PLANE_TEXT("Invalid handshake response header.")};
    }
    if (type == MessageType::Reject) {
        RejectMessage reject;
        channel->close();
        if (!decodeReject(message.payload, &reject)) {
            return GraphicsPeerConnectResult{
                nullptr, GraphicsPeerRejectReason::InvalidMessage, GE_PLANE_TEXT("Malformed Reject message.")};
        }
        return GraphicsPeerConnectResult{nullptr, reject.reason, detail::textFromUtf8(reject.detail)};
    }
    if (type != MessageType::Welcome) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr, GraphicsPeerRejectReason::InvalidMessage, GE_PLANE_TEXT("Unexpected handshake response message.")};
    }

    WelcomeMessage welcome;
    if (!decodeWelcome(message.payload, &welcome)) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr, GraphicsPeerRejectReason::InvalidMessage, GE_PLANE_TEXT("Malformed Welcome message.")};
    }
    if (!roleCanWrite(role) && !welcome.classes.empty()) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::InvalidMessage,
            GE_PLANE_TEXT("Welcome classes do not match the peer role.")};
    }

    // Assign a peer-process-unique admission domainId so sessions from distinct hosts or local engines never collide.
    const std::uint64_t localDomainId =
        (std::uint64_t{1} << 62U) | gNextPeerSessionDomainId.fetch_add(1U, std::memory_order_relaxed);
    auto core = std::make_shared<GraphicsFramePlanePeerSession::Core>(
        role, welcome.peerId, welcome.epoch, localDomainId, std::move(welcome.classes), std::move(channel),
        std::move(options));
    if (roleCanWrite(role)) {
        core->createWallet();
    }
    core->start();
    return GraphicsPeerConnectResult{
        std::unique_ptr<GraphicsFramePlanePeerSession>(new GraphicsFramePlanePeerSession(std::move(core))),
        GraphicsPeerRejectReason::None,
        {}};
}

} // namespace GraphicsFramePlane
