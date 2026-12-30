#include "backend/GraphicsFramePlaneTestProbe.h"
#include "backend/GraphicsOpenAddressedTable.h"
#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
#include "backend/GraphicsEngineTestHooks.h"
#endif
#include "backend/GraphicsSharedBroker.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/ManagedArenaBlock.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <mutex>
#include <new>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
namespace {
std::atomic<int> gFailWriteStage{0};
thread_local graphics_backend_testing::ScopedRegrantGap::Callback tRegrantGap = nullptr;
thread_local void* tRegrantGapContext = nullptr;
}
namespace graphics_backend_testing {
ScopedWriteStageFailure::ScopedWriteStageFailure(const Stage stage) noexcept
    : m_previous(gFailWriteStage.exchange(static_cast<int>(stage)))
{
}
ScopedWriteStageFailure::~ScopedWriteStageFailure()
{
    gFailWriteStage.store(m_previous);
}
ScopedRegrantGap::ScopedRegrantGap(const Callback callback, void* const context) noexcept
{
    tRegrantGap = callback;
    tRegrantGapContext = context;
}
ScopedRegrantGap::~ScopedRegrantGap()
{
    tRegrantGap = nullptr;
}
} // namespace graphics_backend_testing
#endif

namespace {

[[nodiscard]] bool writeStageFailureInjected(const int stage) noexcept
{
#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
    return gFailWriteStage.load(std::memory_order_acquire) == stage;
#else
    (void)stage;
    return false;
#endif
}

[[nodiscard]] constexpr bool isPowerOfTwo(const std::size_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

[[nodiscard]] bool isValidBackingClass(const GraphicsBackingClass& cls) noexcept
{
    return cls.slotCount > 0U && GraphicsSharedAllocation::canAllocateSize(cls.bytes, cls.alignment);
}

struct PeerEpochKey
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;

    friend bool operator==(const PeerEpochKey& lhs, const PeerEpochKey& rhs) noexcept
    {
        return lhs.peerId == rhs.peerId && lhs.epoch == rhs.epoch;
    }
};

void erasePeerKey(std::vector<PeerEpochKey>& vec, const PeerEpochKey& key) noexcept
{
    vec.erase(std::remove(vec.begin(), vec.end(), key), vec.end());
}

[[nodiscard]] bool containsPeerKey(const std::vector<PeerEpochKey>& vec, const PeerEpochKey& key) noexcept
{
    return std::find(vec.begin(), vec.end(), key) != vec.end();
}

void addUniquePeerKey(std::vector<PeerEpochKey>& vec, const PeerEpochKey& key)
{
    if (!containsPeerKey(vec, key))
    {
        vec.push_back(key);
    }
}

[[nodiscard]] GraphicsLeaseError mapArenaError(const GraphicsFrameError error) noexcept
{
    switch (error)
    {
    case GraphicsFrameError::Capacity: return GraphicsLeaseError::Capacity;
    case GraphicsFrameError::Disconnected: return GraphicsLeaseError::Disconnected;
    case GraphicsFrameError::InvalidInput: return GraphicsLeaseError::InvalidInput;
    case GraphicsFrameError::StaleGeneration: return GraphicsLeaseError::StaleGeneration;
    default: return GraphicsLeaseError::Allocation;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// GraphicsSharedCreditWallet
// ---------------------------------------------------------------------------

struct GraphicsSharedCreditWallet::Impl final
{
    struct CreditSlot final
    {
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        std::size_t bucketIndex = 0;
        // The wallet's own reference, so a builder dropped before publication cannot strand the credit.
        GraphicsAllocationRef backing;
        CreditSlot* prevReserved = nullptr;
        CreditSlot* nextReserved = nullptr;
        CreditSlot* nextFree = nullptr;
        CreditSlot* nextDrop = nullptr;
    };

    struct ClassBucket final
    {
        GraphicsBackingClass spec;
        std::vector<CreditSlot*> freeCredits;
        std::size_t reservedCount = 0;
        // Counts reserved credits that left the reservation (submitted or dropped); see GraphicsWalletClassProbe.
        std::uint64_t reservationReleases = 0;
        bool everGranted = false;
    };

    // Set once by setBorrowAuthority() before the context is used; read by the allocation-free import classification.
    std::weak_ptr<GraphicsBorrowAuthority> borrowAuthority;
    bool hasBorrowAuthority = false;

    struct RefusedShape final
    {
        std::size_t bytes = 0;
        std::size_t alignment = 0;
    };

    [[nodiscard]] static std::size_t nextPowerOfTwo(const std::size_t minCap) noexcept
    {
        std::size_t cap = 16U;
        while (cap < minCap)
        {
            if (cap > (std::numeric_limits<std::size_t>::max)() / 2U) return cap;
            cap <<= 1U;
        }
        return cap;
    }

    [[nodiscard]] std::size_t hashAlloc(const GraphicsAllocation* const ptr) const noexcept
    {
        std::uintptr_t v = reinterpret_cast<std::uintptr_t>(ptr);
        v ^= v >> 33U;
        v *= 0xff51afd7ed558ccdULL;
        v ^= v >> 33U;
        return static_cast<std::size_t>(v) & reservedMask;
    }

    [[nodiscard]] CreditSlot* acquireFreeSlotLocked() noexcept
    {
        CreditSlot* const slot = freeSlotHead;
        if (slot == nullptr) return nullptr;
        freeSlotHead = slot->nextFree;
        slot->nextFree = nullptr;
        slot->nextDrop = nullptr;
        slot->prevReserved = nullptr;
        slot->nextReserved = nullptr;
        return slot;
    }

    void releaseFreeSlotLocked(CreditSlot* const slot) noexcept
    {
        if (slot == nullptr) return;
        slot->allocationId = 0U;
        slot->leaseId = 0U;
        slot->generation = 0U;
        slot->bucketIndex = 0U;
        slot->prevReserved = nullptr;
        slot->nextReserved = nullptr;
        slot->nextDrop = nullptr;
        slot->nextFree = freeSlotHead;
        freeSlotHead = slot;
    }

    void returnDropListOutsideAndRecycle(CreditSlot* dropHead) noexcept
    {
        if (dropHead == nullptr) return;
        CreditSlot* cur = dropHead;
        while (cur != nullptr)
        {
            cur->backing = {};
            cur = cur->nextDrop;
        }
        std::lock_guard<std::mutex> lock(mutex);
        while (dropHead != nullptr)
        {
            CreditSlot* const next = dropHead->nextDrop;
            releaseFreeSlotLocked(dropHead);
            dropHead = next;
        }
    }

    [[nodiscard]] CreditSlot* findReservedLocked(const GraphicsAllocation* const key) const noexcept
    {
        if (reservedTable == nullptr || reservedCapacity == 0U || key == nullptr) return nullptr;
        std::size_t idx = hashAlloc(key);
        for (std::size_t probed = 0U; probed < reservedCapacity; ++probed)
        {
            CreditSlot* const cand = reservedTable[idx];
            if (cand == nullptr) return nullptr;
            if (cand->backing.get() == key) return cand;
            idx = (idx + 1U) & reservedMask;
        }
        return nullptr;
    }

    [[nodiscard]] bool insertReservedLocked(CreditSlot* const slot) noexcept
    {
        if (reservedTable == nullptr || reservedCapacity == 0U || slot == nullptr) return false;
        const GraphicsAllocation* const key = slot->backing.get();
        if (key == nullptr) return false;
        std::size_t idx = hashAlloc(key);
        for (std::size_t probed = 0U; probed < reservedCapacity; ++probed)
        {
            CreditSlot* const existing = reservedTable[idx];
            if (existing == nullptr)
            {
                reservedTable[idx] = slot;
                return true;
            }
            if (existing->backing.get() == key) return false;
            idx = (idx + 1U) & reservedMask;
        }
        return false;
    }

    [[nodiscard]] CreditSlot* findAndEraseReservedLocked(const GraphicsAllocation* const key) noexcept
    {
        if (reservedTable == nullptr || reservedCapacity == 0U || key == nullptr) return nullptr;
        std::size_t idx = hashAlloc(key);
        for (std::size_t probed = 0U; probed < reservedCapacity; ++probed)
        {
            CreditSlot* const cand = reservedTable[idx];
            if (cand == nullptr) return nullptr;
            if (cand->backing.get() == key)
            {
                graphics_backend_detail::eraseOpenAddressedSlot(
                    reservedTable.get(), reservedCapacity, idx,
                    [this](const CreditSlot& slot) noexcept { return hashAlloc(slot.backing.get()); });
                return cand;
            }
            idx = (idx + 1U) & reservedMask;
        }
        return nullptr;
    }

    void clearReservedTableLocked() noexcept
    {
        if (reservedTable != nullptr)
        {
            std::fill_n(reservedTable.get(), reservedCapacity, nullptr);
        }
    }

    void linkReservedLocked(CreditSlot* const slot) noexcept
    {
        slot->prevReserved = nullptr;
        slot->nextReserved = reservedHead;
        if (reservedHead != nullptr) reservedHead->prevReserved = slot;
        reservedHead = slot;
        if (slot->bucketIndex < buckets.size())
        {
            ++buckets[slot->bucketIndex].reservedCount;
        }
    }

    void unlinkReservedLocked(CreditSlot* const slot) noexcept
    {
        if (slot->prevReserved != nullptr)
        {
            slot->prevReserved->nextReserved = slot->nextReserved;
        }
        else if (reservedHead == slot)
        {
            reservedHead = slot->nextReserved;
        }
        if (slot->nextReserved != nullptr)
        {
            slot->nextReserved->prevReserved = slot->prevReserved;
        }
        slot->prevReserved = nullptr;
        slot->nextReserved = nullptr;
        if (slot->bucketIndex < buckets.size() && buckets[slot->bucketIndex].reservedCount > 0U)
        {
            --buckets[slot->bucketIndex].reservedCount;
            ++buckets[slot->bucketIndex].reservationReleases;
        }
    }

    /**
     * Returns the reserved credits of @p bucketIndex that were never submitted and that nothing but the wallet references
     * any more: a builder dropped before it published, or frames built on the credit and dropped without being submitted
     * (a failed invocation's provisional results). Their bytes were never handed to the host, so the credit is whole again.
     */
    void reclaimAbandonedLocked(const std::size_t bucketIndex) noexcept
    {
        CreditSlot* cur = reservedHead;
        while (cur != nullptr)
        {
            CreditSlot* next = cur->nextReserved;
            const auto* shared = static_cast<const GraphicsSharedAllocation*>(cur->backing.get());
            if (cur->bucketIndex == bucketIndex && shared != nullptr && shared->hasSoleReference())
            {
                GraphicsAllocationRef renewed;
                bool usable = true;
                if (shared->state() != GraphicsAllocationState::Writable)
                {
                    // A frame was built on it: the alias is Published for good, so the credit continues behind a fresh one.
                    auto fresh = aliasPool.renewWritableAlias(cur->backing);
                    if (fresh) renewed = std::move(fresh).value();
                    else usable = false;
                }
                if (usable)
                {
                    unlinkReservedLocked(cur);
                    (void)findAndEraseReservedLocked(cur->backing.get());
                    if (renewed) cur->backing = std::move(renewed);
                    buckets[bucketIndex].freeCredits.push_back(cur);
                }
            }
            cur = next;
        }
    }

    Impl(const GraphicsPeerId peer,
         const GraphicsConnectionEpoch epoch,
         const std::uint64_t domainId,
         std::vector<GraphicsBackingClass> classes,
         CreditRequestCallback callback)
        : peerId(peer)
        , epoch(epoch)
        , domainId(domainId)
        , requestCallback(std::move(callback))
    {
        std::sort(classes.begin(), classes.end(),
                  [](const GraphicsBackingClass& a, const GraphicsBackingClass& b) {
                      if (a.bytes != b.bytes) return a.bytes < b.bytes;
                      return a.alignment < b.alignment;
                  });
        std::size_t validCount = 0;
        for (const auto& cls : classes)
        {
            if (isValidBackingClass(cls)) ++validCount;
        }
        // Declared classes are metadata only: credit storage grows with the credits actually deposited.
        buckets.reserve(validCount);
        for (const auto& cls : classes)
        {
            if (isValidBackingClass(cls))
            {
                ClassBucket bucket;
                bucket.spec = cls;
                buckets.push_back(std::move(bucket));
            }
        }
    }

    /**
     * Grows the credit storage (slots, reserved index and alias objects) so @p credits credits fit. Allocates only
     * when the capacity grows; a wallet whose credits stay within its high-water mark never allocates here again.
     */
    [[nodiscard]] bool ensureCreditCapacityLocked(const std::size_t credits) noexcept
    {
        if (credits <= totalSlots) return true;
        try
        {
            const std::size_t added = credits - totalSlots;
            auto chunk = std::make_unique<CreditSlot[]>(added);
            const std::size_t minCap = (credits <= (std::numeric_limits<std::size_t>::max)() / 2U)
                ? (credits * 2U)
                : (std::numeric_limits<std::size_t>::max)();
            const std::size_t newCap = nextPowerOfTwo(minCap);
            std::unique_ptr<CreditSlot*[]> newTable;
            if (newCap > reservedCapacity) newTable = std::make_unique<CreditSlot*[]>(newCap);
            slotChunks.reserve(slotChunks.size() + 1U);
            for (std::size_t i = added; i > 0U; --i)
            {
                CreditSlot& slot = chunk[i - 1U];
                slot.nextFree = freeSlotHead;
                freeSlotHead = &slot;
            }
            slotChunks.push_back(std::move(chunk));
            totalSlots = credits;
            if (newTable)
            {
                reservedTable = std::move(newTable);
                reservedCapacity = newCap;
                reservedMask = newCap - 1U;
                for (CreditSlot* cur = reservedHead; cur != nullptr; cur = cur->nextReserved)
                {
                    (void)insertReservedLocked(cur);
                }
            }
            (void)aliasPool.warmup(credits);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    ~Impl() = default;

    [[nodiscard]] bool isRefusedLocked(const std::size_t bytes, const std::size_t alignment) const noexcept
    {
        for (const auto& r : refusedShapes)
        {
            if (r.bytes == bytes && r.alignment == alignment) return true;
        }
        return false;
    }

    /** A refused class whose bucket never held a credit: the refusal wins over the empty bucket. */
    [[nodiscard]] bool isRefusedUnusedBucketLocked(const std::size_t bucketIndex) const noexcept
    {
        const ClassBucket& bucket = buckets[bucketIndex];
        return !bucket.everGranted && bucket.freeCredits.empty() && bucket.reservedCount == 0U
            && isRefusedLocked(bucket.spec.bytes, bucket.spec.alignment);
    }

    [[nodiscard]] bool isRefusedBytesLocked(const std::size_t bytes) const noexcept
    {
        for (const auto& r : refusedShapes)
        {
            if (r.bytes == bytes) return true;
        }
        return false;
    }

    [[nodiscard]] std::size_t findFittingBucketLocked(
        const std::size_t bytes, const std::size_t alignment) const noexcept
    {
        for (std::size_t i = 0; i < buckets.size(); ++i)
        {
            if (buckets[i].spec.bytes >= bytes && buckets[i].spec.alignment >= alignment)
            {
                return i;
            }
        }
        return buckets.size();
    }

    [[nodiscard]] std::size_t findFittingBucketForBytesLocked(const std::size_t bytes) const noexcept
    {
        for (std::size_t i = 0; i < buckets.size(); ++i)
        {
            if (buckets[i].spec.bytes >= bytes)
            {
                return i;
            }
        }
        return buckets.size();
    }

    struct BatchCheckVisitor final
    {
        const Impl& impl;
        std::size_t matched = 0;
        std::size_t foreign = 0;

        template <typename T>
        void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
        {
            if (span.empty()) return;
            if (impl.findReservedLocked(span.allocation().get()) != nullptr)
            {
                ++matched;
            }
            else
            {
                ++foreign;
            }
        }
    };

    struct SubmittedLeaseSpanVisitor final
    {
        Impl& impl;
        GraphicsSubmittedLease* out;
        std::size_t maxOut;
        std::size_t& outCount;
        CreditSlot*& drops;

        void visitAlloc(const GraphicsAllocation* const alloc) noexcept
        {
            if (alloc == nullptr) return;
            CreditSlot* const slot = impl.findAndEraseReservedLocked(alloc);
            if (slot == nullptr) return;
            if (outCount < maxOut)
            {
                out[outCount++] = GraphicsSubmittedLease{
                    slot->allocationId, slot->leaseId, slot->generation};
            }
            impl.unlinkReservedLocked(slot);
            slot->nextDrop = drops;
            drops = slot;
        }

        template <typename T>
        void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
        {
            if (!span.empty()) visitAlloc(span.allocation().get());
        }
    };

    [[nodiscard]] GraphicsResult<GraphicsAllocationSlice> reserveFromBucketLocked(
        const std::size_t bucketIndex,
        const std::size_t sliceBytes,
        bool& outHasCallback,
        GraphicsPeerId& outPeer,
        GraphicsConnectionEpoch& outEpoch,
        std::size_t& outReqBytes,
        std::size_t& outReqAlign,
        CreditSlot*& outBadSlot,
        const bool requestOnMiss = true) noexcept
    {
        auto& bucket = buckets[bucketIndex];
        if (bucket.freeCredits.empty())
        {
            reclaimAbandonedLocked(bucketIndex);
        }
        if (!bucket.freeCredits.empty())
        {
            auto* const slot = bucket.freeCredits.back();
            bucket.freeCredits.pop_back();
            const GraphicsAllocation* key = slot->backing.get();
            if (key == nullptr || slot->backing->state() != GraphicsAllocationState::Writable
                || slot->backing->capacity() < sliceBytes)
            {
                slot->nextDrop = nullptr;
                outBadSlot = slot;
                return GraphicsFrameError::Allocation;
            }
            if (!insertReservedLocked(slot))
            {
                slot->nextDrop = nullptr;
                outBadSlot = slot;
                return GraphicsFrameError::Allocation;
            }
            GraphicsAllocationRef handed = slot->backing;
            linkReservedLocked(slot);
            return GraphicsAllocationSlice{std::move(handed), 0U, sliceBytes};
        }
        if (requestOnMiss && requestCallback)
        {
            ++asyncRequests;
            outHasCallback = true;
            outPeer = peerId;
            outEpoch = epoch;
            outReqBytes = bucket.spec.bytes;
            outReqAlign = bucket.spec.alignment;
        }
        return GraphicsFrameError::NoReadyCredit;
    }

    const GraphicsPeerId peerId = 0;
    const GraphicsConnectionEpoch epoch = 0;
    const std::uint64_t domainId = 0;
    const CreditRequestCallback requestCallback;
    std::size_t totalSlots = 0;
    GraphicsSharedAllocationPool aliasPool;

    mutable std::mutex mutex;
    bool shuttingDown = false;
    std::size_t asyncRequests = 0;
    std::vector<ClassBucket> buckets;
    std::vector<RefusedShape> refusedShapes;
    std::vector<std::unique_ptr<CreditSlot[]>> slotChunks;
    CreditSlot* freeSlotHead = nullptr;
    std::unique_ptr<CreditSlot*[]> reservedTable;
    std::size_t reservedCapacity = 0;
    std::size_t reservedMask = 0;
    CreditSlot* reservedHead = nullptr;
};

class GraphicsSharedWalletAllocator final : public GraphicsFrameAllocator
{
public:
    explicit GraphicsSharedWalletAllocator(std::shared_ptr<GraphicsSharedCreditWallet::Impl> impl) noexcept
        : m_impl(std::move(impl))
    {
    }

    GraphicsResult<GraphicsAllocationSlice> allocate(
        const std::size_t bytes, const std::size_t alignment) noexcept override
    {
        FRAMEPLANE_TEST_PROBE(PeerPublish);
        if (bytes == 0U || !isPowerOfTwo(alignment))
        {
            return GraphicsFrameError::InvalidInput;
        }
        auto impl = m_impl;
        if (!impl) return GraphicsFrameError::Disconnected;

        bool hasCallback = false;
        GraphicsPeerId peer = 0;
        GraphicsConnectionEpoch epoch = 0;
        std::size_t reqBytes = bytes;
        std::size_t reqAlign = alignment;
        GraphicsResult<GraphicsAllocationSlice> result(GraphicsFrameError::ClassNotPrepared);
        // Declared before the mutex so invalid slots and their backing refs drop outside the lock.
        GraphicsSharedCreditWallet::Impl::CreditSlot* badSlot = nullptr;
        {
            std::lock_guard<std::mutex> lock(impl->mutex);
            if (impl->shuttingDown)
            {
                result = GraphicsFrameError::Disconnected;
            }
            else
            {
                const std::size_t bucketIndex = impl->findFittingBucketLocked(bytes, alignment);
                if (bucketIndex < impl->buckets.size() && impl->isRefusedUnusedBucketLocked(bucketIndex))
                {
                    result = GraphicsFrameError::ClassRefused;
                }
                else if (bucketIndex < impl->buckets.size())
                {
                    result = impl->reserveFromBucketLocked(
                        bucketIndex, bytes, hasCallback, peer, epoch, reqBytes, reqAlign, badSlot);
                }
                else if (impl->isRefusedLocked(bytes, alignment))
                {
                    result = GraphicsFrameError::ClassRefused;
                }
                else
                {
                    result = GraphicsFrameError::ClassNotPrepared;
                }
            }
        }
        if (badSlot != nullptr)
        {
            impl->returnDropListOutsideAndRecycle(badSlot);
        }

        if (result.hasValue()) return result;
        if (hasCallback)
        {
            impl->requestCallback(peer, epoch, reqBytes, reqAlign);
        }
        return result;
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        GraphicsAllocationOrigin, std::size_t, ExternalAllocationFactory, void*) noexcept override
    {
        return GraphicsFrameError::InvalidInput;
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(const GraphicsAllocationRef&) noexcept override
    {
        return GraphicsFrameError::InvalidInput;
    }

    /**
     * With a borrow authority only a backing it authorizes (a live Reader lease of this peer and epoch, or a writer backing
     * this peer holds) is used as it is; everything else, including a Published backing of this very domain that carries no
     * live lease, is copied by the builder into a credit. Without one the default (every Published backing as it is) stands.
     */
    [[nodiscard]] GraphicsImportDecision classifyImport(const GraphicsAllocation& allocation) const noexcept override
    {
        if (allocation.state() != GraphicsAllocationState::Published) return {GraphicsImportAction::Invalid, GraphicsMaterializeReason::NotCopied};
        if (!m_impl || !m_impl->hasBorrowAuthority) return {GraphicsImportAction::Admitted, GraphicsMaterializeReason::NotCopied};
        if (const auto authority = m_impl->borrowAuthority.lock()) {
            if (authority->authorizes(allocation)) return {GraphicsImportAction::Admitted, GraphicsMaterializeReason::NotCopied};
        }
        return {GraphicsImportAction::Materialize, GraphicsMaterializeReason::NotShareable};
    }

    bool isManaged() const noexcept override { return true; }
    std::uint64_t domainId() const noexcept override { return m_impl ? m_impl->domainId : 0U; }

private:
    std::shared_ptr<GraphicsSharedCreditWallet::Impl> m_impl;
};

GraphicsSharedCreditWallet::GraphicsSharedCreditWallet(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::uint64_t domainId,
    std::vector<GraphicsBackingClass> classes,
    CreditRequestCallback requestCallback)
    : m_impl(std::make_shared<Impl>(peerId, epoch, domainId, std::move(classes), std::move(requestCallback)))
    , m_context(std::make_shared<GraphicsSharedWalletAllocator>(m_impl))
{
}

GraphicsSharedCreditWallet::~GraphicsSharedCreditWallet()
{
    shutdown();
}

GraphicsPeerId GraphicsSharedCreditWallet::peerId() const noexcept
{
    return m_impl ? m_impl->peerId : 0U;
}

GraphicsConnectionEpoch GraphicsSharedCreditWallet::epoch() const noexcept
{
    return m_impl ? m_impl->epoch : 0U;
}

std::uint64_t GraphicsSharedCreditWallet::domainId() const noexcept
{
    return m_impl ? m_impl->domainId : 0U;
}

bool GraphicsSharedCreditWallet::prepareClasses(const GraphicsBackingClass* const classes, const std::size_t count)
{
    if (!m_impl || (count > 0U && classes == nullptr)) return false;
    if (count == 0U) return true;

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return false;

    std::vector<GraphicsBackingClass> toInsert;
    for (std::size_t i = 0; i < count; ++i)
    {
        const GraphicsBackingClass& cls = classes[i];
        if (!isValidBackingClass(cls)) return false;
        bool found = false;
        for (const auto& bucket : m_impl->buckets)
        {
            if (bucket.spec.bytes == cls.bytes && bucket.spec.alignment == cls.alignment)
            {
                found = true;
                break;
            }
        }
        if (!found)
        {
            bool dupPending = false;
            for (auto& pending : toInsert)
            {
                if (pending.bytes == cls.bytes && pending.alignment == cls.alignment)
                {
                    if (cls.slotCount > pending.slotCount) pending.slotCount = cls.slotCount;
                    dupPending = true;
                    break;
                }
            }
            if (!dupPending)
            {
                toInsert.push_back(cls);
            }
        }
    }

    // Declarations are metadata only: credit storage grows when credits are deposited (ensureCreditCapacity).
    m_impl->buckets.reserve(m_impl->buckets.size() + toInsert.size());

    for (std::size_t i = 0; i < count; ++i)
    {
        const GraphicsBackingClass& cls = classes[i];
        for (auto& bucket : m_impl->buckets)
        {
            if (bucket.spec.bytes == cls.bytes && bucket.spec.alignment == cls.alignment)
            {
                if (cls.slotCount > bucket.spec.slotCount)
                {
                    bucket.spec.slotCount = cls.slotCount;
                }
                break;
            }
        }
    }
    for (const auto& cls : toInsert)
    {
        Impl::ClassBucket bucket;
        bucket.spec = cls;
        m_impl->buckets.push_back(std::move(bucket));
    }

    std::vector<std::pair<Impl::CreditSlot*, GraphicsBackingClass>> reservedSpecs;
    for (Impl::CreditSlot* cur = m_impl->reservedHead; cur != nullptr; cur = cur->nextReserved)
    {
        if (cur->bucketIndex < m_impl->buckets.size())
        {
            reservedSpecs.emplace_back(cur, m_impl->buckets[cur->bucketIndex].spec);
        }
    }

    std::sort(m_impl->buckets.begin(), m_impl->buckets.end(),
              [](const Impl::ClassBucket& a, const Impl::ClassBucket& b) {
                  if (a.spec.bytes != b.spec.bytes) return a.spec.bytes < b.spec.bytes;
                  return a.spec.alignment < b.spec.alignment;
              });
    for (std::size_t bi = 0; bi < m_impl->buckets.size(); ++bi)
    {
        for (Impl::CreditSlot* const s : m_impl->buckets[bi].freeCredits)
        {
            s->bucketIndex = bi;
        }
    }
    for (const auto& entry : reservedSpecs)
    {
        for (std::size_t bi = 0; bi < m_impl->buckets.size(); ++bi)
        {
            if (m_impl->buckets[bi].spec.bytes == entry.second.bytes
                && m_impl->buckets[bi].spec.alignment == entry.second.alignment)
            {
                entry.first->bucketIndex = bi;
                break;
            }
        }
    }
    return true;
}

bool GraphicsSharedCreditWallet::forgetClass(const std::size_t bytes, const std::size_t alignment)
{
    if (!m_impl || bytes == 0U || !isPowerOfTwo(alignment)) return false;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return true;
    std::size_t index = m_impl->buckets.size();
    for (std::size_t i = 0; i < m_impl->buckets.size(); ++i)
    {
        if (m_impl->buckets[i].spec.bytes == bytes && m_impl->buckets[i].spec.alignment == alignment)
        {
            index = i;
            break;
        }
    }
    if (index == m_impl->buckets.size()) return true;
    const Impl::ClassBucket& bucket = m_impl->buckets[index];
    if (!bucket.freeCredits.empty() || bucket.reservedCount != 0U) return false;

    m_impl->buckets.erase(m_impl->buckets.begin() + static_cast<std::ptrdiff_t>(index));
    for (std::size_t bi = index; bi < m_impl->buckets.size(); ++bi)
    {
        for (Impl::CreditSlot* const slot : m_impl->buckets[bi].freeCredits)
        {
            slot->bucketIndex = bi;
        }
    }
    for (Impl::CreditSlot* cur = m_impl->reservedHead; cur != nullptr; cur = cur->nextReserved)
    {
        if (cur->bucketIndex > index) --cur->bucketIndex;
    }
    return true;
}

void GraphicsSharedCreditWallet::setBorrowAuthority(std::weak_ptr<GraphicsBorrowAuthority> authority)
{
    if (!m_impl) return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->borrowAuthority = std::move(authority);
    m_impl->hasBorrowAuthority = true;
}

void GraphicsSharedCreditWallet::markClassRefused(const std::size_t bytes, const std::size_t alignment)
{
    if (!m_impl || bytes == 0U || !isPowerOfTwo(alignment)) return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->isRefusedLocked(bytes, alignment))
    {
        m_impl->refusedShapes.push_back(Impl::RefusedShape{bytes, alignment});
    }
}

bool GraphicsSharedCreditWallet::isClassRefused(
    const std::size_t bytes, const std::size_t alignment) const noexcept
{
    if (!m_impl || bytes == 0U || !isPowerOfTwo(alignment)) return false;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->isRefusedLocked(bytes, alignment);
}

GraphicsWalletClassProbe GraphicsSharedCreditWallet::probeClass(
    const std::size_t bytes, const std::size_t alignment) const noexcept
{
    GraphicsWalletClassProbe probe{};
    if (!m_impl || bytes == 0U || !isPowerOfTwo(alignment)) return probe;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return probe;
    const std::size_t idx = m_impl->findFittingBucketLocked(bytes, alignment);
    if (idx < m_impl->buckets.size())
    {
        if (m_impl->buckets[idx].freeCredits.empty())
        {
            m_impl->reclaimAbandonedLocked(idx);
        }
        const auto& bucket = m_impl->buckets[idx];
        probe.prepared = true;
        probe.everGranted = bucket.everGranted;
        probe.freeCredits = bucket.freeCredits.size();
        probe.reservedCredits = bucket.reservedCount;
        probe.reservationReleases = bucket.reservationReleases;
        probe.slotCount = bucket.spec.slotCount;
        probe.classBytes = bucket.spec.bytes;
        probe.classAlignment = bucket.spec.alignment;
        return probe;
    }
    probe.refused = m_impl->isRefusedLocked(bytes, alignment);
    return probe;
}

bool GraphicsSharedCreditWallet::ensureCreditCapacity(const std::size_t credits)
{
    if (!m_impl) return false;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return false;
    if (!m_impl->ensureCreditCapacityLocked(credits)) return false;
    for (auto& bucket : m_impl->buckets)
    {
        const std::size_t wanted = (std::min)(bucket.spec.slotCount, credits);
        if (bucket.freeCredits.capacity() >= wanted) continue;
        try
        {
            bucket.freeCredits.reserve(wanted);
        }
        catch (...)
        {
            return false;
        }
    }
    return true;
}

bool GraphicsSharedCreditWallet::depositCredit(
    const GraphicsWriterGrant& grant, GraphicsAllocationRef writableBacking)
{
    if (!m_impl || !writableBacking || grant.allocationId == 0U || grant.leaseId == 0U
        || grant.generation == 0U || grant.peerId != m_impl->peerId || grant.epoch != m_impl->epoch
        || writableBacking->state() != GraphicsAllocationState::Writable
        || writableBacking->generation() != grant.generation)
    {
        return false;
    }

    // Frames reference a wallet-owned alias, so its reference count shows when a reservation was abandoned.
    auto aliasRes = m_impl->aliasPool.createWritableAlias(writableBacking);
    if (!aliasRes) return false;
    if (graphics_backend_detail::shouldForceAllocationFailure()) return false;

    GraphicsAllocationRef alias = std::move(aliasRes).value();
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return false;

    const std::size_t bucketIndex = m_impl->findFittingBucketLocked(grant.classBytes, grant.alignment);
    if (bucketIndex >= m_impl->buckets.size()) return false;

    auto& bucket = m_impl->buckets[bucketIndex];
    if (bucket.spec.bytes != grant.classBytes || bucket.spec.alignment != grant.alignment)
    {
        return false;
    }
    if (bucket.freeCredits.size() + bucket.reservedCount >= bucket.spec.slotCount)
    {
        return false;
    }
    // Normally the caller grew the storage ahead of the credit (ensureCreditCapacity); otherwise grow it here.
    if (m_impl->freeSlotHead == nullptr
        && !m_impl->ensureCreditCapacityLocked((std::max)(m_impl->totalSlots * 2U, std::size_t{4U})))
    {
        return false;
    }
    try
    {
        bucket.freeCredits.reserve(bucket.freeCredits.size() + 1U);
    }
    catch (...)
    {
        return false;
    }
    Impl::CreditSlot* const slot = m_impl->acquireFreeSlotLocked();
    if (slot == nullptr) return false;

    slot->allocationId = grant.allocationId;
    slot->leaseId = grant.leaseId;
    slot->generation = grant.generation;
    slot->bucketIndex = bucketIndex;
    slot->backing = std::move(alias);
    bucket.everGranted = true;
    bucket.freeCredits.push_back(slot);
    return true;
}

GraphicsResult<GraphicsAllocationSlice> GraphicsSharedCreditWallet::reserveFrameCredit(
    const std::size_t sampleBytes) noexcept
{
    return reserveFrameCredit(sampleBytes, true);
}

GraphicsResult<GraphicsAllocationSlice> GraphicsSharedCreditWallet::reserveFrameCredit(
    const std::size_t sampleBytes, const bool requestOnMiss) noexcept
{
    if (sampleBytes == 0U) return GraphicsFrameError::InvalidInput;
    auto impl = m_impl;
    if (!impl) return GraphicsFrameError::Disconnected;

    bool hasCallback = false;
    GraphicsPeerId peer = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t reqBytes = sampleBytes;
    std::size_t reqAlign = 0;
    GraphicsResult<GraphicsAllocationSlice> result(GraphicsFrameError::ClassNotPrepared);
    Impl::CreditSlot* badSlot = nullptr;
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->shuttingDown)
        {
            result = GraphicsFrameError::Disconnected;
        }
        else
        {
            const std::size_t bucketIndex = impl->findFittingBucketForBytesLocked(sampleBytes);
            if (bucketIndex < impl->buckets.size() && impl->isRefusedUnusedBucketLocked(bucketIndex))
            {
                result = GraphicsFrameError::ClassRefused;
            }
            else if (bucketIndex < impl->buckets.size())
            {
                const std::size_t capBytes = impl->buckets[bucketIndex].spec.bytes;
                result = impl->reserveFromBucketLocked(
                    bucketIndex, capBytes, hasCallback, peer, epoch, reqBytes, reqAlign, badSlot, requestOnMiss);
            }
            else if (impl->isRefusedBytesLocked(sampleBytes))
            {
                result = GraphicsFrameError::ClassRefused;
            }
            else
            {
                result = GraphicsFrameError::ClassNotPrepared;
            }
        }
    }
    if (badSlot != nullptr)
    {
        impl->returnDropListOutsideAndRecycle(badSlot);
    }
    if (result.hasValue()) return result;
    if (hasCallback && impl->requestCallback)
    {
        impl->requestCallback(peer, epoch, reqBytes, reqAlign);
    }
    return result;
}

std::size_t GraphicsSharedCreditWallet::availableCredits() const noexcept
{
    if (!m_impl) return 0U;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return 0U;
    std::size_t total = 0U;
    for (const auto& bucket : m_impl->buckets)
    {
        total += bucket.freeCredits.size();
    }
    return total;
}

std::size_t GraphicsSharedCreditWallet::availableCreditsFor(
    const std::size_t bytes, const std::size_t alignment) const noexcept
{
    if (!m_impl || bytes == 0U || !isPowerOfTwo(alignment)) return 0U;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return 0U;
    const std::size_t idx = m_impl->findFittingBucketLocked(bytes, alignment);
    if (idx >= m_impl->buckets.size()) return 0U;
    if (m_impl->buckets[idx].freeCredits.empty())
    {
        m_impl->reclaimAbandonedLocked(idx);
    }
    return m_impl->buckets[idx].freeCredits.size();
}

std::size_t GraphicsSharedCreditWallet::asyncRequestCount() const noexcept
{
    if (!m_impl) return 0U;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->asyncRequests;
}

std::size_t GraphicsSharedCreditWallet::takeSubmittedLeases(
    const GraphicsFrame& frame,
    GraphicsSubmittedLease* const outLeases,
    const std::size_t maxLeases) noexcept
{
    if (!m_impl || (maxLeases > 0U && outLeases == nullptr)) return 0U;

    std::size_t count = 0U;
    // Declared before the lock so extracted slots and their backing refs drop outside mutex.
    Impl::CreditSlot* dropHead = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (!m_impl->shuttingDown)
        {
            Impl::SubmittedLeaseSpanVisitor visitor{*m_impl, outLeases, maxLeases, count, dropHead};
            graphics_frame_detail::forEachSpan(frame, visitor);
        }
    }
    m_impl->returnDropListOutsideAndRecycle(dropHead);
    return count;
}

std::vector<GraphicsSubmittedLease> GraphicsSharedCreditWallet::takeSubmittedLeases(const GraphicsFrame& frame)
{
    std::vector<GraphicsSubmittedLease> out;
    if (!m_impl) return out;
    std::size_t cap = 0U;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        cap = m_impl->totalSlots;
    }
    if (cap == 0U) return out;
    out.resize(cap);
    const std::size_t count = takeSubmittedLeases(frame, out.data(), out.size());
    out.resize(count);
    return out;
}

std::size_t GraphicsSharedCreditWallet::takeSubmittedLeasesBatch(
    const GraphicsFrame* const* const frames,
    const std::size_t frameCount,
    GraphicsSubmittedLease* const outLeases,
    const std::size_t maxLeases,
    bool* const needsTransaction) noexcept
{
    if (!m_impl || frames == nullptr || frameCount == 0U || (maxLeases > 0U && outLeases == nullptr))
    {
        return 0U;
    }

    std::size_t count = 0U;
    Impl::CreditSlot* dropHead = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (!m_impl->shuttingDown)
        {
            for (std::size_t i = 0; i < frameCount; ++i)
            {
                if (frames[i] == nullptr) return 0U;
                Impl::BatchCheckVisitor check{*m_impl, 0U, 0U};
                graphics_frame_detail::forEachSpan(*frames[i], check);
                if (needsTransaction != nullptr && (check.foreign != 0U || check.matched == 0U))
                {
                    *needsTransaction = true;
                    return 0U;
                }
                if (check.matched == 0U) return 0U;
            }
            Impl::SubmittedLeaseSpanVisitor visitor{*m_impl, outLeases, maxLeases, count, dropHead};
            for (std::size_t i = 0; i < frameCount; ++i)
            {
                graphics_frame_detail::forEachSpan(*frames[i], visitor);
            }
        }
    }
    m_impl->returnDropListOutsideAndRecycle(dropHead);
    return count;
}

std::size_t GraphicsSharedCreditWallet::takeSubmittedLeasesExact(
    const GraphicsAllocation* const* const allocations,
    const std::size_t allocationCount,
    GraphicsSubmittedLease* const outLeases,
    const std::size_t maxLeases) noexcept
{
    if (!m_impl || allocations == nullptr || allocationCount == 0U || allocationCount > maxLeases
        || outLeases == nullptr)
    {
        return 0U;
    }

    std::size_t count = 0U;
    Impl::CreditSlot* dropHead = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return 0U;
        // Verify first, consume second: a credit that is not (or no longer) reserved refuses the whole seal.
        for (std::size_t i = 0; i < allocationCount; ++i)
        {
            if (allocations[i] == nullptr || m_impl->findReservedLocked(allocations[i]) == nullptr) return 0U;
            for (std::size_t j = 0; j < i; ++j)
            {
                if (allocations[j] == allocations[i]) return 0U;
            }
        }
        for (std::size_t i = 0; i < allocationCount; ++i)
        {
            Impl::CreditSlot* const slot = m_impl->findAndEraseReservedLocked(allocations[i]);
            if (slot == nullptr) continue; // unreachable after the verification above
            outLeases[count++] = GraphicsSubmittedLease{slot->allocationId, slot->leaseId, slot->generation};
            m_impl->unlinkReservedLocked(slot);
            slot->nextDrop = dropHead;
            dropHead = slot;
        }
    }
    m_impl->returnDropListOutsideAndRecycle(dropHead);
    return count;
}

std::size_t GraphicsSharedCreditWallet::reclaimCredits(
    const std::size_t classBytes,
    const std::size_t alignment,
    const std::size_t maxCount) noexcept
{
    if (!m_impl || maxCount == 0U || classBytes == 0U || !isPowerOfTwo(alignment))
    {
        return 0U;
    }

    Impl::CreditSlot* dropHead = nullptr;
    std::size_t reclaimed = 0U;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return 0U;

        const std::size_t bucketIndex = m_impl->findFittingBucketLocked(classBytes, alignment);
        if (bucketIndex >= m_impl->buckets.size()) return 0U;

        auto& bucket = m_impl->buckets[bucketIndex];
        if (bucket.spec.bytes != classBytes || bucket.spec.alignment != alignment)
        {
            return 0U;
        }
        m_impl->reclaimAbandonedLocked(bucketIndex);

        while (reclaimed < maxCount && !bucket.freeCredits.empty())
        {
            Impl::CreditSlot* const slot = bucket.freeCredits.back();
            bucket.freeCredits.pop_back();
            slot->nextDrop = dropHead;
            dropHead = slot;
            ++reclaimed;
        }
    }

    m_impl->returnDropListOutsideAndRecycle(dropHead);
    return reclaimed;
}

void GraphicsSharedCreditWallet::shutdown() noexcept
{
    if (!m_impl) return;
    std::vector<Impl::ClassBucket> dropBuckets;
    Impl::CreditSlot* dropReserved = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return;
        m_impl->shuttingDown = true;

        dropBuckets = std::move(m_impl->buckets);
        dropReserved = m_impl->reservedHead;
        m_impl->reservedHead = nullptr;
        m_impl->clearReservedTableLocked();
    }
    for (auto& bucket : dropBuckets)
    {
        for (Impl::CreditSlot* slot : bucket.freeCredits)
        {
            slot->backing = {};
        }
    }
    while (dropReserved != nullptr)
    {
        Impl::CreditSlot* slot = dropReserved;
        dropReserved = slot->nextReserved;
        slot->prevReserved = nullptr;
        slot->nextReserved = nullptr;
        slot->backing = {};
    }
}

// ---------------------------------------------------------------------------
// GraphicsSharedBroker
// ---------------------------------------------------------------------------

struct GraphicsSharedBroker::Impl final : public graphics_backend_detail::BrokerArenaObserver
{
    enum class EpochStatus : std::uint8_t
    {
        Active = 1,
        UncertainDisconnected = 2,
        Dead = 3
    };

    enum class LeaseStatus : std::uint8_t
    {
        Active = 1,
        // Published writer lease: a retaining holder until releaseLease() ends it.
        Retained = 2,
        Quarantined = 4
    };

    struct ProducerCreditCell final
    {
        std::uint64_t producerId = 0;
        std::ptrdiff_t delta = 0;
        std::ptrdiff_t drainingDelta = 0;
        bool dirty = false;
        ProducerCreditCell* nextOwned = nullptr;
        ProducerCreditCell* nextDirty = nullptr;
        ProducerCreditCell* nextDraining = nullptr;
    };

    struct ClassSlotState
    {
        GraphicsBackingClass spec;
        std::size_t heldCredits = 0;
        std::size_t inFlightSlots = 0;
    };

    struct PeerEpochSession
    {
        GraphicsPeerId peerId = 0;
        GraphicsConnectionEpoch epoch = 0;
        std::uint64_t producerId = 0;
        bool isWriter = false;
        EpochStatus status = EpochStatus::Active;
        ProducerCreditCell* creditCell = nullptr;
        std::vector<ClassSlotState> classes;
    };

    struct BackingRecord
    {
        GraphicsAllocationId allocationId = 0;
        std::uint64_t producerId = 0;
        ProducerCreditCell* creditCell = nullptr;
        std::size_t classBytes = 0;
        std::size_t classAlignment = 0;
        std::size_t mappedBytes = 0;
        std::size_t payloadOffset = 0;
        std::size_t payloadAlignment = 0;
        GraphicsAllocationRef blockRef;
        GraphicsBackingState state = GraphicsBackingState::Granted;
        std::uint32_t generation = 0;
        std::uint64_t lastArenaSeq = 0;
        std::uint64_t pinEpoch = 1;
        bool arenaPinned = true;
        bool arenaQuarantined = false;
        bool arenaRetired = false;
        bool writerQuarantined = false;
        bool regrantPending = false;
        std::size_t localViewPins = 0;
        bool countsAsInFlightSlot = false;
        bool countsAsGrantedCredit = false;
        // Granted by grantWriterExact(): outside every class, never regranted to a class grant.
        bool exactGrant = false;
        // Fixed buffer-set ownership (0 for elastic class and exact grants).
        GraphicsBufferSetId bufferSetId = 0;
        std::uint32_t bufferSetSlot = 0;
        GraphicsPeerId slotOwnerPeerId = 0;
        GraphicsConnectionEpoch slotOwnerEpoch = 0;

        GraphicsLeaseId activeWriterLeaseId = 0;
        GraphicsPeerId activeWriterPeerId = 0;
        GraphicsConnectionEpoch activeWriterEpoch = 0;
        std::vector<GraphicsLeaseId> activeReaderLeases;
        GraphicsLeaseId retainedWriterLeaseId = 0;
        // Read-only mapping shared by every local view of this backing; created once, never per frame.
        std::shared_ptr<Ipc::SharedRegion> readOnlyMap;

        std::vector<PeerEpochKey> installedWriterPeers;
        std::vector<PeerEpochKey> installedReaderPeers;
        std::vector<PeerEpochKey> quarantineEpochs;

        BackingRecord* prevLive = nullptr;
        BackingRecord* nextLive = nullptr;
        BackingRecord* nextFreed = nullptr;
    };

    struct BufferSetRecord
    {
        GraphicsBufferSetId setId = 0;
        GraphicsPeerId peerId = 0;
        GraphicsConnectionEpoch epoch = 0;
        std::uint64_t producerId = 0;
        std::size_t bytes = 0;
        std::size_t alignment = 0;
        bool released = false;
        std::vector<GraphicsAllocationId> slots;
    };

    struct FreedBatch final
    {
        BackingRecord* head = nullptr;
        BackingRecord* tail = nullptr;
        bool capacityAvailable = false;
        std::vector<GraphicsBufferSetReturnedSlot> returnedFixedSlots;

        FreedBatch() noexcept = default;
        FreedBatch(const FreedBatch&) = delete;
        FreedBatch& operator=(const FreedBatch&) = delete;

        ~FreedBatch()
        {
            clear();
        }

        [[nodiscard]] bool empty() const noexcept
        {
            return head == nullptr;
        }

        void push(BackingRecord* const rec) noexcept
        {
            if (rec == nullptr) return;
            rec->nextFreed = nullptr;
            if (tail != nullptr)
            {
                tail->nextFreed = rec;
            }
            else
            {
                head = rec;
            }
            tail = rec;
        }

        [[nodiscard]] BackingRecord* pop() noexcept
        {
            BackingRecord* rec = head;
            if (rec == nullptr) return nullptr;
            head = rec->nextFreed;
            if (head == nullptr) tail = nullptr;
            rec->nextFreed = nullptr;
            return rec;
        }

        void clear() noexcept
        {
            while (BackingRecord* rec = pop())
            {
                rec->blockRef = {};
                rec->readOnlyMap.reset();
                delete rec;
            }
            capacityAvailable = false;
            returnedFixedSlots.clear();
        }
    };

    enum class CallbackSlotKind : std::uint8_t
    {
        BackingFreed = 0,
        CapacityAvailable = 1,
        ReclaimNeeded = 2,
        BudgetReclaim = 3,
        FixedSlotReturned = 4
    };

    struct CallbackRecord final
    {
        std::uint64_t id = 0;
        std::shared_ptr<void> context;
        void (*freedNotify)(void* context, GraphicsFreedBacking freed) noexcept = nullptr;
        void (*capacityNotify)(void* context) noexcept = nullptr;
        void (*budgetReclaimNotify)(void*, const graphics_backend_detail::BrokerBudgetEvent&) noexcept = nullptr;
        void (*reclaimNotify)(void* context, GraphicsReclaimRequest request) noexcept = nullptr;
        void (*fixedSlotReturnedNotify)(void* context, GraphicsBufferSetReturnedSlot returned) noexcept = nullptr;
    };

    struct CallbackSlot final
    {
        std::atomic<bool> hasCallback{false};
        std::mutex mutex;
        bool closed = false;
        std::uint64_t nextRegistrationId = 1;
        std::shared_ptr<const CallbackRecord> active;

        [[nodiscard]] std::shared_ptr<const CallbackRecord> acquire() noexcept
        {
            if (!hasCallback.load(std::memory_order_acquire)) return {};
            std::lock_guard<std::mutex> lock(mutex);
            return active;
        }

        [[nodiscard]] GraphicsBrokerResult<std::uint64_t> registerRecord(CallbackRecord rec)
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (closed) return GraphicsLeaseError::Disconnected;
            if (active) return GraphicsLeaseError::CallbackAlreadySet;
            if (graphics_backend_detail::shouldForceAllocationFailure()) return GraphicsLeaseError::Allocation;
            const std::uint64_t id = nextRegistrationId++;
            std::shared_ptr<CallbackRecord> owned;
            try
            {
                rec.id = id;
                owned = std::make_shared<CallbackRecord>(std::move(rec));
            }
            catch (const std::bad_alloc&)
            {
                return GraphicsLeaseError::Allocation;
            }
            active = std::move(owned);
            hasCallback.store(true, std::memory_order_release);
            return id;
        }

        void close() noexcept
        {
            std::shared_ptr<const CallbackRecord> dropped;
            {
                std::lock_guard<std::mutex> lock(mutex);
                closed = true;
                hasCallback.store(false, std::memory_order_release);
                dropped = std::move(active);
            }
            dropped.reset();
        }
    };

    struct LeaseRecord
    {
        GraphicsLeaseId leaseId = 0;
        GraphicsAllocationId allocationId = 0;
        std::uint32_t generation = 0;
        GraphicsPeerId peerId = 0;
        GraphicsConnectionEpoch epoch = 0;
        GraphicsLeaseRole role = GraphicsLeaseRole::Writer;
        LeaseStatus status = LeaseStatus::Active;
    };

    struct PendingPinSync
    {
        GraphicsAllocationId allocationId = 0;
        std::uint64_t pinEpoch = 0;
        bool desiredPinned = false;
        bool desiredQuarantined = false;
        bool desiredRetired = false;
        GraphicsAllocationRef refToRelease;
        // A connected owner's slot came back without an Idle event: its waiting grants must be told.
        bool ownerSlotReleased = false;
    };

    struct PinSyncBatch final
    {
        static constexpr std::size_t kInlineCapacity = 16;

        std::array<PendingPinSync, kInlineCapacity> inlineItems{};
        std::unique_ptr<PendingPinSync[]> heapItems;
        std::size_t capacity = kInlineCapacity;
        std::size_t count = 0;

        [[nodiscard]] bool reserve(const std::size_t needed) noexcept
        {
            if (needed <= capacity) return true;
            if (graphics_backend_detail::shouldForceAllocationFailure()) return false;
            std::unique_ptr<PendingPinSync[]> buf(new (std::nothrow) PendingPinSync[needed]);
            if (!buf) return false;
            for (std::size_t i = 0; i < count; ++i)
            {
                buf[i] = std::move(inlineItems[i]);
            }
            heapItems = std::move(buf);
            capacity = needed;
            return true;
        }

        void push(PendingPinSync item) noexcept
        {
            PendingPinSync* dst = heapItems ? heapItems.get() : inlineItems.data();
            dst[count++] = std::move(item);
        }

        [[nodiscard]] bool empty() const noexcept { return count == 0U; }

        [[nodiscard]] PendingPinSync* data() noexcept
        {
            return heapItems ? heapItems.get() : inlineItems.data();
        }

        void clear() noexcept
        {
            PendingPinSync* dst = data();
            for (std::size_t i = 0; i < count; ++i)
            {
                dst[i].refToRelease = {};
            }
            count = 0;
        }
    };

    static void releaseLocalViewPinThunk(
        const std::weak_ptr<void>& owner,
        const std::uint64_t allocationId,
        const std::uint32_t generation) noexcept
    {
        if (const auto locked = owner.lock())
        {
            std::static_pointer_cast<Impl>(locked)->releaseLocalViewPin(allocationId, generation);
        }
    }

    explicit Impl(std::weak_ptr<graphics_backend_detail::ManagedArena> arenaRef) noexcept
        : arena(std::move(arenaRef))
        , brokerId(graphics_backend_detail::SharedArenaAccess::registerBroker(arena.lock()))
        , localViewPool(16U)
    {
    }

    ~Impl() override
    {
        while (creditCellsHead != nullptr)
        {
            ProducerCreditCell* cell = creditCellsHead;
            creditCellsHead = cell->nextOwned;
            delete cell;
        }
    }

    [[nodiscard]] static bool computeDesiredPinnedLocked(const BackingRecord& backing) noexcept
    {
        if (backing.state == GraphicsBackingState::Granted
            || backing.state == GraphicsBackingState::Published)
        {
            return true;
        }
        if (backing.state == GraphicsBackingState::Shared)
        {
            return !backing.activeReaderLeases.empty() || backing.retainedWriterLeaseId != 0U
                || backing.localViewPins > 0U;
        }
        if (backing.state == GraphicsBackingState::Retiring)
        {
            // Quarantine is enforced by the arena, which keeps the block charged and alive without a reference.
            return !backing.activeReaderLeases.empty() || backing.retainedWriterLeaseId != 0U
                || backing.localViewPins > 0U;
        }
        return false;
    }

    /**
     * Whether the published samples can have another reader. A backing that is freed after its last holder keeps them
     * until then: one of a released buffer set, or of a writer whose exit is proven. While it is quarantined, a process
     * may still write to it.
     */
    [[nodiscard]] static bool isReadableLocked(const BackingRecord& backing) noexcept
    {
        if (backing.state == GraphicsBackingState::Published || backing.state == GraphicsBackingState::Shared) return true;
        return backing.state == GraphicsBackingState::Retiring && backing.quarantineEpochs.empty()
            && computeDesiredPinnedLocked(backing);
    }

    void preparePinSyncLocked(
        BackingRecord& backing, PendingPinSync& outSync, bool& outHasSync) noexcept
    {
        outHasSync = false;
        if (backing.state == GraphicsBackingState::Idle || backing.state == GraphicsBackingState::Freed)
        {
            return;
        }

        const bool desiredPinned = computeDesiredPinnedLocked(backing);
        const bool ownerSlotReleased = !desiredPinned && quarantineUncertainMappersLocked(backing);
        const bool desiredQuarantined =
            (backing.state == GraphicsBackingState::Retiring && !backing.quarantineEpochs.empty());
        const bool desiredRetired =
            backing.state == GraphicsBackingState::Retiring
            && (backing.writerQuarantined || backing.quarantineEpochs.empty());

        const bool refMatches = desiredPinned ? static_cast<bool>(backing.blockRef) : !static_cast<bool>(backing.blockRef);
        if (desiredPinned == backing.arenaPinned
            && desiredQuarantined == backing.arenaQuarantined
            && desiredRetired == backing.arenaRetired
            && refMatches
            && !ownerSlotReleased)
        {
            return;
        }

        backing.arenaPinned = desiredPinned;
        backing.arenaQuarantined = desiredQuarantined;
        backing.arenaRetired = desiredRetired;
        const std::uint64_t nextPinEpoch = ++backing.pinEpoch;

        GraphicsAllocationRef refToRelease;
        if (!desiredPinned)
        {
            refToRelease = std::move(backing.blockRef);
        }

        outSync = PendingPinSync{
            backing.allocationId,
            nextPinEpoch,
            desiredPinned,
            desiredQuarantined,
            desiredRetired,
            std::move(refToRelease),
            ownerSlotReleased
        };
        outHasSync = true;
    }

    void preparePinSyncLocked(BackingRecord& backing, PinSyncBatch& outBatch) noexcept
    {
        PendingPinSync sync;
        bool hasSync = false;
        preparePinSyncLocked(backing, sync, hasSync);
        if (hasSync)
        {
            outBatch.push(std::move(sync));
        }
    }

    void linkLiveBackingLocked(BackingRecord* const rec) noexcept
    {
        rec->prevLive = nullptr;
        rec->nextLive = backingListHead;
        if (backingListHead != nullptr) backingListHead->prevLive = rec;
        backingListHead = rec;
    }

    void unlinkLiveBackingLocked(BackingRecord* const rec) noexcept
    {
        if (rec->prevLive != nullptr)
        {
            rec->prevLive->nextLive = rec->nextLive;
        }
        else if (backingListHead == rec)
        {
            backingListHead = rec->nextLive;
        }
        if (rec->nextLive != nullptr)
        {
            rec->nextLive->prevLive = rec->prevLive;
        }
        rec->prevLive = nullptr;
        rec->nextLive = nullptr;
    }

    void applyArenaEventLocked(
        const graphics_backend_detail::BrokerArenaEvent& ev,
        FreedBatch& freedBatch) noexcept
    {
        const auto it = backings.find(ev.allocationId);
        if (it == backings.end()) return;
        BackingRecord& backing = *it->second;
        if (ev.arenaSeq <= backing.lastArenaSeq) return;
        backing.lastArenaSeq = ev.arenaSeq;

        if (ev.kind == graphics_backend_detail::BrokerArenaEventKind::FixedReturned)
        {
            if (!backing.quarantineEpochs.empty() || backing.bufferSetId == 0U) return;
            backing.blockRef = {};
            backing.arenaPinned = false;
            backing.arenaQuarantined = false;
            backing.arenaRetired = false;
            backing.writerQuarantined = false;
            backing.regrantPending = false;
            backing.state = GraphicsBackingState::Idle;
            backing.activeWriterLeaseId = 0;
            backing.activeWriterPeerId = 0;
            backing.activeWriterEpoch = 0;
            const auto setIt = bufferSets.find(backing.bufferSetId);
            if (setIt != bufferSets.end() && !setIt->second->released)
            {
                try
                {
                    freedBatch.returnedFixedSlots.push_back(GraphicsBufferSetReturnedSlot{
                        setIt->second->peerId, setIt->second->epoch,
                        backing.bufferSetId, backing.bufferSetSlot, backing.allocationId});
                }
                catch (const std::bad_alloc&)
                {
                }
            }
        }
        else if (ev.kind == graphics_backend_detail::BrokerArenaEventKind::BecameIdle)
        {
            // A quarantine that started while this event was on its way already took the block out of the idle list.
            if (!backing.quarantineEpochs.empty()) return;
            releaseCreditAndSlotCountersLocked(backing);
            backing.blockRef = {};
            backing.arenaPinned = false;
            backing.arenaQuarantined = false;
            backing.arenaRetired = false;
            backing.writerQuarantined = false;
            backing.regrantPending = false;
            backing.state = GraphicsBackingState::Idle;
            backing.activeWriterLeaseId = 0;
            backing.activeWriterPeerId = 0;
            backing.activeWriterEpoch = 0;
            freedBatch.capacityAvailable = true;
        }
        else if (ev.kind == graphics_backend_detail::BrokerArenaEventKind::Freed)
        {
            const GraphicsBufferSetId freedSetId = backing.bufferSetId;
            releaseCreditAndSlotCountersLocked(backing);
            unlinkLiveBackingLocked(&backing);
            std::unique_ptr<BackingRecord> owned = std::move(it->second);
            backings.erase(it);
            owned->state = GraphicsBackingState::Freed;
            freedBatch.push(owned.release());
            if (freedSetId != 0U) pruneReleasedBufferSetLocked(freedSetId);
        }
    }

    void pruneReleasedBufferSetLocked(const GraphicsBufferSetId setId) noexcept
    {
        const auto setIt = bufferSets.find(setId);
        if (setIt == bufferSets.end() || !setIt->second->released) return;
        for (const GraphicsAllocationId slotAlloc : setIt->second->slots)
        {
            const auto bIt = backings.find(slotAlloc);
            if (bIt != backings.end() && bIt->second->state != GraphicsBackingState::Freed) return;
        }
        bufferSets.erase(setIt);
    }

    void applyArenaEvents(
        const graphics_backend_detail::BrokerArenaEventBatch& events,
        FreedBatch& freedBatch) noexcept
    {
        if (events.empty()) return;
        std::lock_guard<std::mutex> lock(mutex);
        if (shuttingDown) return;
        events.forEach([&](const graphics_backend_detail::BrokerArenaEvent& ev) noexcept {
            applyArenaEventLocked(ev, freedBatch);
        });
    }

    void flushCreditAdjustments(
        const std::shared_ptr<graphics_backend_detail::ManagedArena>& lockedArena,
        FreedBatch& freedBatch) noexcept
    {
        drainCreditAdjustments(lockedArena);
        flushFreedBackings(freedBatch);
        if (std::exchange(freedBatch.capacityAvailable, false))
        {
            if (auto reg = callbackSlots[static_cast<std::size_t>(CallbackSlotKind::CapacityAvailable)].acquire())
            {
                if (reg->capacityNotify)
                {
                    reg->capacityNotify(reg->context.get());
                }
            }
        }
        if (!freedBatch.returnedFixedSlots.empty())
        {
            auto returned = std::move(freedBatch.returnedFixedSlots);
            freedBatch.returnedFixedSlots.clear();
            if (auto reg = callbackSlots[static_cast<std::size_t>(CallbackSlotKind::FixedSlotReturned)].acquire())
            {
                if (reg->fixedSlotReturnedNotify)
                {
                    for (const auto& item : returned)
                    {
                        reg->fixedSlotReturnedNotify(reg->context.get(), item);
                    }
                }
            }
        }
    }

    /** Reports freed backings to the observer on the calling thread, outside every broker and arena lock. */
    void flushFreedBackings(FreedBatch& batch) noexcept
    {
        if (batch.empty()) return;
        CallbackSlot& slot = callbackSlots[static_cast<std::size_t>(CallbackSlotKind::BackingFreed)];
        const auto reg = slot.acquire();
        if (!reg || !reg->freedNotify)
        {
            while (BackingRecord* rec = batch.pop())
            {
                rec->blockRef = {};
                rec->readOnlyMap.reset();
                delete rec;
            }
            return;
        }
        while (BackingRecord* rec = batch.pop())
        {
            rec->blockRef = {};
            rec->readOnlyMap.reset();
            if (rec->installedWriterPeers.empty() && rec->installedReaderPeers.empty())
            {
                reg->freedNotify(
                    reg->context.get(),
                    GraphicsFreedBacking{rec->allocationId, 0U, 0U});
            }
            else
            {
                for (const PeerEpochKey& key : rec->installedWriterPeers)
                {
                    reg->freedNotify(
                        reg->context.get(),
                        GraphicsFreedBacking{rec->allocationId, key.peerId, key.epoch});
                }
                for (const PeerEpochKey& key : rec->installedReaderPeers)
                {
                    reg->freedNotify(
                        reg->context.get(),
                        GraphicsFreedBacking{rec->allocationId, key.peerId, key.epoch});
                }
            }
            delete rec;
        }
    }

    void drainCreditAdjustments(const std::shared_ptr<graphics_backend_detail::ManagedArena>& lockedArena) noexcept
    {
        std::lock_guard<std::mutex> creditLock(creditMutex);
        ProducerCreditCell* drainingHead = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex);
            ProducerCreditCell* cur = dirtyCreditHead;
            dirtyCreditHead = nullptr;
            while (cur != nullptr)
            {
                ProducerCreditCell* next = cur->nextDirty;
                cur->nextDirty = nullptr;
                cur->dirty = false;
                const std::ptrdiff_t d = cur->delta;
                cur->delta = 0;
                if (d != 0)
                {
                    cur->drainingDelta = d;
                    cur->nextDraining = drainingHead;
                    drainingHead = cur;
                }
                cur = next;
            }
        }
        while (drainingHead != nullptr)
        {
            ProducerCreditCell* cell = drainingHead;
            drainingHead = cell->nextDraining;
            cell->nextDraining = nullptr;
            const std::ptrdiff_t d = cell->drainingDelta;
            cell->drainingDelta = 0;
            if (lockedArena && d != 0)
            {
                graphics_backend_detail::SharedArenaAccess::brokerAdjustGrantedCredits(
                    lockedArena, cell->producerId, d);
            }
        }
    }

    void syncSinglePinOutsideLock(
        const std::shared_ptr<graphics_backend_detail::ManagedArena>& lockedArena,
        PendingPinSync& sync,
        FreedBatch& freedBatch) noexcept
    {
        if (lockedArena)
        {
            if (sync.ownerSlotReleased) freedBatch.capacityAvailable = true;
            auto res = graphics_backend_detail::SharedArenaAccess::brokerUpdatePin(
                lockedArena,
                brokerId,
                sync.allocationId,
                sync.pinEpoch,
                sync.desiredPinned,
                sync.desiredQuarantined,
                sync.desiredRetired,
                std::move(sync.refToRelease));
            if (!res.events.empty())
            {
                applyArenaEvents(res.events, freedBatch);
                res.events.clear();
            }
        }
        else
        {
            sync.refToRelease = {};
        }

        flushCreditAdjustments(lockedArena, freedBatch);
    }

    void syncSinglePinOutsideLock(
        const std::shared_ptr<graphics_backend_detail::ManagedArena>& lockedArena,
        PendingPinSync& sync) noexcept
    {
        FreedBatch freedBatch;
        syncSinglePinOutsideLock(lockedArena, sync, freedBatch);
    }

    void syncPinsOutsideLock(
        const std::shared_ptr<graphics_backend_detail::ManagedArena>& lockedArena,
        PinSyncBatch& syncs) noexcept
    {
        FreedBatch freedBatch;
        PendingPinSync* items = syncs.data();
        for (std::size_t i = 0; i < syncs.count; ++i)
        {
            PendingPinSync& sync = items[i];
            if (lockedArena)
            {
                if (sync.ownerSlotReleased) freedBatch.capacityAvailable = true;
                auto res = graphics_backend_detail::SharedArenaAccess::brokerUpdatePin(
                    lockedArena,
                    brokerId,
                    sync.allocationId,
                    sync.pinEpoch,
                    sync.desiredPinned,
                    sync.desiredQuarantined,
                    sync.desiredRetired,
                    std::move(sync.refToRelease));
                if (!res.events.empty())
                {
                    applyArenaEvents(res.events, freedBatch);
                    res.events.clear();
                }
            }
            else
            {
                sync.refToRelease = {};
            }
        }
        syncs.clear();

        flushCreditAdjustments(lockedArena, freedBatch);
    }

    void onArenaBudgetEvent(const graphics_backend_detail::BrokerBudgetEvent& event) noexcept override
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (shuttingDown || event.revision <= budgetRevision) return;
            budgetRevision = event.revision;
            // A zero target carries no bound (legacy synthetic events); a positive one bounds
            // Fixed-mode pressure reclaim. Adaptive mode always uses the live arena target.
            budgetReclaimTarget = event.reclaimTarget > 0U
                ? std::optional<std::size_t>{event.reclaimTarget} : std::nullopt;
        }
        {
            auto reg = callbackSlots[static_cast<std::size_t>(CallbackSlotKind::BudgetReclaim)].acquire();
            if (reg && reg->budgetReclaimNotify) reg->budgetReclaimNotify(reg->context.get(), event);
        }
        if (event.capacityAvailable)
        {
            auto reg = callbackSlots[static_cast<std::size_t>(CallbackSlotKind::CapacityAvailable)].acquire();
            if (reg && reg->capacityNotify) reg->capacityNotify(reg->context.get());
        }
    }

    void onArenaBackingEvent(
        const std::uint64_t allocationId,
        const graphics_backend_detail::BrokerArenaEventKind kind,
        const std::uint64_t arenaSeq) noexcept override
    {
        FreedBatch freedBatch;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (shuttingDown) return;
            applyArenaEventLocked(
                graphics_backend_detail::BrokerArenaEvent{allocationId, kind, arenaSeq},
                freedBatch);
        }
        flushCreditAdjustments(arena.lock(), freedBatch);
    }

    void releaseLocalViewPin(const GraphicsAllocationId allocationId, const std::uint32_t /*gen*/) noexcept
    {
        auto lockedArena = arena.lock();
        PendingPinSync sync;
        bool hasSync = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (shuttingDown) return;
            const auto it = backings.find(allocationId);
            if (it == backings.end()) return;
            BackingRecord& backing = *it->second;
            if (backing.localViewPins > 0U) --backing.localViewPins;
            preparePinSyncLocked(backing, sync, hasSync);
        }
        if (hasSync)
        {
            syncSinglePinOutsideLock(lockedArena, sync);
        }
    }

    [[nodiscard]] std::size_t findClassIndexLocked(
        const PeerEpochSession& session, const std::size_t bytes, const std::size_t alignment,
        const bool exact = false) const noexcept
    {
        for (std::size_t i = 0; i < session.classes.size(); ++i)
        {
            const auto& spec = session.classes[i].spec;
            const bool matches = spec.bytes == bytes && spec.alignment == alignment;
            const bool fitsActive = !exact && spec.slotCount != 0U && spec.bytes >= bytes && spec.alignment >= alignment;
            if (matches || fitsActive)
            {
                return i;
            }
        }
        return session.classes.size();
    }

    void recordCreditDeltaLocked(ProducerCreditCell* const cell, const std::ptrdiff_t delta) noexcept
    {
        if (cell == nullptr || delta == 0) return;
        cell->delta += delta;
        if (!cell->dirty)
        {
            cell->dirty = true;
            cell->nextDirty = dirtyCreditHead;
            dirtyCreditHead = cell;
        }
    }

    void releaseCreditAndSlotCountersLocked(BackingRecord& backing) noexcept
    {
        if (backing.countsAsGrantedCredit)
        {
            backing.countsAsGrantedCredit = false;
            const auto sIt = epochs.find(backing.slotOwnerEpoch);
            if (sIt != epochs.end())
            {
                for (auto& cls : sIt->second.classes)
                {
                    if (cls.spec.bytes == backing.classBytes && cls.spec.alignment == backing.classAlignment
                        && cls.heldCredits > 0U)
                    {
                        --cls.heldCredits;
                        break;
                    }
                }
            }
            recordCreditDeltaLocked(backing.creditCell, -1);
        }
        if (backing.countsAsInFlightSlot)
        {
            backing.countsAsInFlightSlot = false;
            const auto sIt = epochs.find(backing.slotOwnerEpoch);
            if (sIt != epochs.end())
            {
                for (auto& cls : sIt->second.classes)
                {
                    if (cls.spec.bytes == backing.classBytes && cls.spec.alignment == backing.classAlignment
                        && cls.inFlightSlots > 0U)
                    {
                        --cls.inFlightSlots;
                        break;
                    }
                }
            }
        }
    }

    void releaseGrantedCreditOnlyLocked(BackingRecord& backing) noexcept
    {
        if (!backing.countsAsGrantedCredit) return;
        backing.countsAsGrantedCredit = false;
        const auto sIt = epochs.find(backing.slotOwnerEpoch);
        if (sIt != epochs.end())
        {
            for (auto& cls : sIt->second.classes)
            {
                if (cls.spec.bytes == backing.classBytes && cls.spec.alignment == backing.classAlignment
                    && cls.heldCredits > 0U)
                {
                    --cls.heldCredits;
                    break;
                }
            }
        }
        recordCreditDeltaLocked(backing.creditCell, -1);
    }

    /**
     * Quarantines a backing without broker holders for every uncertainly disconnected writer that
     * still maps it: such a writer may store into it until its exit is proven, whoever owned the
     * last generation. The capacity of `quarantineEpochs` is reserved when a writer is installed
     * and when an epoch is marked uncertain. Returns true when a connected owner got its slot back.
     */
    [[nodiscard]] bool quarantineUncertainMappersLocked(BackingRecord& backing) noexcept
    {
        bool mapped = false;
        for (const PeerEpochKey& key : backing.installedWriterPeers)
        {
            const auto it = epochs.find(key.epoch);
            if (it == epochs.end() || it->second.status != EpochStatus::UncertainDisconnected) continue;
            addUniquePeerKey(backing.quarantineEpochs, key);
            mapped = true;
        }
        if (!mapped) return false;

        backing.state = GraphicsBackingState::Retiring;
        backing.writerQuarantined = true;
        const auto owner = epochs.find(backing.slotOwnerEpoch);
        const bool ownerSlotReleased = backing.countsAsInFlightSlot
            && owner != epochs.end() && owner->second.status == EpochStatus::Active;
        // The owner is done with it and may take another backing; the arena keeps the bytes charged.
        releaseCreditAndSlotCountersLocked(backing);
        return ownerSlotReleased;
    }

    /**
     * True while holders of another writer epoch's generation pin the backing. An epoch that only
     * mapped it for an earlier generation must not take it away from them; it is quarantined for
     * that epoch when the last of them releases it.
     */
    [[nodiscard]] static bool heldByOtherWriter(const BackingRecord& backing, const PeerEpochKey& key) noexcept
    {
        return computeDesiredPinnedLocked(backing)
            && (backing.slotOwnerPeerId != key.peerId || backing.slotOwnerEpoch != key.epoch);
    }

    [[nodiscard]] GraphicsAllocationId findIdleReusableBackingLocked(
        const PeerEpochSession& session,
        const GraphicsBackingClass& cls,
        const bool exact = false) const noexcept
    {
        const PeerEpochKey key{session.peerId, session.epoch};
        // Prefer an Idle backing already installed for this peer/epoch, then any Idle backing
        // of the exact class for this producer.
        for (const auto& [allocId, backingPtr] : backings)
        {
            const BackingRecord& backing = *backingPtr;
            if (backing.producerId == session.producerId
                && backing.bufferSetId == 0U
                && backing.exactGrant == exact
                && backing.classBytes == cls.bytes
                && backing.classAlignment == cls.alignment
                && backing.state == GraphicsBackingState::Idle
                && !backing.regrantPending
                && containsPeerKey(backing.installedWriterPeers, key))
            {
                return allocId;
            }
        }
        for (const auto& [allocId, backingPtr] : backings)
        {
            const BackingRecord& backing = *backingPtr;
            if (backing.producerId == session.producerId
                && backing.bufferSetId == 0U
                && backing.exactGrant == exact
                && backing.classBytes == cls.bytes
                && backing.classAlignment == cls.alignment
                && backing.state == GraphicsBackingState::Idle
                && !backing.regrantPending)
            {
                return allocId;
            }
        }
        return 0U;
    }

    [[nodiscard]] GraphicsLeaseError missingLeaseErrorLocked(const GraphicsLeaseId leaseId) const noexcept
    {
        // Lease ids are monotonic and never reused, so an erased id below nextLeaseId was already released.
        return leaseId < nextLeaseId ? GraphicsLeaseError::AlreadyReleased : GraphicsLeaseError::UnknownLease;
    }

    std::weak_ptr<graphics_backend_detail::ManagedArena> arena;
    const std::uint64_t brokerId = 0;

    mutable std::mutex mutex;
    std::mutex creditMutex;
    std::unordered_map<std::uint64_t, ProducerCreditCell*> creditCellsByProducer;
    ProducerCreditCell* creditCellsHead = nullptr;
    ProducerCreditCell* dirtyCreditHead = nullptr;
    GraphicsSharedAllocationPool localViewPool;

    bool shuttingDown = false;
    GraphicsAllocationId nextAllocationId = 1;
    GraphicsLeaseId nextLeaseId = 1;
    GraphicsConnectionEpoch nextEpoch = 1;
    GraphicsBufferSetId nextBufferSetId = 1;

    using LeaseMap = std::unordered_map<GraphicsLeaseId, LeaseRecord>;
    static constexpr std::size_t kMaxFreeLeaseNodes = 8192U;

    /**
     * Makes the next insertLeaseLocked() allocation-free: one recycled node and room in the lease map. Lease storage
     * grows here, with the leases actually granted, and never for a declared class; past the high-water mark of live
     * leases nothing is allocated. Throws std::bad_alloc before any state changes.
     */
    void reserveLeaseInsertLocked()
    {
        if (freeLeaseNodes.empty())
        {
            // Room to recycle every node in existence (the live leases plus this one) when they are released.
            const std::size_t nodes = leases.size() + 1U;
            if (freeLeaseNodes.capacity() < (std::min)(nodes, kMaxFreeLeaseNodes))
            {
                freeLeaseNodes.reserve((std::min)(
                    (std::max)({freeLeaseNodes.capacity() * 2U, nodes, std::size_t{16U}}), kMaxFreeLeaseNodes));
            }
            LeaseMap seed;
            seed.emplace(0U, LeaseRecord{});
            freeLeaseNodes.push_back(seed.extract(seed.begin()));
        }
        const std::size_t bucketsBefore = leases.bucket_count();
        leases.reserve(leases.size() + 1U);
        if (leases.bucket_count() != bucketsBefore)
        {
            (void)localViewPool.warmup((std::max)(leases.bucket_count() * 2U + 4U, std::size_t{16U}));
        }
    }

    void insertLeaseLocked(const GraphicsLeaseId leaseId, const LeaseRecord& record)
    {
        if (!freeLeaseNodes.empty())
        {
            LeaseMap::node_type node = std::move(freeLeaseNodes.back());
            freeLeaseNodes.pop_back();
            node.key() = leaseId;
            node.mapped() = record;
            leases.insert(std::move(node));
            return;
        }
        leases.emplace(leaseId, record);
    }

    void recycleLeaseNodeLocked(const LeaseMap::iterator it, LeaseMap::node_type& overflowDrop) noexcept
    {
        LeaseMap::node_type node = leases.extract(it);
        if (freeLeaseNodes.size() < freeLeaseNodes.capacity())
        {
            freeLeaseNodes.push_back(std::move(node));
        }
        else
        {
            overflowDrop = std::move(node);
        }
    }

    /**
     * Ends the producer's use of @p set: buffers without a holder are freed when @p syncs run, the others when their
     * last reader lets go. The record of an empty set is erased. @p syncs has room for every slot of the set.
     */
    void releaseBufferSetLocked(BufferSetRecord& set, PinSyncBatch& syncs, std::vector<LeaseMap::node_type>& droppedLeases)
    {
        set.released = true;

        for (const GraphicsAllocationId allocId : set.slots)
        {
            const auto bIt = backings.find(allocId);
            if (bIt == backings.end()) continue;
            BackingRecord& backing = *bIt->second;
            if (backing.state == GraphicsBackingState::Freed) continue;

            // Release any active (unpublished) or retained (published, awaiting peer Release) writer lease
            // atomically so ReleaseBufferSet leaves no orphan leases and free buffers retire immediately.
            const auto recycleLease = [&](GraphicsLeaseId& leaseSlot) {
                if (leaseSlot == 0U) return;
                const auto lIt = leases.find(leaseSlot);
                if (lIt != leases.end())
                {
                    LeaseMap::node_type overflow;
                    recycleLeaseNodeLocked(lIt, overflow);
                    if (!overflow.empty()) droppedLeases.push_back(std::move(overflow));
                }
                leaseSlot = 0U;
            };
            if (backing.activeWriterLeaseId != 0U)
            {
                recycleLease(backing.activeWriterLeaseId);
                backing.activeWriterPeerId = 0U;
                backing.activeWriterEpoch = 0U;
            }
            recycleLease(backing.retainedWriterLeaseId);

            if (backing.state == GraphicsBackingState::Idle)
            {
                // Fixed-held in arena with 0 refs: force brokerUpdatePin(retired=true) to free immediately.
                backing.state = GraphicsBackingState::Retiring;
                backing.arenaPinned = false;
                backing.arenaRetired = true;
                syncs.push(PendingPinSync{
                    allocId, ++backing.pinEpoch, false,
                    !backing.quarantineEpochs.empty(), true, {}});
            }
            else
            {
                backing.state = GraphicsBackingState::Retiring;
                preparePinSyncLocked(backing, syncs);
            }
        }
        pruneReleasedBufferSetLocked(set.setId);
    }

    std::unordered_set<GraphicsConnectionEpoch> usedEpochs;
    std::unordered_map<GraphicsConnectionEpoch, PeerEpochSession> epochs;
    std::unordered_map<GraphicsBufferSetId, std::unique_ptr<BufferSetRecord>> bufferSets;
    std::unordered_map<GraphicsAllocationId, std::unique_ptr<BackingRecord>> backings;
    BackingRecord* backingListHead = nullptr;
    LeaseMap leases;
    std::vector<LeaseMap::node_type> freeLeaseNodes;

    std::uint64_t budgetRevision = 0;
    /** Positive reclaim target from the latest budget event; bounds Fixed-mode pressure reclaim (see below). */
    std::optional<std::size_t> budgetReclaimTarget;
    std::array<CallbackSlot, 5> callbackSlots{};
};

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
void GraphicsSharedBroker::deliverBudgetEventForTesting(const graphics_backend_detail::BrokerBudgetEvent& event) noexcept
{
    m_impl->onArenaBudgetEvent(event);
}
#endif

GraphicsSharedBroker::GraphicsSharedBroker(GraphicsEngine& engine)
    : m_impl(std::make_shared<Impl>(graphics_backend_detail::SharedArenaAccess::arenaOf(engine)))
{
    graphics_backend_detail::SharedArenaAccess::observeBudget(m_impl->arena.lock(), m_impl);
}

GraphicsSharedBroker::~GraphicsSharedBroker()
{
    shutdown();
}

GraphicsBrokerResult<void> GraphicsSharedBroker::registerPeer(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const GraphicsProducer& producer,
    std::vector<GraphicsBackingClass> classes)
{
    if (peerId == 0U || epoch == 0U)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    for (const auto& cls : classes)
    {
        if (!isValidBackingClass(cls)) return GraphicsLeaseError::InvalidInput;
    }
    if (!producer.isActive()) return GraphicsLeaseError::Disconnected;

    auto producerArena = graphics_backend_detail::SharedArenaAccess::arenaOf(producer).lock();
    auto brokerArena = m_impl->arena.lock();
    if (!brokerArena || !producerArena || producerArena != brokerArena)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    const std::uint64_t producerId = graphics_backend_detail::SharedArenaAccess::producerIdOf(producer);
    if (producerId == 0U) return GraphicsLeaseError::Disconnected;

    std::sort(classes.begin(), classes.end(),
              [](const GraphicsBackingClass& a, const GraphicsBackingClass& b) {
                  if (a.bytes != b.bytes) return a.bytes < b.bytes;
                  return a.alignment < b.alignment;
              });
    for (std::size_t i = 1; i < classes.size(); ++i)
    {
        if (classes[i].bytes == classes[i - 1U].bytes
            && classes[i].alignment == classes[i - 1U].alignment)
        {
            return GraphicsLeaseError::InvalidInput;
        }
    }

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
    if (m_impl->usedEpochs.find(epoch) != m_impl->usedEpochs.end())
    {
        return GraphicsLeaseError::EpochReused;
    }

    Impl::ProducerCreditCell* creditCell = nullptr;
    const auto cellIt = m_impl->creditCellsByProducer.find(producerId);
    if (cellIt != m_impl->creditCellsByProducer.end())
    {
        creditCell = cellIt->second;
    }

    std::unique_ptr<Impl::ProducerCreditCell> newCell;
    if (creditCell == nullptr)
    {
        if (graphics_backend_detail::shouldForceAllocationFailure())
        {
            return GraphicsLeaseError::Allocation;
        }
        newCell.reset(new (std::nothrow) Impl::ProducerCreditCell{});
        if (!newCell)
        {
            return GraphicsLeaseError::Allocation;
        }
        newCell->producerId = producerId;
    }

    Impl::PeerEpochSession session;
    session.peerId = peerId;
    session.epoch = epoch;
    session.producerId = producerId;
    session.isWriter = true;
    session.status = Impl::EpochStatus::Active;
    session.creditCell = (creditCell != nullptr) ? creditCell : newCell.get();

    try
    {
        if (graphics_backend_detail::shouldForceAllocationFailure())
        {
            throw std::bad_alloc();
        }
        // Declared classes are metadata only; lease storage grows with the leases granted (insertLeaseLocked).
        session.classes.reserve(classes.size());
        for (const auto& cls : classes)
        {
            session.classes.push_back(Impl::ClassSlotState{cls, 0U, 0U});
        }
        if (newCell)
        {
            m_impl->creditCellsByProducer.reserve(m_impl->creditCellsByProducer.size() + 1U);
        }
        m_impl->usedEpochs.reserve(m_impl->usedEpochs.size() + 1U);
        m_impl->epochs.reserve(m_impl->epochs.size() + 1U);
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsLeaseError::Allocation;
    }

    if (newCell)
    {
        creditCell = newCell.release();
        creditCell->nextOwned = m_impl->creditCellsHead;
        m_impl->creditCellsHead = creditCell;
        m_impl->creditCellsByProducer.emplace(producerId, creditCell);
    }
    m_impl->usedEpochs.insert(epoch);
    m_impl->epochs.emplace(epoch, std::move(session));
    (void)m_impl->localViewPool.warmup(std::max<std::size_t>(m_impl->leases.bucket_count() * 2U + 4U, 16U));
    return {};
}

GraphicsBrokerResult<void> GraphicsSharedBroker::prepareClasses(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    std::vector<GraphicsBackingClass> classes)
{
    return applyClassTargets(peerId, epoch, std::move(classes), false);
}

GraphicsBrokerResult<void> GraphicsSharedBroker::setClassTargets(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    std::vector<GraphicsBackingClass> classes)
{
    return applyClassTargets(peerId, epoch, std::move(classes), true);
}

GraphicsBrokerResult<void> GraphicsSharedBroker::forgetClass(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t bytes,
    const std::size_t alignment)
{
    if (peerId == 0U || epoch == 0U || bytes == 0U || alignment == 0U
        || (alignment & (alignment - 1U)) != 0U)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
    const auto epIt = m_impl->epochs.find(epoch);
    if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
    Impl::PeerEpochSession& session = epIt->second;
    if (session.peerId != peerId) return GraphicsLeaseError::WrongPeer;
    if (!session.isWriter) return GraphicsLeaseError::InvalidInput;
    if (session.status != Impl::EpochStatus::Active) return GraphicsLeaseError::Disconnected;
    const std::size_t index = m_impl->findClassIndexLocked(session, bytes, alignment, true);
    if (index == session.classes.size()) return {};
    const Impl::ClassSlotState& cls = session.classes[index];
    if (cls.spec.slotCount != 0U) return GraphicsLeaseError::InvalidState;
    if (cls.heldCredits != 0U || cls.inFlightSlots != 0U) return GraphicsLeaseError::OutstandingHolders;
    for (const auto& [id, backing] : m_impl->backings)
    {
        (void)id;
        if (!backing->exactGrant && backing->bufferSetId == 0U
            && backing->slotOwnerPeerId == peerId && backing->slotOwnerEpoch == epoch
            && backing->classBytes == bytes && backing->classAlignment == alignment
            && backing->state != GraphicsBackingState::Freed)
        {
            return GraphicsLeaseError::OutstandingHolders;
        }
    }
    session.classes.erase(session.classes.begin() + static_cast<std::ptrdiff_t>(index));
    return {};
}

GraphicsBrokerResult<void> GraphicsSharedBroker::applyClassTargets(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    std::vector<GraphicsBackingClass> classes,
    const bool allowLower)
{
    if (peerId == 0U || epoch == 0U || classes.empty())
    {
        return GraphicsLeaseError::InvalidInput;
    }
    for (const auto& cls : classes)
    {
        const bool inactive = allowLower && cls.slotCount == 0U
            && cls.bytes != 0U && cls.alignment != 0U && (cls.alignment & (cls.alignment - 1U)) == 0U;
        if (!inactive && !isValidBackingClass(cls)) return GraphicsLeaseError::InvalidInput;
    }
    std::sort(classes.begin(), classes.end(),
              [](const GraphicsBackingClass& a, const GraphicsBackingClass& b) {
                  if (a.bytes != b.bytes) return a.bytes < b.bytes;
                  return a.alignment < b.alignment;
              });
    for (std::size_t i = 1; i < classes.size(); ++i)
    {
        if (classes[i].bytes == classes[i - 1U].bytes
            && classes[i].alignment == classes[i - 1U].alignment)
        {
            return GraphicsLeaseError::InvalidInput;
        }
    }

    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
    const auto epIt = m_impl->epochs.find(epoch);
    if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
    Impl::PeerEpochSession& session = epIt->second;
    if (session.peerId != peerId) return GraphicsLeaseError::WrongPeer;
    if (!session.isWriter) return GraphicsLeaseError::InvalidInput;
    if (session.status != Impl::EpochStatus::Active) return GraphicsLeaseError::Disconnected;

    // Deactivation of an existing record needs no allocation and leaves outstanding slot counters intact.
    if (classes.size() == 1U && classes.front().slotCount == 0U)
    {
        const auto& cls = classes.front();
        for (auto& existing : session.classes)
        {
            if (existing.spec.bytes == cls.bytes && existing.spec.alignment == cls.alignment)
            {
                existing.spec.slotCount = 0U;
                return {};
            }
        }
    }

    std::vector<Impl::ClassSlotState> merged;
    try
    {
        merged = session.classes;
        for (const auto& cls : classes)
        {
            const auto it = std::find_if(merged.begin(), merged.end(), [&](const Impl::ClassSlotState& existing) {
                return existing.spec.bytes == cls.bytes && existing.spec.alignment == cls.alignment;
            });
            if (it == merged.end())
            {
                merged.push_back(Impl::ClassSlotState{cls, 0U, 0U});
            }
            else if (allowLower || cls.slotCount > it->spec.slotCount)
            {
                it->spec.slotCount = cls.slotCount;
            }
        }
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsLeaseError::Allocation;
    }
    std::sort(merged.begin(), merged.end(),
              [](const Impl::ClassSlotState& a, const Impl::ClassSlotState& b) {
                  if (a.spec.bytes != b.spec.bytes) return a.spec.bytes < b.spec.bytes;
                  return a.spec.alignment < b.spec.alignment;
              });

    // Declarations are metadata only; lease storage grows with the leases granted (insertLeaseLocked).
    if (graphics_backend_detail::shouldForceAllocationFailure()) return GraphicsLeaseError::Allocation;

    session.classes = std::move(merged);
    (void)m_impl->localViewPool.warmup(std::max<std::size_t>(m_impl->leases.bucket_count() * 2U + 4U, 16U));
    return {};
}

std::size_t GraphicsSharedBroker::classBackingCount(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch,
    const std::size_t bytes, const std::size_t alignment) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::size_t count = 0U;
    for (const auto& [id, backing] : m_impl->backings)
    {
        (void)id;
        if (!backing->exactGrant && backing->bufferSetId == 0U
            && backing->slotOwnerPeerId == peerId && backing->slotOwnerEpoch == epoch
            && backing->classBytes == bytes && backing->classAlignment == alignment
            && backing->state != GraphicsBackingState::Freed)
        {
            ++count;
        }
    }
    return count;
}

bool GraphicsSharedBroker::writerClassSlotsFull(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch,
    const std::size_t bytes, const std::size_t alignment) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto epIt = m_impl->epochs.find(epoch);
    if (m_impl->shuttingDown || epIt == m_impl->epochs.end() || epIt->second.peerId != peerId
        || !epIt->second.isWriter || epIt->second.status != Impl::EpochStatus::Active)
    {
        return false;
    }
    const auto& session = epIt->second;
    const auto index = m_impl->findClassIndexLocked(session, bytes, alignment, true);
    if (index == session.classes.size()) return false;
    const auto& cls = session.classes[index];
    return cls.spec.slotCount != 0U && cls.inFlightSlots >= cls.spec.slotCount;
}

std::size_t GraphicsSharedBroker::writerClassInFlightSlots(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch,
    const std::size_t bytes, const std::size_t alignment) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto epIt = m_impl->epochs.find(epoch);
    if (m_impl->shuttingDown || epIt == m_impl->epochs.end() || epIt->second.peerId != peerId
        || !epIt->second.isWriter || epIt->second.status != Impl::EpochStatus::Active)
    {
        return 0U;
    }
    const auto& session = epIt->second;
    const auto index = m_impl->findClassIndexLocked(session, bytes, alignment, true);
    if (index == session.classes.size()) return 0U;
    return session.classes[index].inFlightSlots;
}

std::optional<GraphicsEngineStats> GraphicsSharedBroker::globalArenaStats() const
{
    auto arena = m_impl->arena.lock();
    if (!arena) return std::nullopt;
    return graphics_backend_detail::SharedArenaAccess::globalStats(arena);
}

std::optional<std::size_t> GraphicsSharedBroker::reclaimTargetBytes() const
{
    auto arena = m_impl->arena.lock();
    if (!arena) return std::nullopt;
    // Adaptive mode is authoritative live under the arena lock. Fixed mode has no sampled
    // target, so the positive target carried by the latest budget event is the bound.
    if (const auto live = graphics_backend_detail::SharedArenaAccess::reclaimTargetBytes(arena))
        return live;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return std::nullopt;
    return m_impl->budgetReclaimTarget;
}

std::size_t GraphicsSharedBroker::reclaimExcessBytes() const
{
    auto arena = m_impl->arena.lock();
    if (!arena) return 0U;
    if (const auto live = graphics_backend_detail::SharedArenaAccess::reclaimExcessBytes(arena))
        return *live;
    const auto target = reclaimTargetBytes();
    if (!target) return (std::numeric_limits<std::size_t>::max)();
    const auto charge = graphics_backend_detail::SharedArenaAccess::payloadChargeBytes(arena);
    return charge > *target ? charge - *target : 0U;
}

GraphicsClassFeasibility GraphicsSharedBroker::classFeasibility(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t bytes,
    const std::size_t alignment) const
{
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsClassFeasibility::Disconnected;
    std::uint64_t producerId = 0;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto epIt = m_impl->epochs.find(epoch);
        if (m_impl->shuttingDown || epIt == m_impl->epochs.end()
            || epIt->second.peerId != peerId || !epIt->second.isWriter
            || epIt->second.status != Impl::EpochStatus::Active)
        {
            return GraphicsClassFeasibility::Disconnected;
        }
        producerId = epIt->second.producerId;
    }

    const auto feasibility = graphics_backend_detail::SharedArenaAccess::producerClassFeasibility(
        lockedArena, producerId, bytes);
    if (feasibility == GraphicsClassFeasibility::Disconnected) return feasibility;
    return GraphicsSharedAllocation::canAllocateSize(bytes, alignment)
        ? feasibility : GraphicsClassFeasibility::Unsupported;
}

GraphicsBrokerResult<void> GraphicsSharedBroker::registerReaderPeer(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch)
{
    if (peerId == 0U || epoch == 0U) return GraphicsLeaseError::InvalidInput;

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
    if (!m_impl->arena.lock()) return GraphicsLeaseError::Disconnected;
    if (m_impl->usedEpochs.find(epoch) != m_impl->usedEpochs.end())
    {
        return GraphicsLeaseError::EpochReused;
    }

    Impl::PeerEpochSession session;
    session.peerId = peerId;
    session.epoch = epoch;
    session.isWriter = false;
    session.status = Impl::EpochStatus::Active;
    m_impl->usedEpochs.insert(epoch);
    m_impl->epochs.emplace(epoch, std::move(session));
    (void)m_impl->localViewPool.warmup(std::max<std::size_t>(m_impl->leases.bucket_count() * 2U + 4U, 16U));
    return {};
}

GraphicsBrokerResult<GraphicsWriterGrant> GraphicsSharedBroker::grantWriter(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t requestedBytes,
    const std::size_t alignment,
    const bool reuseOnly)
{
    return grantWriter(peerId, epoch, requestedBytes, alignment, reuseOnly, nullptr);
}

GraphicsBrokerResult<GraphicsWriterGrant> GraphicsSharedBroker::grantWriter(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch, const std::size_t requestedBytes,
    const std::size_t alignment, const bool reuseOnly, GraphicsResourceEvidence* const evidence)
{
    return grantWriterImpl(peerId, epoch, requestedBytes, alignment, false, reuseOnly, evidence);
}

GraphicsBrokerResult<GraphicsWriterGrant> GraphicsSharedBroker::grantWriterExact(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t bytes,
    const std::size_t alignment)
{
    return grantWriterExact(peerId, epoch, bytes, alignment, nullptr);
}

GraphicsBrokerResult<GraphicsWriterGrant> GraphicsSharedBroker::grantWriterExact(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch, const std::size_t bytes,
    const std::size_t alignment, GraphicsResourceEvidence* const evidence)
{
    return grantWriterImpl(peerId, epoch, bytes, alignment, true, false, evidence);
}

GraphicsBrokerResult<GraphicsWriterGrant> GraphicsSharedBroker::grantWriterImpl(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t requestedBytes,
    const std::size_t alignment,
    const bool exact,
    const bool reuseOnly,
    GraphicsResourceEvidence* const evidence)
{
    if (evidence) *evidence = {GraphicsResourceComponent::Broker};
    if (peerId == 0U || epoch == 0U || requestedBytes == 0U || !isPowerOfTwo(alignment))
    {
        return GraphicsLeaseError::InvalidInput;
    }

    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::uint64_t producerId = 0;
    std::size_t classBytes = 0;
    std::size_t classAlignment = 0;
    GraphicsAllocationId regrantCandidateId = 0;
    std::uint64_t regrantPinEpoch = 0;
    GraphicsAllocationId newAllocId = 0;

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
        Impl::PeerEpochSession& session = epIt->second;
        if (session.peerId != peerId) return GraphicsLeaseError::WrongPeer;
        if (!session.isWriter) return GraphicsLeaseError::InvalidInput;
        if (session.status != Impl::EpochStatus::Active) return GraphicsLeaseError::Disconnected;

        producerId = session.producerId;
        GraphicsBackingClass reuseClass{requestedBytes, alignment, 0U};
        if (exact)
        {
            // Outside every class: no slot is reserved, the budgets alone bound it.
            classBytes = requestedBytes;
            classAlignment = alignment;
        }
        else
        {
            const std::size_t classIdx = m_impl->findClassIndexLocked(session, requestedBytes, alignment);
            if (classIdx >= session.classes.size()) return GraphicsLeaseError::Capacity;
            Impl::ClassSlotState& clsState = session.classes[classIdx];
            if (clsState.inFlightSlots >= clsState.spec.slotCount)
            {
                return GraphicsLeaseError::Capacity;
            }

            // Reserve the slot before unlocking so concurrent grants cannot exceed slotCount.
            ++clsState.inFlightSlots;
            classBytes = clsState.spec.bytes;
            classAlignment = clsState.spec.alignment;
            reuseClass = clsState.spec;
        }

        regrantCandidateId = m_impl->findIdleReusableBackingLocked(session, reuseClass, exact);
        if (regrantCandidateId == 0U && reuseOnly)
        {
            if (!exact) --session.classes[m_impl->findClassIndexLocked(session, requestedBytes, alignment)].inFlightSlots;
            return GraphicsLeaseError::Capacity;
        }
        if (regrantCandidateId != 0U)
        {
            auto& candidate = *m_impl->backings.at(regrantCandidateId);
            candidate.regrantPending = true;
            regrantPinEpoch = ++candidate.pinEpoch;
        }
        newAllocId = m_impl->nextAllocationId++;
    }

    using Regrant = graphics_backend_detail::BrokerRegrantOutcome;
    auto regrant = regrantCandidateId != 0U
        ? graphics_backend_detail::SharedArenaAccess::brokerRegrantIdle(
            lockedArena, m_impl->brokerId, regrantCandidateId, regrantPinEpoch, evidence)
        : graphics_backend_detail::BrokerRegrantResult{Regrant::CandidateUnavailable};

    const bool usedRegrant = regrant.outcome == Regrant::Granted;
#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
    if (usedRegrant && tRegrantGap) std::exchange(tRegrantGap, nullptr)(tRegrantGapContext);
#endif
    using CreateFailure = Ipc::SharedRegion::CreateFailure;
    auto commitmentFailure = CreateFailure::Platform;
    GraphicsResult<graphics_backend_detail::BrokerAllocateResult> allocRes(GraphicsFrameError::Allocation);
    switch (regrant.outcome)
    {
    case Regrant::Granted:
        allocRes = std::move(regrant.grant);
        break;
    case Regrant::CommitmentDenied:
        allocRes = GraphicsFrameError::Capacity;
        break;
    case Regrant::Disconnected:
        allocRes = GraphicsFrameError::Disconnected;
        break;
    case Regrant::CandidateUnavailable:
        if (reuseOnly)
        {
            // The candidate was lost before it was pinned; a reuse-only grant never falls back to a new backing.
            allocRes = GraphicsFrameError::Capacity;
            break;
        }
        allocRes = graphics_backend_detail::SharedArenaAccess::brokerAllocateShared(
            lockedArena, m_impl->brokerId, producerId, classBytes, classAlignment,
            newAllocId, 1U, m_impl, &commitmentFailure, evidence);
        break;
    }

    GraphicsWriterGrant grant;
    GraphicsLeaseError failError = GraphicsLeaseError::None;
    Impl::PendingPinSync cleanupSync;
    bool hasCleanupSync = false;
    bool regrantLost = false;
    Impl::FreedBatch freedBatch;

    // Apply events and commit under one lock acquisition; keep allocRes outside so refs/events drop unlocked.
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (allocRes)
        {
            allocRes.value().events.forEach([&](const graphics_backend_detail::BrokerArenaEvent& ev) noexcept {
                m_impl->applyArenaEventLocked(ev, freedBatch);
            });
        }
        if (regrantCandidateId != 0U)
        {
            const auto rIt = m_impl->backings.find(regrantCandidateId);
            if (rIt != m_impl->backings.end())
            {
                rIt->second->regrantPending = false;
            }
        }

        const auto epIt = m_impl->epochs.find(epoch);
        const bool sessionActive = !m_impl->shuttingDown
            && epIt != m_impl->epochs.end()
            && epIt->second.peerId == peerId
            && epIt->second.isWriter
            && epIt->second.status == Impl::EpochStatus::Active;

        auto rollbackUnusedAllocationLocked = [&](const GraphicsLeaseError reason) {
            if (!exact && epIt != m_impl->epochs.end())
            {
                const std::size_t idx = m_impl->findClassIndexLocked(epIt->second, classBytes, classAlignment, true);
                if (idx < epIt->second.classes.size() && epIt->second.classes[idx].inFlightSlots > 0U)
                {
                    --epIt->second.classes[idx].inFlightSlots;
                }
            }

            if (allocRes)
            {
                if (usedRegrant)
                {
                    const auto rIt = m_impl->backings.find(regrantCandidateId);
                    if (rIt != m_impl->backings.end())
                    {
                        Impl::BackingRecord& candidate = *rIt->second;
                        if (allocRes.value().arenaSeq > candidate.lastArenaSeq)
                        {
                            candidate.lastArenaSeq = allocRes.value().arenaSeq;
                        }
                        if (candidate.state == GraphicsBackingState::Idle)
                        {
                            // The record never left Idle, so only the arena must take its pin back.
                            cleanupSync = Impl::PendingPinSync{
                                regrantCandidateId,
                                ++candidate.pinEpoch,
                                false,
                                false,
                                false,
                                std::move(allocRes.value().allocationRef)
                            };
                            hasCleanupSync = true;
                        }
                        else
                        {
                            candidate.blockRef = std::move(allocRes.value().allocationRef);
                            candidate.arenaPinned = true;
                            m_impl->preparePinSyncLocked(candidate, cleanupSync, hasCleanupSync);
                        }
                    }
                    else
                    {
                        cleanupSync = Impl::PendingPinSync{
                            regrantCandidateId,
                            regrantPinEpoch + 1U,
                            false,
                            false,
                            true,
                            std::move(allocRes.value().allocationRef)
                        };
                        hasCleanupSync = true;
                    }
                }
                else
                {
                    cleanupSync = Impl::PendingPinSync{
                        newAllocId,
                        2U,
                        false,
                        false,
                        true,
                        std::move(allocRes.value().allocationRef)
                    };
                    hasCleanupSync = true;
                }
                failError = reason;
            }
            else
            {
                failError = commitmentFailure == CreateFailure::BackingStoreCapacity
                    ? GraphicsLeaseError::BackingStoreCapacity : mapArenaError(allocRes.error());
            }
        };

        if (usedRegrant)
        {
            // A writer that still mapped the Idle backing may have disconnected while the lock was free.
            const auto rIt = m_impl->backings.find(regrantCandidateId);
            regrantLost = rIt == m_impl->backings.end() || rIt->second->state != GraphicsBackingState::Idle;
        }
        const bool classInactive = sessionActive && !exact
            && epIt->second.classes[m_impl->findClassIndexLocked(
                epIt->second, classBytes, classAlignment, true)].spec.slotCount == 0U;
        if (!allocRes || !sessionActive || classInactive || regrantLost)
        {
            regrantLost = regrantLost && sessionActive && !classInactive;
            rollbackUnusedAllocationLocked(classInactive || regrantLost
                ? GraphicsLeaseError::Capacity : GraphicsLeaseError::Disconnected);
        }
        else
        {
            auto& allocVal = allocRes.value();
            const auto* shared = static_cast<const GraphicsSharedAllocation*>(allocVal.allocationRef.get());
            Impl::ClassSlotState* clsStatePtr = nullptr;
            if (!exact)
            {
                const std::size_t idx = m_impl->findClassIndexLocked(epIt->second, classBytes, classAlignment, true);
                clsStatePtr = &epIt->second.classes[idx];
            }

            if (usedRegrant)
            {
                Impl::BackingRecord& backing = *m_impl->backings.at(regrantCandidateId);
                const PeerEpochKey key{peerId, epoch};
                const bool alreadyInstalled = containsPeerKey(backing.installedWriterPeers, key);
                try
                {
                    if (!alreadyInstalled)
                    {
                        const std::size_t writers = backing.installedWriterPeers.size() + 1U;
                        backing.installedWriterPeers.reserve(writers);
                        // Every writer that maps it, and one reader.
                        backing.quarantineEpochs.reserve(writers + 1U);
                    }
                    m_impl->reserveLeaseInsertLocked();
                }
                catch (const std::bad_alloc&)
                {
                    rollbackUnusedAllocationLocked(GraphicsLeaseError::Allocation);
                }

                if (failError == GraphicsLeaseError::None)
                {
                    const GraphicsLeaseId leaseId = m_impl->nextLeaseId++;
                    backing.creditCell = epIt->second.creditCell;
                    if (clsStatePtr != nullptr)
                    {
                        ++clsStatePtr->heldCredits;
                        m_impl->recordCreditDeltaLocked(backing.creditCell, 1);
                    }
                    if (!alreadyInstalled) addUniquePeerKey(backing.installedWriterPeers, key);

                    backing.state = GraphicsBackingState::Granted;
                    backing.blockRef = std::move(allocVal.allocationRef);
                    backing.generation = shared->generation();
                    backing.lastArenaSeq = allocVal.arenaSeq;
                    backing.arenaPinned = true;
                    backing.arenaQuarantined = false;
                    backing.arenaRetired = false;
                    backing.writerQuarantined = false;
                    backing.countsAsInFlightSlot = !exact;
                    backing.countsAsGrantedCredit = !exact;
                    backing.exactGrant = exact;
                    backing.slotOwnerPeerId = peerId;
                    backing.slotOwnerEpoch = epoch;
                    backing.activeWriterLeaseId = leaseId;
                    backing.activeWriterPeerId = peerId;
                    backing.activeWriterEpoch = epoch;

                    m_impl->insertLeaseLocked(leaseId, Impl::LeaseRecord{
                        leaseId, backing.allocationId, backing.generation, peerId, epoch,
                        GraphicsLeaseRole::Writer, Impl::LeaseStatus::Active});

                    grant.allocationId = backing.allocationId;
                    grant.leaseId = leaseId;
                    grant.generation = backing.generation;
                    grant.peerId = peerId;
                    grant.epoch = epoch;
                    grant.classBytes = backing.classBytes;
                    grant.alignment = backing.classAlignment;
                    grant.mappedBytes = backing.mappedBytes;
                    grant.payloadOffset = backing.payloadOffset;
                    grant.needsInstall = !alreadyInstalled;
                }
            }
            else
            {
                std::unique_ptr<Impl::BackingRecord> record(new (std::nothrow) Impl::BackingRecord{});
                bool reserved = false;
                if (record && !graphics_backend_detail::shouldForceAllocationFailure())
                {
                    try
                    {
                        record->installedWriterPeers.reserve(1U);
                        record->quarantineEpochs.reserve(2U);
                        m_impl->reserveLeaseInsertLocked();
                        m_impl->backings.reserve(m_impl->backings.size() + 1U);
                        reserved = true;
                    }
                    catch (const std::bad_alloc&)
                    {
                        reserved = false;
                    }
                }
                if (!reserved)
                {
                    rollbackUnusedAllocationLocked(GraphicsLeaseError::Allocation);
                }
                else
                {
                    const GraphicsLeaseId leaseId = m_impl->nextLeaseId++;
                    record->creditCell = epIt->second.creditCell;
                    if (clsStatePtr != nullptr)
                    {
                        ++clsStatePtr->heldCredits;
                        m_impl->recordCreditDeltaLocked(record->creditCell, 1);
                    }

                    record->allocationId = newAllocId;
                    record->producerId = producerId;
                    record->classBytes = classBytes;
                    record->classAlignment = classAlignment;
                    record->mappedBytes = shared->mappedBytes();
                    record->payloadOffset = shared->payloadOffset();
                    record->payloadAlignment = shared->payloadAlignment();
                    record->generation = shared->generation();
                    record->blockRef = std::move(allocVal.allocationRef);
                    record->state = GraphicsBackingState::Granted;
                    record->lastArenaSeq = allocVal.arenaSeq;
                    record->pinEpoch = 1U;
                    record->arenaPinned = true;
                    record->countsAsInFlightSlot = !exact;
                    record->countsAsGrantedCredit = !exact;
                    record->exactGrant = exact;
                    record->slotOwnerPeerId = peerId;
                    record->slotOwnerEpoch = epoch;
                    record->activeWriterLeaseId = leaseId;
                    record->activeWriterPeerId = peerId;
                    record->activeWriterEpoch = epoch;
                    record->installedWriterPeers.push_back(PeerEpochKey{peerId, epoch});

                    m_impl->insertLeaseLocked(leaseId, Impl::LeaseRecord{
                        leaseId, newAllocId, record->generation, peerId, epoch,
                        GraphicsLeaseRole::Writer, Impl::LeaseStatus::Active});

                    grant.allocationId = newAllocId;
                    grant.leaseId = leaseId;
                    grant.generation = record->generation;
                    grant.peerId = peerId;
                    grant.epoch = epoch;
                    grant.classBytes = record->classBytes;
                    grant.alignment = record->classAlignment;
                    grant.mappedBytes = record->mappedBytes;
                    grant.payloadOffset = record->payloadOffset;
                    grant.needsInstall = true;
                    grant.newBacking = true;

                    m_impl->linkLiveBackingLocked(record.get());
                    m_impl->backings.emplace(newAllocId, std::move(record));
                }
            }
        }
    }

    // A reuse-only grant that found no Idle backing says nothing about the budget, so it never asks others to reclaim.
    const bool budgetFullCapacity = !allocRes && failError == GraphicsLeaseError::Capacity
        && regrant.outcome != Regrant::CommitmentDenied && !reuseOnly;
    if (allocRes)
    {
        allocRes.value().events.clear();
    }

    if (hasCleanupSync)
    {
        m_impl->syncSinglePinOutsideLock(lockedArena, cleanupSync, freedBatch);
    }
    else
    {
        m_impl->flushCreditAdjustments(lockedArena, freedBatch);
    }

    if (regrantLost && !reuseOnly)
    {
        // The lost candidate can no longer be chosen, so every retry has one candidate less.
        return grantWriterImpl(peerId, epoch, requestedBytes, alignment, exact, reuseOnly, evidence);
    }

    if (budgetFullCapacity)
    {
        auto& slot = m_impl->callbackSlots[static_cast<std::size_t>(Impl::CallbackSlotKind::ReclaimNeeded)];
        if (auto reg = slot.acquire())
        {
            if (reg->reclaimNotify)
            {
                reg->reclaimNotify(
                    reg->context.get(),
                    GraphicsReclaimRequest{peerId, epoch, classBytes, classAlignment});
            }
        }
    }

    if (failError != GraphicsLeaseError::None)
    {
        if (evidence && allocRes && failError == GraphicsLeaseError::Allocation)
            *evidence = {GraphicsResourceComponent::Broker, GraphicsResourceCause::InternalFailure};
        return failError;
    }
    return grant;
}

GraphicsBrokerResult<GraphicsWritableView> GraphicsSharedBroker::writableView(
    const GraphicsLeaseId writerLeaseId,
    const std::uint32_t expectedGeneration,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch)
{
    if (writerLeaseId == 0U || expectedGeneration == 0U || peerId == 0U || epoch == 0U)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    if (writeStageFailureInjected(1)) return GraphicsLeaseError::Allocation;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

    const auto lIt = m_impl->leases.find(writerLeaseId);
    if (lIt == m_impl->leases.end()) return m_impl->missingLeaseErrorLocked(writerLeaseId);
    const Impl::LeaseRecord& lease = lIt->second;
    if (lease.role != GraphicsLeaseRole::Writer) return GraphicsLeaseError::InvalidInput;
    if (lease.status == Impl::LeaseStatus::Retained)
    {
        return GraphicsLeaseError::AlreadyReleased;
    }
    if (lease.status == Impl::LeaseStatus::Quarantined) return GraphicsLeaseError::WrongEpoch;
    if (lease.status != Impl::LeaseStatus::Active) return GraphicsLeaseError::InvalidState;
    if (lease.generation != expectedGeneration) return GraphicsLeaseError::StaleGeneration;
    if (lease.peerId != peerId) return GraphicsLeaseError::WrongPeer;
    if (lease.epoch != epoch) return GraphicsLeaseError::WrongEpoch;

    const auto epIt = m_impl->epochs.find(epoch);
    if (epIt == m_impl->epochs.end() || epIt->second.status != Impl::EpochStatus::Active)
    {
        return GraphicsLeaseError::WrongEpoch;
    }

    const auto bIt = m_impl->backings.find(lease.allocationId);
    if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    const Impl::BackingRecord& backing = *bIt->second;
    if (backing.state != GraphicsBackingState::Granted
        || backing.activeWriterLeaseId != writerLeaseId
        || !backing.blockRef)
    {
        return GraphicsLeaseError::InvalidState;
    }
    if (backing.generation != expectedGeneration
        || backing.blockRef->state() != GraphicsAllocationState::Writable)
    {
        return GraphicsLeaseError::StaleGeneration;
    }

    GraphicsAllocationRef ref = backing.blockRef;
    auto* writablePtr = const_cast<std::byte*>(ref->base());
    const std::size_t cap = ref->capacity();
    return GraphicsWritableView{std::move(ref), writablePtr, cap};
}

GraphicsBrokerResult<void> GraphicsSharedBroker::publish(
    const GraphicsLeaseId writerLeaseId,
    const std::uint32_t generation,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch)
{
    if (writerLeaseId == 0U || generation == 0U || peerId == 0U || epoch == 0U)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    if (writeStageFailureInjected(2)) return GraphicsLeaseError::Allocation;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    GraphicsAllocationRef blockRef;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto lIt = m_impl->leases.find(writerLeaseId);
        if (lIt == m_impl->leases.end()) return m_impl->missingLeaseErrorLocked(writerLeaseId);
        const Impl::LeaseRecord& lease = lIt->second;
        if (lease.role != GraphicsLeaseRole::Writer) return GraphicsLeaseError::InvalidInput;
        if (lease.status == Impl::LeaseStatus::Retained)
        {
            return GraphicsLeaseError::AlreadyReleased;
        }
        if (lease.status == Impl::LeaseStatus::Quarantined) return GraphicsLeaseError::WrongEpoch;
        if (lease.generation != generation) return GraphicsLeaseError::StaleGeneration;
        if (lease.peerId != peerId) return GraphicsLeaseError::WrongPeer;
        if (lease.epoch != epoch) return GraphicsLeaseError::WrongEpoch;

        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end() || epIt->second.status != Impl::EpochStatus::Active)
        {
            return GraphicsLeaseError::WrongEpoch;
        }

        const auto bIt = m_impl->backings.find(lease.allocationId);
        if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
        const Impl::BackingRecord& backing = *bIt->second;
        if (backing.state != GraphicsBackingState::Granted || !backing.blockRef
            || backing.activeWriterLeaseId != writerLeaseId)
        {
            return GraphicsLeaseError::InvalidState;
        }
        if (backing.generation != generation) return GraphicsLeaseError::StaleGeneration;

        blockRef = backing.blockRef;
    }

    // Seal publication and notify ManagedArena outside Impl::mutex.
    auto* shared = static_cast<GraphicsSharedAllocation*>(
        const_cast<GraphicsAllocation*>(blockRef.get()));
    if (shared->state() == GraphicsAllocationState::Writable)
    {
        shared->publishFromBroker();
    }
    const bool sealedOk = shared->state() == GraphicsAllocationState::Published
        && shared->loadPublishedGeneration() == generation;
    blockRef = {};

    Impl::PendingPinSync sync;
    bool hasSync = false;
    GraphicsLeaseError failError = GraphicsLeaseError::None;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown)
        {
            failError = GraphicsLeaseError::Disconnected;
        }
        else
        {
            const auto lIt = m_impl->leases.find(writerLeaseId);
            if (lIt == m_impl->leases.end())
            {
                failError = m_impl->missingLeaseErrorLocked(writerLeaseId);
            }
            else if (lIt->second.status == Impl::LeaseStatus::Quarantined)
            {
                failError = GraphicsLeaseError::WrongEpoch;
            }
            else if (lIt->second.status != Impl::LeaseStatus::Active)
            {
                failError = GraphicsLeaseError::AlreadyReleased;
            }
            else
            {
                const auto epIt = m_impl->epochs.find(epoch);
                const auto bIt = m_impl->backings.find(lIt->second.allocationId);
                if (epIt == m_impl->epochs.end() || epIt->second.status != Impl::EpochStatus::Active)
                {
                    failError = GraphicsLeaseError::WrongEpoch;
                }
                else if (bIt == m_impl->backings.end())
                {
                    failError = GraphicsLeaseError::UnknownBacking;
                }
                else
                {
                    Impl::BackingRecord& backing = *bIt->second;
                    if (backing.state != GraphicsBackingState::Granted
                        || backing.activeWriterLeaseId != writerLeaseId
                        || !sealedOk)
                    {
                        failError = GraphicsLeaseError::InvalidState;
                    }
                    else
                    {
                        lIt->second.status = Impl::LeaseStatus::Retained;
                        backing.retainedWriterLeaseId = writerLeaseId;
                        backing.state = GraphicsBackingState::Published;
                        backing.activeWriterLeaseId = 0;
                        backing.activeWriterPeerId = 0;
                        backing.activeWriterEpoch = 0;
                        m_impl->releaseGrantedCreditOnlyLocked(backing);
                        m_impl->preparePinSyncLocked(backing, sync, hasSync);
                    }
                }
            }
        }
    }

    if (hasSync)
    {
        m_impl->syncSinglePinOutsideLock(lockedArena, sync);
    }
    else
    {
        m_impl->drainCreditAdjustments(lockedArena);
    }
    if (failError != GraphicsLeaseError::None) return failError;
    return {};
}

GraphicsBrokerResult<Ipc::RegionDescriptor> GraphicsSharedBroker::exportWritableDescriptor(
    const GraphicsLeaseId writerLeaseId,
    const std::uint32_t expectedGeneration,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch)
{
    if (writerLeaseId == 0U || expectedGeneration == 0U || peerId == 0U || epoch == 0U)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    GraphicsAllocationRef blockRef;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto lIt = m_impl->leases.find(writerLeaseId);
        if (lIt == m_impl->leases.end()) return m_impl->missingLeaseErrorLocked(writerLeaseId);
        const Impl::LeaseRecord& lease = lIt->second;
        if (lease.role != GraphicsLeaseRole::Writer) return GraphicsLeaseError::InvalidInput;
        if (lease.status == Impl::LeaseStatus::Retained)
        {
            return GraphicsLeaseError::AlreadyReleased;
        }
        if (lease.status == Impl::LeaseStatus::Quarantined) return GraphicsLeaseError::WrongEpoch;
        if (lease.status != Impl::LeaseStatus::Active) return GraphicsLeaseError::InvalidState;
        if (lease.generation != expectedGeneration) return GraphicsLeaseError::StaleGeneration;
        if (lease.peerId != peerId) return GraphicsLeaseError::WrongPeer;
        if (lease.epoch != epoch) return GraphicsLeaseError::WrongEpoch;

        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end() || epIt->second.status != Impl::EpochStatus::Active)
        {
            return GraphicsLeaseError::WrongEpoch;
        }
        const auto bIt = m_impl->backings.find(lease.allocationId);
        if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
        const Impl::BackingRecord& backing = *bIt->second;
        if (backing.state != GraphicsBackingState::Granted || backing.activeWriterLeaseId != writerLeaseId
            || !backing.blockRef)
        {
            return GraphicsLeaseError::InvalidState;
        }
        if (backing.generation != expectedGeneration
            || backing.blockRef->state() != GraphicsAllocationState::Writable)
        {
            return GraphicsLeaseError::StaleGeneration;
        }
        blockRef = backing.blockRef;
    }

    const auto* shared = static_cast<const GraphicsSharedAllocation*>(blockRef.get());
    auto descriptor = shared->exportWritableDescriptor();
    if (!descriptor.valid()) return GraphicsLeaseError::Allocation;
    return descriptor;
}

GraphicsBrokerResult<Ipc::RegionDescriptor> GraphicsSharedBroker::exportReadOnlyDescriptor(
    const GraphicsAllocationId allocationId, const std::uint32_t expectedGeneration) const
{
    if (allocationId == 0U || expectedGeneration == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    GraphicsAllocationRef blockRef;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto it = m_impl->backings.find(allocationId);
        if (it == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
        const Impl::BackingRecord& backing = *it->second;
        if (!Impl::isReadableLocked(backing))
        {
            return GraphicsLeaseError::InvalidState;
        }
        if (backing.generation != expectedGeneration)
        {
            return GraphicsLeaseError::StaleGeneration;
        }
        blockRef = backing.blockRef;
    }

    if (blockRef)
    {
        const auto* shared = static_cast<const GraphicsSharedAllocation*>(blockRef.get());
        if (shared->loadPublishedGeneration() != expectedGeneration)
        {
            return GraphicsLeaseError::StaleGeneration;
        }
        auto desc = shared->exportReadOnlyDescriptor();
        if (!desc.valid()) return GraphicsLeaseError::Allocation;
        return desc;
    }

    auto arenaDesc = graphics_backend_detail::SharedArenaAccess::brokerExportReadOnlyDescriptor(
        lockedArena, m_impl->brokerId, allocationId, expectedGeneration);
    if (!arenaDesc) return mapArenaError(arenaDesc.error());
    return std::move(arenaDesc).value();
}

GraphicsBrokerResult<GraphicsReaderLease> GraphicsSharedBroker::share(
    const GraphicsAllocationId allocationId,
    const std::uint32_t expectedGeneration,
    const GraphicsPeerId readerPeerId,
    const GraphicsConnectionEpoch readerEpoch)
{
    if (allocationId == 0U || expectedGeneration == 0U || readerPeerId == 0U || readerEpoch == 0U)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    auto commitShareLocked = [&](Impl::BackingRecord& backing) -> GraphicsBrokerResult<GraphicsReaderLease> {
        const auto* shared = static_cast<const GraphicsSharedAllocation*>(backing.blockRef.get());
        if (shared == nullptr || shared->state() != GraphicsAllocationState::Published
            || shared->loadPublishedGeneration() != expectedGeneration)
        {
            return GraphicsLeaseError::StaleGeneration;
        }

        const PeerEpochKey readerKey{readerPeerId, readerEpoch};
        const bool alreadyInstalled = containsPeerKey(backing.installedReaderPeers, readerKey);
        if (!alreadyInstalled) addUniquePeerKey(backing.installedReaderPeers, readerKey);

        const GraphicsLeaseId leaseId = m_impl->nextLeaseId++;
        // One that is freed after its last holder stays that way.
        if (backing.state == GraphicsBackingState::Published) backing.state = GraphicsBackingState::Shared;
        backing.activeReaderLeases.push_back(leaseId);

        m_impl->insertLeaseLocked(leaseId, Impl::LeaseRecord{
            leaseId, allocationId, expectedGeneration, readerPeerId, readerEpoch,
            GraphicsLeaseRole::Reader, Impl::LeaseStatus::Active});

        GraphicsReaderLease out;
        out.leaseId = leaseId;
        out.allocationId = allocationId;
        out.generation = expectedGeneration;
        out.peerId = readerPeerId;
        out.epoch = readerEpoch;
        out.mappedBytes = backing.mappedBytes;
        out.payloadOffset = backing.payloadOffset;
        out.payloadCapacity = backing.classBytes;
        out.alignment = backing.payloadAlignment;
        out.needsInstall = !alreadyInstalled;
        return out;
    };

    std::uint64_t rePinEpoch = 0;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        auto epIt = m_impl->epochs.find(readerEpoch);
        if (epIt != m_impl->epochs.end())
        {
            if (epIt->second.peerId != readerPeerId) return GraphicsLeaseError::WrongPeer;
            if (epIt->second.status != Impl::EpochStatus::Active) return GraphicsLeaseError::WrongEpoch;
        }
        else
        {
            if (m_impl->usedEpochs.find(readerEpoch) != m_impl->usedEpochs.end())
            {
                return GraphicsLeaseError::EpochReused;
            }
            Impl::PeerEpochSession readerSession;
            readerSession.peerId = readerPeerId;
            readerSession.epoch = readerEpoch;
            readerSession.isWriter = false;
            readerSession.status = Impl::EpochStatus::Active;
            m_impl->usedEpochs.insert(readerEpoch);
            m_impl->epochs.emplace(readerEpoch, std::move(readerSession));
        }

        const auto bIt = m_impl->backings.find(allocationId);
        if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
        Impl::BackingRecord& backing = *bIt->second;
        if (!Impl::isReadableLocked(backing))
        {
            return GraphicsLeaseError::InvalidState;
        }
        if (backing.generation != expectedGeneration)
        {
            return GraphicsLeaseError::StaleGeneration;
        }
        if (backing.blockRef)
        {
            return commitShareLocked(backing);
        }
        rePinEpoch = ++backing.pinEpoch;
    }

    // Re-pin path: backing was unpinned Shared with local refs active.
    auto retainRes = graphics_backend_detail::SharedArenaAccess::brokerPinAndRetain(
        lockedArena, m_impl->brokerId, allocationId, expectedGeneration, rePinEpoch);
    if (!retainRes.retained)
    {
        return m_impl->shuttingDown ? GraphicsLeaseError::Disconnected : GraphicsLeaseError::InvalidState;
    }

    GraphicsBrokerResult<GraphicsReaderLease> result(GraphicsLeaseError::InvalidState);
    GraphicsAllocationRef extraRef;
    Impl::PendingPinSync cleanupSync;
    bool hasCleanupSync = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown)
        {
            extraRef = std::move(retainRes.allocationRef);
            result = GraphicsLeaseError::Disconnected;
        }
        else
        {
            const auto epIt = m_impl->epochs.find(readerEpoch);
            const auto bIt = m_impl->backings.find(allocationId);
            if (epIt == m_impl->epochs.end() || epIt->second.peerId != readerPeerId
                || epIt->second.status != Impl::EpochStatus::Active)
            {
                extraRef = std::move(retainRes.allocationRef);
                result = GraphicsLeaseError::WrongEpoch;
            }
            else if (bIt == m_impl->backings.end())
            {
                extraRef = std::move(retainRes.allocationRef);
                result = GraphicsLeaseError::UnknownBacking;
            }
            else
            {
                Impl::BackingRecord& backing = *bIt->second;
                if (retainRes.arenaSeq > backing.lastArenaSeq)
                {
                    backing.lastArenaSeq = retainRes.arenaSeq;
                }
                if (!backing.blockRef)
                {
                    backing.blockRef = std::move(retainRes.allocationRef);
                    backing.arenaPinned = true;
                }
                else
                {
                    extraRef = std::move(retainRes.allocationRef);
                }

                if (!Impl::isReadableLocked(backing))
                {
                    result = GraphicsLeaseError::InvalidState;
                    m_impl->preparePinSyncLocked(backing, cleanupSync, hasCleanupSync);
                }
                else if (backing.generation != expectedGeneration)
                {
                    result = GraphicsLeaseError::StaleGeneration;
                    m_impl->preparePinSyncLocked(backing, cleanupSync, hasCleanupSync);
                }
                else
                {
                    result = commitShareLocked(backing);
                    if (!result)
                    {
                        m_impl->preparePinSyncLocked(backing, cleanupSync, hasCleanupSync);
                    }
                }
            }
        }
    }

    extraRef = {};
    if (hasCleanupSync)
    {
        m_impl->syncSinglePinOutsideLock(lockedArena, cleanupSync);
    }
    return result;
}

GraphicsBrokerResult<GraphicsAllocationRef> GraphicsSharedBroker::createLocalReaderView(
    const GraphicsAllocationId allocationId, const std::uint32_t expectedGeneration)
{
    if (allocationId == 0U || expectedGeneration == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::shared_ptr<Ipc::SharedRegion> readOnlyMap;
    std::size_t mappedBytes = 0;
    std::size_t payloadOffset = 0;
    std::size_t payloadCapacity = 0;
    std::size_t alignment = 0;
    bool isFixedBuffer = false;

    auto commitViewLocked = [&](Impl::BackingRecord& backing) -> GraphicsBrokerResult<void> {
        const auto* shared = static_cast<const GraphicsSharedAllocation*>(backing.blockRef.get());
        if (shared == nullptr || shared->state() != GraphicsAllocationState::Published
            || shared->loadPublishedGeneration() != expectedGeneration)
        {
            return GraphicsLeaseError::StaleGeneration;
        }
        if (!backing.readOnlyMap)
        {
            // One read-only mapping per backing serves every later view; a view is a new allocation object only.
            const auto* region = shared->sharedRegion();
            backing.readOnlyMap = region ? region->mapReadOnly(nullptr) : nullptr;
            if (!backing.readOnlyMap) return GraphicsLeaseError::Allocation;
        }
        if (graphics_backend_detail::shouldForceAllocationFailure())
        {
            return GraphicsLeaseError::Allocation;
        }
        readOnlyMap = backing.readOnlyMap;
        mappedBytes = backing.mappedBytes;
        payloadOffset = backing.payloadOffset;
        payloadCapacity = backing.classBytes;
        alignment = backing.payloadAlignment;
        isFixedBuffer = (backing.bufferSetId != 0U);

        ++backing.localViewPins;
        if (backing.state == GraphicsBackingState::Published)
        {
            backing.state = GraphicsBackingState::Shared;
        }
        return {};
    };

    std::uint64_t rePinEpoch = 0;
    bool prepared = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto bIt = m_impl->backings.find(allocationId);
        if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
        Impl::BackingRecord& backing = *bIt->second;
        if (!Impl::isReadableLocked(backing))
        {
            return GraphicsLeaseError::InvalidState;
        }
        if (backing.generation != expectedGeneration)
        {
            return GraphicsLeaseError::StaleGeneration;
        }
        if (backing.blockRef)
        {
            auto res = commitViewLocked(backing);
            if (!res) return res.error();
            prepared = true;
        }
        else
        {
            rePinEpoch = ++backing.pinEpoch;
        }
    }

    if (!prepared)
    {
        auto retainRes = graphics_backend_detail::SharedArenaAccess::brokerPinAndRetain(
            lockedArena, m_impl->brokerId, allocationId, expectedGeneration, rePinEpoch);
        if (!retainRes.retained)
        {
            return m_impl->shuttingDown ? GraphicsLeaseError::Disconnected : GraphicsLeaseError::InvalidState;
        }

        GraphicsLeaseError failError = GraphicsLeaseError::None;
        GraphicsAllocationRef extraRef;
        Impl::PendingPinSync cleanupSync;
        bool hasCleanupSync = false;
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            if (m_impl->shuttingDown)
            {
                extraRef = std::move(retainRes.allocationRef);
                failError = GraphicsLeaseError::Disconnected;
            }
            else
            {
                const auto bIt = m_impl->backings.find(allocationId);
                if (bIt == m_impl->backings.end())
                {
                    extraRef = std::move(retainRes.allocationRef);
                    failError = GraphicsLeaseError::UnknownBacking;
                }
                else
                {
                    Impl::BackingRecord& backing = *bIt->second;
                    if (retainRes.arenaSeq > backing.lastArenaSeq)
                    {
                        backing.lastArenaSeq = retainRes.arenaSeq;
                    }
                    if (!backing.blockRef)
                    {
                        backing.blockRef = std::move(retainRes.allocationRef);
                        backing.arenaPinned = true;
                    }
                    else
                    {
                        extraRef = std::move(retainRes.allocationRef);
                    }

                    if (!Impl::isReadableLocked(backing))
                    {
                        failError = GraphicsLeaseError::InvalidState;
                        m_impl->preparePinSyncLocked(backing, cleanupSync, hasCleanupSync);
                    }
                    else if (backing.generation != expectedGeneration)
                    {
                        failError = GraphicsLeaseError::StaleGeneration;
                        m_impl->preparePinSyncLocked(backing, cleanupSync, hasCleanupSync);
                    }
                    else
                    {
                        auto res = commitViewLocked(backing);
                        if (!res)
                        {
                            failError = res.error();
                            m_impl->preparePinSyncLocked(backing, cleanupSync, hasCleanupSync);
                        }
                    }
                }
            }
        }
        extraRef = {};
        if (hasCleanupSync)
        {
            m_impl->syncSinglePinOutsideLock(lockedArena, cleanupSync);
        }
        if (failError != GraphicsLeaseError::None) return failError;
    }

    GraphicsSharedProvenance provenance;
    provenance.kind = GraphicsSharedProvenance::Kind::BrokerLocalView;
    provenance.issuerId = m_impl->brokerId;
    provenance.allocationId = allocationId;
    provenance.generation = expectedGeneration;
    provenance.fixedBufferSet = isFixedBuffer;
    auto viewRes = m_impl->localViewPool.bindReadOnly(
        readOnlyMap,
        GraphicsSharedAllocation::SharedLayout{mappedBytes, payloadOffset, payloadCapacity, alignment},
        expectedGeneration,
        {},
        GraphicsSharedAllocation::FinalReleaseAction{
            m_impl, allocationId, expectedGeneration, &Impl::releaseLocalViewPinThunk},
        graphics_backend_detail::SharedArenaAccess::domainIdOf(lockedArena),
        provenance);
    if (!viewRes)
    {
        m_impl->releaseLocalViewPin(allocationId, expectedGeneration);
        return mapArenaError(viewRes.error());
    }

    return std::move(viewRes).value();
}

GraphicsBrokerResult<GraphicsBrokerBackingIdentity> GraphicsSharedBroker::identifyLocalView(
    const GraphicsAllocation& allocation) const
{
    const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(&allocation);
    if (shared == nullptr || !shared->isReadOnlyView()) return GraphicsLeaseError::InvalidInput;
    const GraphicsSharedProvenance& provenance = shared->provenance();
    if (provenance.kind != GraphicsSharedProvenance::Kind::BrokerLocalView || provenance.issuerId != m_impl->brokerId
        || provenance.allocationId == 0U || provenance.generation == 0U)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    // It is this broker's view from here on: every failure below means "no longer current".
    if (shared->state() != GraphicsAllocationState::Published || provenance.generation != shared->generation())
    {
        return GraphicsLeaseError::StaleGeneration;
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
    const auto it = m_impl->backings.find(provenance.allocationId);
    if (it == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    const Impl::BackingRecord& backing = *it->second;
    if (backing.generation != provenance.generation) return GraphicsLeaseError::StaleGeneration;
    if (!Impl::isReadableLocked(backing))
    {
        return GraphicsLeaseError::InvalidState;
    }
    return GraphicsBrokerBackingIdentity{provenance.allocationId, provenance.generation};
}

GraphicsBrokerResult<void> GraphicsSharedBroker::releaseLease(
    const GraphicsLeaseId leaseId,
    const std::uint32_t expectedGeneration,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch)
{
    return releaseLeaseImpl(leaseId, expectedGeneration, 0U, peerId, epoch, false, false);
}

GraphicsBrokerResult<void> GraphicsSharedBroker::rollbackUnsentShare(
    const GraphicsReaderLease& lease)
{
    if (lease.allocationId == 0U)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    return releaseLeaseImpl(
        lease.leaseId,
        lease.generation,
        lease.allocationId,
        lease.peerId,
        lease.epoch,
        true,
        lease.needsInstall);
}

GraphicsBrokerResult<void> GraphicsSharedBroker::releaseLeaseImpl(
    const GraphicsLeaseId leaseId,
    const std::uint32_t expectedGeneration,
    const GraphicsAllocationId expectedAllocationId,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const bool requireReader,
    const bool clearReaderInstallMark)
{
    if (leaseId == 0U || expectedGeneration == 0U || peerId == 0U || epoch == 0U)
    {
        return GraphicsLeaseError::InvalidInput;
    }
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    Impl::PendingPinSync sync;
    bool hasSync = false;
    Impl::LeaseMap::node_type droppedLeaseNode;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto lIt = m_impl->leases.find(leaseId);
        if (lIt == m_impl->leases.end()) return m_impl->missingLeaseErrorLocked(leaseId);
        const Impl::LeaseRecord& lease = lIt->second;

        if (requireReader && lease.role != GraphicsLeaseRole::Reader)
        {
            return GraphicsLeaseError::InvalidState;
        }
        if (expectedAllocationId != 0U && lease.allocationId != expectedAllocationId)
        {
            return GraphicsLeaseError::InvalidInput;
        }
        if (lease.generation != expectedGeneration)
        {
            return GraphicsLeaseError::StaleGeneration;
        }
        if (lease.epoch != epoch)
        {
            return GraphicsLeaseError::WrongEpoch;
        }
        if (lease.peerId != peerId)
        {
            return GraphicsLeaseError::WrongPeer;
        }
        if (lease.status == Impl::LeaseStatus::Quarantined)
        {
            return GraphicsLeaseError::WrongEpoch;
        }

        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end() || epIt->second.status != Impl::EpochStatus::Active)
        {
            return GraphicsLeaseError::WrongEpoch;
        }

        const auto bIt = m_impl->backings.find(lease.allocationId);
        if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
        Impl::BackingRecord& backing = *bIt->second;
        if (backing.generation != expectedGeneration) return GraphicsLeaseError::StaleGeneration;

        const GraphicsLeaseRole role = lease.role;
        m_impl->recycleLeaseNodeLocked(lIt, droppedLeaseNode);

        if (role == GraphicsLeaseRole::Writer)
        {
            if (backing.activeWriterLeaseId == leaseId)
            {
                backing.activeWriterLeaseId = 0;
                backing.activeWriterPeerId = 0;
                backing.activeWriterEpoch = 0;
            }
            m_impl->releaseGrantedCreditOnlyLocked(backing);
            if (backing.retainedWriterLeaseId == leaseId)
            {
                backing.retainedWriterLeaseId = 0;
            }
            if (backing.state == GraphicsBackingState::Granted || backing.state == GraphicsBackingState::Published)
            {
                // Transition out of Granted/Published so computeDesiredPinnedLocked drops the pin;
                // once any local refs drop, the arena moves it to Idle (or Freed).
                backing.state = GraphicsBackingState::Shared;
            }
        }
        else
        {
            auto& readerLeases = backing.activeReaderLeases;
            readerLeases.erase(std::remove(readerLeases.begin(), readerLeases.end(), leaseId),
                               readerLeases.end());
            if (clearReaderInstallMark)
            {
                erasePeerKey(backing.installedReaderPeers, PeerEpochKey{peerId, epoch});
            }
        }

        m_impl->preparePinSyncLocked(backing, sync, hasSync);
    }

    if (hasSync)
    {
        m_impl->syncSinglePinOutsideLock(lockedArena, sync);
    }
    else
    {
        m_impl->drainCreditAdjustments(lockedArena);
    }
    return {};
}

GraphicsBrokerResult<GraphicsClassRetireResult> GraphicsSharedBroker::retireExcessBackings(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const bool allIdle)
{
    if (peerId == 0U || epoch == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    struct Victim
    {
        GraphicsAllocationId allocationId = 0;
        std::uint64_t pinEpoch = 0;
        std::size_t classBytes = 0;
    };
    std::vector<Victim> victims;
    GraphicsClassRetireResult result;
    // Pressure retire is bounded by the live arena excess, queried before the broker lock so the
    // arena and broker locks are never nested. A byte budget of SIZE_MAX (Fixed, no event target)
    // claims every idle backing exactly as the unbounded path did.
    std::size_t pressureByteBudget = 0U;
    if (allIdle) pressureByteBudget = reclaimExcessBytes();
    const bool byteBounded = allIdle && pressureByteBudget > 0U;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
        const Impl::PeerEpochSession& session = epIt->second;
        if (session.peerId != peerId) return GraphicsLeaseError::WrongPeer;
        if (!session.isWriter) return GraphicsLeaseError::InvalidInput;
        if (session.status != Impl::EpochStatus::Active) return GraphicsLeaseError::Disconnected;

        const auto matchesClass = [&](const Impl::BackingRecord& backing, const Impl::ClassSlotState& cls) noexcept {
            return backing.producerId == session.producerId
                && backing.bufferSetId == 0U
                && !backing.exactGrant
                && (cls.spec.slotCount != 0U || backing.slotOwnerEpoch == epoch)
                && backing.classBytes == cls.spec.bytes
                && backing.classAlignment == cls.spec.alignment
                && backing.state != GraphicsBackingState::Freed
                && backing.state != GraphicsBackingState::Retiring;
        };
        for (const Impl::ClassSlotState& cls : session.classes)
        {
            if (byteBounded)
            {
                if (pressureByteBudget > 0U)
                {
                    for (auto& [allocId, backingPtr] : m_impl->backings)
                    {
                        if (pressureByteBudget == 0U) break;
                        Impl::BackingRecord& backing = *backingPtr;
                        if (matchesClass(backing, cls)
                            && backing.state == GraphicsBackingState::Idle
                            && !backing.regrantPending)
                        {
                            // Claim the backing so a concurrent grant cannot pick it while the arena frees it outside the lock.
                            backing.regrantPending = true;
                            victims.push_back(Victim{allocId, ++backing.pinEpoch, backing.classBytes});
                            pressureByteBudget = backing.classBytes < pressureByteBudget
                                ? pressureByteBudget - backing.classBytes : 0U;
                        }
                    }
                    if (pressureByteBudget > 0U)
                    {
                        // No claimable idle backing remains in this class: the live ones still in
                        // use are pending for a later call while the excess remains.
                        for (const auto& [allocId, backingPtr] : m_impl->backings)
                        {
                            (void)allocId;
                            const Impl::BackingRecord& backing = *backingPtr;
                            if (matchesClass(backing, cls)
                                && backing.state != GraphicsBackingState::Idle)
                            {
                                ++result.pendingExcess;
                            }
                        }
                    }
                }
                continue;
            }

            std::size_t live = 0U;
            for (const auto& [allocId, backingPtr] : m_impl->backings)
            {
                (void)allocId;
                if (matchesClass(*backingPtr, cls)) ++live;
            }
            // With no pressure excess the allIdle path keeps the slotCount, exactly like the
            // non-pressure path: only backings above a lowered target are freed.
            const std::size_t keep = cls.spec.slotCount;
            if (live <= keep) continue;
            std::size_t excess = live - keep;
            for (auto& [allocId, backingPtr] : m_impl->backings)
            {
                if (excess == 0U) break;
                Impl::BackingRecord& backing = *backingPtr;
                if (matchesClass(backing, cls)
                    && backing.state == GraphicsBackingState::Idle
                    && !backing.regrantPending)
                {
                    // Claim the backing so a concurrent grant cannot pick it while the arena frees it outside the lock.
                    backing.regrantPending = true;
                    victims.push_back(Victim{allocId, ++backing.pinEpoch, backing.classBytes});
                    --excess;
                }
            }
            result.pendingExcess += excess;
        }
    }

    if (victims.empty()) return result;

    Impl::PinSyncBatch syncs;
    if (!syncs.reserve(victims.size()))
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        for (const Victim& victim : victims)
        {
            const auto it = m_impl->backings.find(victim.allocationId);
            if (it != m_impl->backings.end()) it->second->regrantPending = false;
        }
        return GraphicsLeaseError::Allocation;
    }
    for (const Victim& victim : victims)
    {
        syncs.push(Impl::PendingPinSync{victim.allocationId, victim.pinEpoch, false, false, true, {}});
    }
    // The arena frees an unpinned idle block that is marked retired; its Freed event erases the record and reports it.
    m_impl->syncPinsOutsideLock(lockedArena, syncs);

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        for (const Victim& victim : victims)
        {
            const auto it = m_impl->backings.find(victim.allocationId);
            if (it == m_impl->backings.end())
            {
                ++result.retiredBackings;
                result.retiredBytes += victim.classBytes;
            }
            else
            {
                it->second->regrantPending = false;
                ++result.pendingExcess;
            }
        }
    }
    return result;
}

GraphicsBrokerResult<void> GraphicsSharedBroker::closeEpoch(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch)
{
    if (peerId == 0U || epoch == 0U) return GraphicsLeaseError::InvalidInput;

    const auto lockedArena = m_impl->arena.lock();
    Impl::PinSyncBatch syncs;
    std::vector<Impl::LeaseMap::node_type> droppedLeases;
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

    const auto epIt = m_impl->epochs.find(epoch);
    if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
    if (epIt->second.peerId != peerId) return GraphicsLeaseError::WrongPeer;
    if (epIt->second.status == Impl::EpochStatus::Dead) return GraphicsLeaseError::WrongEpoch;
    if (epIt->second.status != Impl::EpochStatus::Active) return GraphicsLeaseError::InvalidState;

    for (const auto& [leaseId, lease] : m_impl->leases)
    {
        (void)leaseId;
        if (lease.epoch == epoch && lease.peerId == peerId
            && (lease.status == Impl::LeaseStatus::Active || lease.status == Impl::LeaseStatus::Retained))
        {
            return GraphicsLeaseError::OutstandingHolders;
        }
    }

    // A set whose buffers all came back has no lease and still holds its memory. Its producer is gone, so it is released.
    std::vector<Impl::BufferSetRecord*> openSets;
    std::size_t openSlots = 0U;
    for (const auto& [setId, set] : m_impl->bufferSets)
    {
        (void)setId;
        if (set->peerId != peerId || set->epoch != epoch || set->released) continue;
        openSets.push_back(set.get());
        openSlots += set->slots.size();
    }
    if (!syncs.reserve(openSlots)) return GraphicsLeaseError::Allocation;

    epIt->second.status = Impl::EpochStatus::Dead;
    for (Impl::BufferSetRecord* const set : openSets) m_impl->releaseBufferSetLocked(*set, syncs, droppedLeases);
    const PeerEpochKey key{peerId, epoch};
    for (auto& [allocId, backingPtr] : m_impl->backings)
    {
        (void)allocId;
        Impl::BackingRecord& backing = *backingPtr;
        erasePeerKey(backing.installedWriterPeers, key);
        erasePeerKey(backing.installedReaderPeers, key);
    }
    lock.unlock();
    droppedLeases.clear();
    if (lockedArena && !syncs.empty()) m_impl->syncPinsOutsideLock(lockedArena, syncs);
    return {};
}

GraphicsBrokerResult<void> GraphicsSharedBroker::markEpochDisconnectedUncertain(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch)
{
    if (peerId == 0U || epoch == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    Impl::PinSyncBatch syncs;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
        if (epIt->second.peerId != peerId) return GraphicsLeaseError::WrongPeer;
        if (epIt->second.status == Impl::EpochStatus::Dead) return GraphicsLeaseError::WrongEpoch;

        if (!syncs.reserve(m_impl->backings.size()))
        {
            return GraphicsLeaseError::Allocation;
        }
        for (auto& [setId, setPtr] : m_impl->bufferSets)
        {
            (void)setId;
            if (setPtr->peerId == peerId && setPtr->epoch == epoch) setPtr->released = true;
        }
        const PeerEpochKey key{peerId, epoch};
        for (auto& [allocId, backingPtr] : m_impl->backings)
        {
            (void)allocId;
            Impl::BackingRecord& backing = *backingPtr;
            if (backing.state == GraphicsBackingState::Freed || containsPeerKey(backing.quarantineEpochs, key))
            {
                continue;
            }
            bool maybeAffected = (backing.activeWriterEpoch == epoch && backing.activeWriterPeerId == peerId)
                || (containsPeerKey(backing.installedWriterPeers, key) && !Impl::heldByOtherWriter(backing, key));
            if (!maybeAffected && backing.retainedWriterLeaseId != 0U)
            {
                const auto rIt = m_impl->leases.find(backing.retainedWriterLeaseId);
                maybeAffected = (rIt != m_impl->leases.end() && rIt->second.epoch == epoch && rIt->second.peerId == peerId);
            }
            if (!maybeAffected)
            {
                for (const GraphicsLeaseId lid : backing.activeReaderLeases)
                {
                    const auto lIt = m_impl->leases.find(lid);
                    if (lIt != m_impl->leases.end() && lIt->second.epoch == epoch && lIt->second.peerId == peerId)
                    {
                        maybeAffected = true;
                        break;
                    }
                }
            }
            // Room for this epoch and for every writer that preparePinSyncLocked() may add later.
            const std::size_t neededEpochs = backing.quarantineEpochs.size() + backing.installedWriterPeers.size()
                + (containsPeerKey(backing.installedWriterPeers, key) ? 0U : 1U);
            if (maybeAffected && neededEpochs > backing.quarantineEpochs.capacity())
            {
                try
                {
                    if (graphics_backend_detail::shouldForceAllocationFailure())
                    {
                        throw std::bad_alloc();
                    }
                    backing.quarantineEpochs.reserve(neededEpochs);
                }
                catch (const std::bad_alloc&)
                {
                    return GraphicsLeaseError::Allocation;
                }
            }
        }

        epIt->second.status = Impl::EpochStatus::UncertainDisconnected;

        for (auto& [leaseId, lease] : m_impl->leases)
        {
            (void)leaseId;
            if (lease.epoch == epoch && lease.peerId == peerId
                && (lease.status == Impl::LeaseStatus::Active || lease.status == Impl::LeaseStatus::Retained))
            {
                lease.status = Impl::LeaseStatus::Quarantined;
            }
        }

        for (auto& [allocId, backingPtr] : m_impl->backings)
        {
            (void)allocId;
            Impl::BackingRecord& backing = *backingPtr;
            bool writerAffected = false;
            bool readerAffected = false;
            if (backing.activeWriterEpoch == epoch && backing.activeWriterPeerId == peerId)
            {
                writerAffected = true;
                backing.activeWriterLeaseId = 0;
                backing.activeWriterPeerId = 0;
                backing.activeWriterEpoch = 0;
            }
            for (auto it = backing.activeReaderLeases.begin(); it != backing.activeReaderLeases.end();)
            {
                const auto lIt = m_impl->leases.find(*it);
                if (lIt != m_impl->leases.end() && lIt->second.epoch == epoch && lIt->second.peerId == peerId)
                {
                    readerAffected = true;
                    it = backing.activeReaderLeases.erase(it);
                }
                else
                {
                    ++it;
                }
            }
            if (backing.retainedWriterLeaseId != 0U)
            {
                const auto rIt = m_impl->leases.find(backing.retainedWriterLeaseId);
                if (rIt != m_impl->leases.end() && rIt->second.epoch == epoch && rIt->second.peerId == peerId)
                {
                    writerAffected = true;
                    backing.retainedWriterLeaseId = 0;
                }
            }
            if (containsPeerKey(backing.installedWriterPeers, key) && !Impl::heldByOtherWriter(backing, key))
            {
                writerAffected = true;
            }

            if ((writerAffected || readerAffected) && backing.state != GraphicsBackingState::Freed)
            {
                if (writerAffected) backing.writerQuarantined = true;
                addUniquePeerKey(backing.quarantineEpochs, key);
                backing.state = GraphicsBackingState::Retiring;
                m_impl->releaseGrantedCreditOnlyLocked(backing);
                m_impl->preparePinSyncLocked(backing, syncs);
            }
        }
    }

    if (!syncs.empty())
    {
        m_impl->syncPinsOutsideLock(lockedArena, syncs);
    }
    else
    {
        m_impl->drainCreditAdjustments(lockedArena);
    }
    return {};
}

GraphicsBrokerResult<void> GraphicsSharedBroker::declareEpochDead(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const GraphicsDeadEpochProof& proof)
{
    if (peerId == 0U || epoch == 0U || !proof.isValid())
    {
        return GraphicsLeaseError::InvalidInput;
    }
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    Impl::PinSyncBatch syncs;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
        if (epIt->second.peerId != peerId) return GraphicsLeaseError::WrongPeer;

        if (!syncs.reserve(m_impl->backings.size()))
        {
            return GraphicsLeaseError::Allocation;
        }

        epIt->second.status = Impl::EpochStatus::Dead;
        const PeerEpochKey key{peerId, epoch};

        for (auto& [allocId, backingPtr] : m_impl->backings)
        {
            (void)allocId;
            Impl::BackingRecord& backing = *backingPtr;
            bool quarantineTouched = false;
            bool writerTouched = false;
            bool readerTouched = false;
            if (containsPeerKey(backing.quarantineEpochs, key))
            {
                erasePeerKey(backing.quarantineEpochs, key);
                quarantineTouched = true;
            }
            if (backing.activeWriterEpoch == epoch && backing.activeWriterPeerId == peerId)
            {
                backing.activeWriterLeaseId = 0;
                backing.activeWriterPeerId = 0;
                backing.activeWriterEpoch = 0;
                writerTouched = true;
            }
            for (auto it = backing.activeReaderLeases.begin(); it != backing.activeReaderLeases.end();)
            {
                const auto lIt = m_impl->leases.find(*it);
                if (lIt != m_impl->leases.end() && lIt->second.epoch == epoch && lIt->second.peerId == peerId)
                {
                    readerTouched = true;
                    it = backing.activeReaderLeases.erase(it);
                }
                else
                {
                    ++it;
                }
            }
            if (backing.retainedWriterLeaseId != 0U)
            {
                const auto rIt = m_impl->leases.find(backing.retainedWriterLeaseId);
                if (rIt != m_impl->leases.end() && rIt->second.epoch == epoch && rIt->second.peerId == peerId)
                {
                    writerTouched = true;
                    backing.retainedWriterLeaseId = 0;
                }
            }
            if (containsPeerKey(backing.installedWriterPeers, key))
            {
                erasePeerKey(backing.installedWriterPeers, key);
                if (!Impl::heldByOtherWriter(backing, key)) writerTouched = true;
            }
            if (containsPeerKey(backing.installedReaderPeers, key))
            {
                erasePeerKey(backing.installedReaderPeers, key);
            }

            if ((quarantineTouched || writerTouched || readerTouched) && backing.state != GraphicsBackingState::Freed)
            {
                if (writerTouched) backing.writerQuarantined = true;
                const bool hasLiveHolders = !backing.activeReaderLeases.empty()
                    || backing.retainedWriterLeaseId != 0U
                    || backing.localViewPins > 0U;
                // Only reader quarantine was active and now clears with live holders: restore Published/Shared instead of poisoning the backing as Retiring.
                if (!backing.writerQuarantined && backing.quarantineEpochs.empty() && hasLiveHolders
                    && (backing.state == GraphicsBackingState::Retiring
                        || backing.state == GraphicsBackingState::Published
                        || backing.state == GraphicsBackingState::Shared))
                {
                    backing.state = (!backing.activeReaderLeases.empty() || backing.localViewPins > 0U)
                        ? GraphicsBackingState::Shared
                        : GraphicsBackingState::Published;
                }
                else
                {
                    backing.state = GraphicsBackingState::Retiring;
                }
                m_impl->releaseGrantedCreditOnlyLocked(backing);
                m_impl->preparePinSyncLocked(backing, syncs);
            }
        }

        for (auto it = m_impl->leases.begin(); it != m_impl->leases.end();)
        {
            if (it->second.epoch == epoch && it->second.peerId == peerId)
            {
                const auto victim = it++;
                Impl::LeaseMap::node_type overflow;
                m_impl->recycleLeaseNodeLocked(victim, overflow);
            }
            else
            {
                ++it;
            }
        }
        std::vector<GraphicsBufferSetId> deadSetIds;
        for (auto& [setId, setPtr] : m_impl->bufferSets)
        {
            if (setPtr->peerId == peerId && setPtr->epoch == epoch)
            {
                setPtr->released = true;
                deadSetIds.push_back(setId);
            }
        }
        for (const GraphicsBufferSetId setId : deadSetIds)
        {
            m_impl->pruneReleasedBufferSetLocked(setId);
        }
    }

    if (!syncs.empty())
    {
        m_impl->syncPinsOutsideLock(lockedArena, syncs);
    }
    else
    {
        m_impl->drainCreditAdjustments(lockedArena);
    }
    return {};
}

GraphicsBrokerResult<GraphicsBackingState> GraphicsSharedBroker::backingState(
    const GraphicsAllocationId allocationId) const
{
    if (allocationId == 0U) return GraphicsLeaseError::InvalidInput;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->backings.find(allocationId);
    if (it == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    return it->second->state;
}

GraphicsBrokerResult<std::uint32_t> GraphicsSharedBroker::backingGeneration(
    const GraphicsAllocationId allocationId) const
{
    if (allocationId == 0U) return GraphicsLeaseError::InvalidInput;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->backings.find(allocationId);
    if (it == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    return it->second->generation;
}

std::size_t GraphicsSharedBroker::activeLeaseCount(const GraphicsAllocationId allocationId) const
{
    if (allocationId == 0U) return 0U;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->backings.find(allocationId);
    if (it == m_impl->backings.end()) return 0U;
    std::size_t count = it->second->activeReaderLeases.size();
    if (it->second->activeWriterLeaseId != 0U) ++count;
    if (it->second->retainedWriterLeaseId != 0U) ++count;
    return count;
}

std::size_t GraphicsSharedBroker::leaseRecordCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->leases.size();
}

GraphicsBrokerResult<GraphicsConnectionEpoch> GraphicsSharedBroker::allocateEpoch()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
    if (m_impl->nextEpoch == 0U) return GraphicsLeaseError::EpochExhausted;

    while (m_impl->usedEpochs.find(m_impl->nextEpoch) != m_impl->usedEpochs.end())
    {
        if (m_impl->nextEpoch == (std::numeric_limits<GraphicsConnectionEpoch>::max)())
        {
            m_impl->nextEpoch = 0U;
            return GraphicsLeaseError::EpochExhausted;
        }
        ++m_impl->nextEpoch;
    }

    const GraphicsConnectionEpoch allocated = m_impl->nextEpoch;
    m_impl->nextEpoch = (allocated == (std::numeric_limits<GraphicsConnectionEpoch>::max)())
        ? 0U
        : (allocated + 1U);
    return allocated;
}

std::size_t GraphicsSharedBroker::grantedCredits(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->epochs.find(epoch);
    if (it == m_impl->epochs.end() || it->second.peerId != peerId) return 0U;
    std::size_t total = 0U;
    for (const auto& cls : it->second.classes)
    {
        total += cls.heldCredits;
    }
    return total;
}

std::size_t GraphicsSharedBroker::totalGrantedCredits() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::size_t total = 0U;
    for (const auto& [epoch, session] : m_impl->epochs)
    {
        (void)epoch;
        for (const auto& cls : session.classes)
        {
            total += cls.heldCredits;
        }
    }
    return total;
}

std::size_t GraphicsSharedBroker::quarantinedBackingCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::size_t count = 0U;
    for (const auto& [id, backingPtr] : m_impl->backings)
    {
        (void)id;
        if (backingPtr->state == GraphicsBackingState::Retiring && !backingPtr->quarantineEpochs.empty()) ++count;
    }
    return count;
}

GraphicsSharedBroker::CallbackRegistration::CallbackRegistration(
    std::weak_ptr<Impl> broker, const std::uint8_t slot, const std::uint64_t registrationId) noexcept
    : m_broker(std::move(broker))
    , m_slot(slot)
    , m_registrationId(registrationId)
{
}

GraphicsSharedBroker::CallbackRegistration::~CallbackRegistration()
{
    unregister();
}

GraphicsSharedBroker::CallbackRegistration::CallbackRegistration(
    CallbackRegistration&& other) noexcept
    : m_broker(std::move(other.m_broker))
    , m_slot(std::exchange(other.m_slot, 0U))
    , m_registrationId(std::exchange(other.m_registrationId, 0U))
{
    other.m_broker.reset();
}

GraphicsSharedBroker::CallbackRegistration& GraphicsSharedBroker::CallbackRegistration::operator=(
    CallbackRegistration&& other) noexcept
{
    if (this != &other)
    {
        unregister();
        m_broker = std::move(other.m_broker);
        m_slot = std::exchange(other.m_slot, 0U);
        m_registrationId = std::exchange(other.m_registrationId, 0U);
        other.m_broker.reset();
    }
    return *this;
}

bool GraphicsSharedBroker::CallbackRegistration::isRegistered() const noexcept
{
    if (m_registrationId == 0U) return false;
    const auto broker = m_broker.lock();
    if (!broker || m_slot >= broker->callbackSlots.size()) return false;
    Impl::CallbackSlot& slot = broker->callbackSlots[m_slot];
    std::lock_guard<std::mutex> lock(slot.mutex);
    return !slot.closed
        && slot.active != nullptr
        && slot.active->id == m_registrationId;
}

void GraphicsSharedBroker::CallbackRegistration::unregister() noexcept
{
    const std::uint64_t id = m_registrationId;
    const std::uint8_t slotIndex = m_slot;
    m_registrationId = 0U;
    m_slot = 0U;
    const auto broker = m_broker.lock();
    m_broker.reset();
    if (!broker || id == 0U || slotIndex >= broker->callbackSlots.size()) return;

    Impl::CallbackSlot& slot = broker->callbackSlots[slotIndex];
    std::shared_ptr<const Impl::CallbackRecord> dropped;
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        if (slot.active && slot.active->id == id)
        {
            slot.hasCallback.store(false, std::memory_order_release);
            dropped = std::move(slot.active);
        }
    }
    dropped.reset();
}

GraphicsBrokerResult<GraphicsSharedBroker::BackingFreedRegistration>
GraphicsSharedBroker::setBackingFreedCallback(BackingFreedCallback callback)
{
    if (!callback) return GraphicsLeaseError::InvalidInput;
    const auto slotIndex = static_cast<std::uint8_t>(Impl::CallbackSlotKind::BackingFreed);
    Impl::CallbackRecord rec;
    rec.context = std::move(callback.context);
    rec.freedNotify = callback.notify;
    auto id = m_impl->callbackSlots[slotIndex].registerRecord(std::move(rec));
    if (!id) return id.error();
    return CallbackRegistration(m_impl, slotIndex, id.value());
}

GraphicsBrokerResult<GraphicsSharedBroker::CapacityAvailableRegistration>
GraphicsSharedBroker::setCapacityAvailableCallback(CapacityAvailableCallback callback)
{
    if (!callback) return GraphicsLeaseError::InvalidInput;
    const auto slotIndex = static_cast<std::uint8_t>(Impl::CallbackSlotKind::CapacityAvailable);
    Impl::CallbackRecord rec;
    rec.context = std::move(callback.context);
    rec.capacityNotify = callback.notify;
    auto id = m_impl->callbackSlots[slotIndex].registerRecord(std::move(rec));
    if (!id) return id.error();
    return CallbackRegistration(m_impl, slotIndex, id.value());
}

GraphicsBrokerResult<GraphicsSharedBroker::ReclaimNeededRegistration>
GraphicsSharedBroker::setReclaimNeededCallback(ReclaimNeededCallback callback)
{
    if (!callback) return GraphicsLeaseError::InvalidInput;
    const auto slotIndex = static_cast<std::uint8_t>(Impl::CallbackSlotKind::ReclaimNeeded);
    Impl::CallbackRecord rec;
    rec.context = std::move(callback.context);
    rec.reclaimNotify = callback.notify;
    auto id = m_impl->callbackSlots[slotIndex].registerRecord(std::move(rec));
    if (!id) return id.error();
    return CallbackRegistration(m_impl, slotIndex, id.value());
}

GraphicsBrokerResult<GraphicsSharedBroker::CallbackRegistration>
GraphicsSharedBroker::setBudgetReclaimCallback(BudgetReclaimCallback callback)
{
    if (!callback) return GraphicsLeaseError::InvalidInput;
    const auto slotIndex = static_cast<std::uint8_t>(Impl::CallbackSlotKind::BudgetReclaim);
    Impl::CallbackRecord record;
    record.context = std::move(callback.context);
    record.budgetReclaimNotify = callback.notify;
    auto id = m_impl->callbackSlots[slotIndex].registerRecord(std::move(record));
    if (!id) return id.error();
    return CallbackRegistration(m_impl, slotIndex, id.value());
}

GraphicsBrokerResult<GraphicsSharedBroker::CallbackRegistration>
GraphicsSharedBroker::setFixedSlotReturnedCallback(FixedSlotReturnedCallback callback)
{
    if (!callback) return GraphicsLeaseError::InvalidInput;
    const auto slotIndex = static_cast<std::uint8_t>(Impl::CallbackSlotKind::FixedSlotReturned);
    Impl::CallbackRecord record;
    record.context = std::move(callback.context);
    record.fixedSlotReturnedNotify = callback.notify;
    auto id = m_impl->callbackSlots[slotIndex].registerRecord(std::move(record));
    if (!id) return id.error();
    return CallbackRegistration(m_impl, slotIndex, id.value());
}

GraphicsBrokerResult<GraphicsCreatedBufferSet> GraphicsSharedBroker::createBufferSet(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const GraphicsBufferSetSpec& spec,
    GraphicsResourceEvidence* const evidence)
{
    if (evidence) *evidence = {GraphicsResourceComponent::Broker};
    if (peerId == 0U || epoch == 0U || spec.bytes == 0U || !isPowerOfTwo(spec.alignment)
        || spec.bufferCount == 0U
        || spec.bufferCount > (std::numeric_limits<std::uint32_t>::max)()
        || !GraphicsSharedAllocation::canAllocateSize(spec.bytes, spec.alignment))
    {
        return GraphicsLeaseError::InvalidInput;
    }

    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::uint64_t producerId = 0U;
    GraphicsBufferSetId setId = 0U;
    GraphicsAllocationId firstAllocationId = 0U;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
        const Impl::PeerEpochSession& session = epIt->second;
        if (session.peerId != peerId) return GraphicsLeaseError::WrongPeer;
        if (!session.isWriter) return GraphicsLeaseError::InvalidInput;
        if (session.status != Impl::EpochStatus::Active) return GraphicsLeaseError::Disconnected;
        producerId = session.producerId;
        // Reserve one contiguous nonzero ID range in O(1) before any allocation.
        // The range is burned when admission refuses the set, so an ID is never
        // reused; a range reaching the top of the ID space refuses as Allocation.
        if (m_impl->nextAllocationId == 0U
            || static_cast<std::uint64_t>(spec.bufferCount)
                > (std::numeric_limits<std::uint64_t>::max)() - m_impl->nextAllocationId)
        {
            return GraphicsLeaseError::Allocation;
        }
        setId = m_impl->nextBufferSetId++;
        firstAllocationId = m_impl->nextAllocationId;
        m_impl->nextAllocationId += static_cast<GraphicsAllocationId>(spec.bufferCount);
    }

    // Overflow-safe estimate of the count-scaled management storage (broker and
    // arena lists and records), materialized only after arena admission. The
    // arena checks it independently of payload size against the reclaim target.
    constexpr std::size_t kMapNodeAllowance = 48U;
    constexpr std::size_t perSlotManagementBytes =
        sizeof(GraphicsAllocationId)
        + sizeof(std::unique_ptr<Impl::BackingRecord>)
        + sizeof(Impl::BackingRecord) + 16U
        + sizeof(GraphicsBufferSetSlotGrant)
        + sizeof(Impl::LeaseRecord) + kMapNodeAllowance
        + kMapNodeAllowance
        + sizeof(GraphicsAllocationRef) + sizeof(GraphicsAllocationId) + sizeof(void*)
        + kMapNodeAllowance;
    const std::size_t managementBytes =
        spec.bufferCount > (std::numeric_limits<std::size_t>::max)() / perSlotManagementBytes
            ? (std::numeric_limits<std::size_t>::max)()
            : perSlotManagementBytes * spec.bufferCount;

    using CreateFailure = Ipc::SharedRegion::CreateFailure;
    auto commitmentFailure = CreateFailure::Platform;
    auto allocRes = graphics_backend_detail::SharedArenaAccess::brokerAllocateFixedBatch(
        lockedArena, m_impl->brokerId, producerId, spec.bytes, spec.alignment,
        firstAllocationId, spec.bufferCount, managementBytes, 1U, m_impl, &commitmentFailure, evidence);
    if (!allocRes)
    {
        if (allocRes.error() == GraphicsFrameError::Capacity
            && commitmentFailure == CreateFailure::BackingStoreCapacity)
        {
            return GraphicsLeaseError::BackingStoreCapacity;
        }
        return mapArenaError(allocRes.error());
    }

    auto batch = std::move(allocRes).value();
    Impl::FreedBatch freedBatch;
    GraphicsCreatedBufferSet created;
    created.setId = setId;
    created.bytes = spec.bytes;
    created.alignment = spec.alignment;
    GraphicsLeaseError failError = GraphicsLeaseError::None;

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        batch.events.forEach([&](const graphics_backend_detail::BrokerArenaEvent& ev) noexcept {
            m_impl->applyArenaEventLocked(ev, freedBatch);
        });
        batch.events.clear();

        const auto epIt = m_impl->epochs.find(epoch);
        const bool sessionActive = !m_impl->shuttingDown
            && epIt != m_impl->epochs.end()
            && epIt->second.peerId == peerId
            && epIt->second.isWriter
            && epIt->second.status == Impl::EpochStatus::Active;

        if (!sessionActive)
        {
            failError = GraphicsLeaseError::Disconnected;
        }
        else
        {
            // Registration journal for the all-or-nothing rollback below: records
            // are entered into the backing and lease maps in slot order and only
            // then linked live, so the counts name exactly the prefix this batch
            // may have registered when a node allocation fails.
            std::vector<std::unique_ptr<Impl::BackingRecord>> newBackings;
            std::size_t registeredBackings = 0;
            std::size_t registeredLeases = 0;
            const GraphicsLeaseId firstLeaseId = m_impl->nextLeaseId;
            try
            {
                auto setRecord = std::make_unique<Impl::BufferSetRecord>();
                setRecord->setId = setId;
                setRecord->peerId = peerId;
                setRecord->epoch = epoch;
                setRecord->producerId = producerId;
                setRecord->bytes = spec.bytes;
                setRecord->alignment = spec.alignment;
                setRecord->slots.resize(spec.bufferCount);
                for (std::size_t i = 0; i < spec.bufferCount; ++i)
                {
                    setRecord->slots[i] = firstAllocationId + static_cast<GraphicsAllocationId>(i);
                }

                newBackings.reserve(spec.bufferCount);
                created.grants.reserve(spec.bufferCount);
                m_impl->backings.reserve(m_impl->backings.size() + spec.bufferCount);
                m_impl->leases.reserve(m_impl->leases.size() + spec.bufferCount);
                m_impl->bufferSets.reserve(m_impl->bufferSets.size() + 1U);

                const PeerEpochKey peerKey{peerId, epoch};
                for (std::size_t i = 0; i < spec.bufferCount; ++i)
                {
                    auto rec = std::make_unique<Impl::BackingRecord>();
                    const auto* shared = static_cast<const GraphicsSharedAllocation*>(batch.allocations[i].get());
                    rec->allocationId = firstAllocationId + static_cast<GraphicsAllocationId>(i);
                    rec->producerId = producerId;
                    rec->creditCell = epIt->second.creditCell;
                    rec->classBytes = spec.bytes;
                    rec->classAlignment = spec.alignment;
                    rec->mappedBytes = shared->mappedBytes();
                    rec->payloadOffset = shared->payloadOffset();
                    rec->payloadAlignment = shared->payloadAlignment();
                    rec->blockRef = batch.allocations[i];
                    rec->state = GraphicsBackingState::Granted;
                    rec->generation = shared->generation();
                    rec->lastArenaSeq = batch.arenaSeqs[i];
                    rec->pinEpoch = 1U;
                    rec->arenaPinned = true;
                    rec->bufferSetId = setId;
                    rec->bufferSetSlot = static_cast<std::uint32_t>(i);
                    rec->slotOwnerPeerId = peerId;
                    rec->slotOwnerEpoch = epoch;
                    rec->installedWriterPeers.push_back(peerKey);
                    newBackings.push_back(std::move(rec));
                }

                for (std::size_t i = 0; i < spec.bufferCount; ++i)
                {
                    const GraphicsLeaseId leaseId = m_impl->nextLeaseId++;
                    Impl::BackingRecord* raw = newBackings[i].get();
                    raw->activeWriterLeaseId = leaseId;
                    raw->activeWriterPeerId = peerId;
                    raw->activeWriterEpoch = epoch;
                    if (graphics_backend_detail::shouldForceRegistrationFailure()) throw std::bad_alloc();
                    m_impl->backings.emplace(firstAllocationId + static_cast<GraphicsAllocationId>(i),
                        std::move(newBackings[i]));
                    ++registeredBackings;
                    // Link live only once the map owns the record: a failed
                    // insertion then destroys an unlinked local record instead
                    // of leaving a dangling live-list entry behind.
                    m_impl->linkLiveBackingLocked(raw);
                    if (graphics_backend_detail::shouldForceRegistrationFailure()) throw std::bad_alloc();
                    m_impl->leases.emplace(leaseId, Impl::LeaseRecord{
                        leaseId, firstAllocationId + static_cast<GraphicsAllocationId>(i), raw->generation,
                        peerId, epoch, GraphicsLeaseRole::Writer, Impl::LeaseStatus::Active});
                    ++registeredLeases;

                    GraphicsWriterGrant grant;
                    grant.allocationId = firstAllocationId + static_cast<GraphicsAllocationId>(i);
                    grant.leaseId = leaseId;
                    grant.generation = raw->generation;
                    grant.peerId = peerId;
                    grant.epoch = epoch;
                    grant.classBytes = spec.bytes;
                    grant.alignment = spec.alignment;
                    grant.mappedBytes = raw->mappedBytes;
                    grant.payloadOffset = raw->payloadOffset;
                    grant.needsInstall = true;
                    grant.newBacking = true;
                    created.grants.push_back(GraphicsBufferSetSlotGrant{static_cast<std::uint32_t>(i), grant});
                }
                if (graphics_backend_detail::shouldForceRegistrationFailure()) throw std::bad_alloc();
                m_impl->bufferSets.emplace(setId, std::move(setRecord));
            }
            catch (const std::bad_alloc&)
            {
                // Roll back only this batch's registrations, in reverse order:
                // every counted backing is in the map and linked live, so it is
                // unlinked and erased here. Unlinking and erasure allocate
                // nothing, so the rollback itself cannot fail under the same
                // memory pressure.
                for (std::size_t j = registeredBackings; j-- > 0U;)
                {
                    if (j < registeredLeases)
                    {
                        m_impl->leases.erase(firstLeaseId + static_cast<GraphicsLeaseId>(j));
                    }
                    const GraphicsAllocationId allocId =
                        firstAllocationId + static_cast<GraphicsAllocationId>(j);
                    const auto backingIt = m_impl->backings.find(allocId);
                    if (backingIt != m_impl->backings.end())
                    {
                        m_impl->unlinkLiveBackingLocked(backingIt->second.get());
                        m_impl->backings.erase(backingIt);
                    }
                }
                failError = GraphicsLeaseError::Allocation;
            }
        }
    }

    if (failError != GraphicsLeaseError::None)
    {
        // Release every admitted backing one at a time outside the lock. The
        // single-sync path needs no count-scaled batch storage, so cleanup
        // cannot be lost to a failed reserve under memory pressure.
        for (std::size_t i = 0; i < batch.allocations.size(); ++i)
        {
            Impl::PendingPinSync sync{firstAllocationId + static_cast<GraphicsAllocationId>(i), 2U,
                false, false, true, std::move(batch.allocations[i])};
            m_impl->syncSinglePinOutsideLock(lockedArena, sync, freedBatch);
        }
    }
    batch.allocations.clear();
    m_impl->flushCreditAdjustments(lockedArena, freedBatch);
    if (failError != GraphicsLeaseError::None) return failError;
    return created;
}

GraphicsBrokerResult<GraphicsWriterGrant> GraphicsSharedBroker::regrantBufferSetSlot(
    const GraphicsBufferSetId setId,
    const std::uint32_t slotIndex,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch)
{
    if (setId == 0U || peerId == 0U || epoch == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    GraphicsAllocationId allocId = 0U;
    std::uint64_t regrantPinEpoch = 0U;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end() || epIt->second.peerId != peerId
            || !epIt->second.isWriter || epIt->second.status != Impl::EpochStatus::Active)
        {
            return GraphicsLeaseError::WrongEpoch;
        }
        const auto setIt = m_impl->bufferSets.find(setId);
        if (setIt == m_impl->bufferSets.end() || setIt->second->peerId != peerId
            || setIt->second->epoch != epoch || setIt->second->released)
        {
            return GraphicsLeaseError::InvalidState;
        }
        if (slotIndex >= setIt->second->slots.size()) return GraphicsLeaseError::InvalidInput;
        allocId = setIt->second->slots[slotIndex];
        const auto bIt = m_impl->backings.find(allocId);
        if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
        Impl::BackingRecord& backing = *bIt->second;
        if (backing.state != GraphicsBackingState::Idle || backing.regrantPending
            || !backing.quarantineEpochs.empty())
        {
            return GraphicsLeaseError::InvalidState;
        }
        backing.regrantPending = true;
        regrantPinEpoch = ++backing.pinEpoch;
    }

    auto regrant = graphics_backend_detail::SharedArenaAccess::brokerRegrantFixed(
        lockedArena, m_impl->brokerId, allocId, regrantPinEpoch);
    if (regrant.outcome != graphics_backend_detail::BrokerRegrantOutcome::Granted)
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto bIt = m_impl->backings.find(allocId);
        if (bIt != m_impl->backings.end()) bIt->second->regrantPending = false;
        return regrant.outcome == graphics_backend_detail::BrokerRegrantOutcome::Disconnected
            ? GraphicsLeaseError::Disconnected : GraphicsLeaseError::InvalidState;
    }

    GraphicsWriterGrant grant;
    GraphicsLeaseError failError = GraphicsLeaseError::None;
    Impl::PendingPinSync cleanupSync;
    bool hasCleanupSync = false;
    GraphicsAllocationRef extraRef;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto bIt = m_impl->backings.find(allocId);
        if (bIt != m_impl->backings.end()) bIt->second->regrantPending = false;

        const auto epIt = m_impl->epochs.find(epoch);
        const auto setIt = m_impl->bufferSets.find(setId);
        const bool active = !m_impl->shuttingDown
            && epIt != m_impl->epochs.end() && epIt->second.peerId == peerId
            && epIt->second.status == Impl::EpochStatus::Active
            && setIt != m_impl->bufferSets.end() && !setIt->second->released
            && bIt != m_impl->backings.end()
            && bIt->second->state == GraphicsBackingState::Idle
            && bIt->second->quarantineEpochs.empty();

        if (!active)
        {
            failError = GraphicsLeaseError::InvalidState;
            if (bIt != m_impl->backings.end())
            {
                Impl::BackingRecord& backing = *bIt->second;
                backing.blockRef = std::move(regrant.grant.allocationRef);
                backing.arenaPinned = true;
                backing.lastArenaSeq = regrant.grant.arenaSeq;
                m_impl->preparePinSyncLocked(backing, cleanupSync, hasCleanupSync);
            }
            else
            {
                extraRef = std::move(regrant.grant.allocationRef);
            }
        }
        else
        {
            try
            {
                m_impl->reserveLeaseInsertLocked();
            }
            catch (const std::bad_alloc&)
            {
                failError = GraphicsLeaseError::Allocation;
                Impl::BackingRecord& backing = *bIt->second;
                backing.blockRef = std::move(regrant.grant.allocationRef);
                backing.arenaPinned = true;
                backing.lastArenaSeq = regrant.grant.arenaSeq;
                m_impl->preparePinSyncLocked(backing, cleanupSync, hasCleanupSync);
            }
            if (failError == GraphicsLeaseError::None)
            {
                Impl::BackingRecord& backing = *bIt->second;
                const auto* shared = static_cast<const GraphicsSharedAllocation*>(regrant.grant.allocationRef.get());
                const GraphicsLeaseId leaseId = m_impl->nextLeaseId++;
                backing.blockRef = std::move(regrant.grant.allocationRef);
                backing.lastArenaSeq = regrant.grant.arenaSeq;
                backing.arenaPinned = true;
                backing.arenaRetired = false;
                backing.state = GraphicsBackingState::Granted;
                backing.generation = shared->generation();
                backing.activeWriterLeaseId = leaseId;
                backing.activeWriterPeerId = peerId;
                backing.activeWriterEpoch = epoch;

                m_impl->insertLeaseLocked(leaseId, Impl::LeaseRecord{
                    leaseId, allocId, backing.generation, peerId, epoch,
                    GraphicsLeaseRole::Writer, Impl::LeaseStatus::Active});

                grant.allocationId = allocId;
                grant.leaseId = leaseId;
                grant.generation = backing.generation;
                grant.peerId = peerId;
                grant.epoch = epoch;
                grant.classBytes = backing.classBytes;
                grant.alignment = backing.classAlignment;
                grant.mappedBytes = backing.mappedBytes;
                grant.payloadOffset = backing.payloadOffset;
                grant.needsInstall = false;
                grant.newBacking = false;
            }
        }
    }

    extraRef = {};
    if (hasCleanupSync)
    {
        m_impl->syncSinglePinOutsideLock(lockedArena, cleanupSync);
    }
    if (failError != GraphicsLeaseError::None) return failError;
    return grant;
}

GraphicsBrokerResult<void> GraphicsSharedBroker::releaseBufferSet(
    const GraphicsBufferSetId setId,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch)
{
    if (setId == 0U || peerId == 0U || epoch == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    Impl::PinSyncBatch syncs;
    std::vector<Impl::LeaseMap::node_type> droppedLeases;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
        const auto setIt = m_impl->bufferSets.find(setId);
        if (setIt == m_impl->bufferSets.end()) return GraphicsLeaseError::InvalidState;
        Impl::BufferSetRecord& set = *setIt->second;
        if (set.peerId != peerId || set.epoch != epoch) return GraphicsLeaseError::WrongPeer;
        if (set.released) return {};

        if (!syncs.reserve(set.slots.size())) return GraphicsLeaseError::Allocation;
        m_impl->releaseBufferSetLocked(set, syncs, droppedLeases);
    }

    droppedLeases.clear();
    if (!syncs.empty())
    {
        m_impl->syncPinsOutsideLock(lockedArena, syncs);
    }
    return {};
}

std::size_t GraphicsSharedBroker::trackedBufferSetCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->bufferSets.size();
}

std::vector<GraphicsBufferSetStats> GraphicsSharedBroker::bufferSetStats(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch) const
{
    std::vector<GraphicsBufferSetStats> out;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return out;
    for (const auto& [setId, setPtr] : m_impl->bufferSets)
    {
        const Impl::BufferSetRecord& set = *setPtr;
        if (set.peerId != peerId || set.epoch != epoch || set.released) continue;
        GraphicsBufferSetStats stats;
        stats.setId = setId;
        stats.bytes = set.bytes;
        stats.alignment = set.alignment;
        stats.bufferCount = set.slots.size();
        stats.released = set.released;
        for (const GraphicsAllocationId allocId : set.slots)
        {
            const auto bIt = m_impl->backings.find(allocId);
            if (bIt == m_impl->backings.end()) continue;
            const Impl::BackingRecord& backing = *bIt->second;
            if (backing.state == GraphicsBackingState::Freed) continue;
            ++stats.allocatedBackings;
            if (backing.state == GraphicsBackingState::Granted)
            {
                ++stats.withProducer;
            }
            else if (backing.state == GraphicsBackingState::Published
                || backing.state == GraphicsBackingState::Shared)
            {
                ++stats.withReaders;
            }
        }
        out.push_back(stats);
    }
    return out;
}

void GraphicsSharedBroker::shutdown() noexcept
{
    if (!m_impl) return;
    for (auto& slot : m_impl->callbackSlots)
    {
        slot.close();
    }

    Impl::BackingRecord* detachedBackings = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return;
        m_impl->shuttingDown = true;

        detachedBackings = m_impl->backingListHead;
        m_impl->backingListHead = nullptr;
        for (Impl::BackingRecord* cur = detachedBackings; cur != nullptr; cur = cur->nextLive)
        {
            m_impl->releaseCreditAndSlotCountersLocked(*cur);
            cur->state = GraphicsBackingState::Freed;
            ++cur->pinEpoch;
        }
        // Release map ownership before clearing so BackingRecord (and its blockRef) drops outside mutex.
        for (auto& [allocId, backingPtr] : m_impl->backings)
        {
            (void)allocId;
            (void)backingPtr.release();
        }
        m_impl->backings.clear();
        m_impl->bufferSets.clear();
        m_impl->leases.clear();
        m_impl->freeLeaseNodes.clear();
        m_impl->epochs.clear();
    }

    auto lockedArena = m_impl->arena.lock();
    while (detachedBackings != nullptr)
    {
        Impl::BackingRecord* rec = detachedBackings;
        detachedBackings = rec->nextLive;
        rec->prevLive = nullptr;
        rec->nextLive = nullptr;

        GraphicsAllocationRef refToRelease = std::move(rec->blockRef);
        const GraphicsAllocationId allocId = rec->allocationId;
        const std::uint64_t pinEpoch = rec->pinEpoch;
        rec->readOnlyMap.reset();
        delete rec;

        if (lockedArena)
        {
            (void)graphics_backend_detail::SharedArenaAccess::brokerUpdatePin(
                lockedArena,
                m_impl->brokerId,
                allocId,
                pinEpoch,
                false,
                false,
                true,
                std::move(refToRelease));
        }
    }
    m_impl->drainCreditAdjustments(lockedArena);
}
