#include "backend/GraphicsSharedBroker.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/ManagedArenaBlock.h"
#include "engine/GraphicsFrame.h"
#include "engine/GraphicsFrameBuilder.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <mutex>
#include <new>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace {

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

struct PeerEpochHash
{
    [[nodiscard]] std::size_t operator()(const PeerEpochKey& key) const noexcept
    {
        const std::size_t h1 = std::hash<GraphicsPeerId>{}(key.peerId);
        const std::size_t h2 = std::hash<GraphicsConnectionEpoch>{}(key.epoch);
        return h1 ^ (h2 * 0x9e3779b97f4a7c15ULL + 0x517cc1b727220a95ULL + (h1 << 6U) + (h1 >> 2U));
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

class LeaseSpanCollector final
{
public:
    std::vector<const GraphicsAllocation*> allocations;

    template <typename T>
    void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t)
    {
        if (span.empty()) return;
        const GraphicsAllocation* ptr = span.allocation().get();
        if (ptr == nullptr) return;
        if (std::find(allocations.begin(), allocations.end(), ptr) == allocations.end())
        {
            allocations.push_back(ptr);
        }
    }
};

} // namespace

// ---------------------------------------------------------------------------
// GraphicsSharedCreditWallet
// ---------------------------------------------------------------------------

struct GraphicsSharedCreditWallet::Impl final
{
    struct CreditEntry
    {
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        GraphicsAllocationRef backing;
    };

    struct ClassBucket
    {
        GraphicsBackingClass spec;
        std::vector<CreditEntry> freeCredits;
    };

    struct ReservedRecord
    {
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
    };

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
        for (const auto& cls : classes)
        {
            if (isValidBackingClass(cls))
            {
                buckets.push_back(ClassBucket{cls, {}});
            }
        }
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

    const GraphicsPeerId peerId = 0;
    const GraphicsConnectionEpoch epoch = 0;
    const std::uint64_t domainId = 0;
    CreditRequestCallback requestCallback;

    mutable std::mutex mutex;
    bool shuttingDown = false;
    std::size_t asyncRequests = 0;
    std::vector<ClassBucket> buckets;
    std::unordered_map<const GraphicsAllocation*, ReservedRecord> reservedByAlloc;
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
        if (bytes == 0U || !isPowerOfTwo(alignment))
        {
            return GraphicsFrameError::InvalidInput;
        }
        auto impl = m_impl;
        if (!impl) return GraphicsFrameError::Disconnected;

        GraphicsSharedCreditWallet::CreditRequestCallback callback;
        GraphicsPeerId peer = 0;
        GraphicsConnectionEpoch epoch = 0;
        {
            std::lock_guard<std::mutex> lock(impl->mutex);
            if (impl->shuttingDown) return GraphicsFrameError::Disconnected;

            const std::size_t bucketIndex = impl->findFittingBucketLocked(bytes, alignment);
            if (bucketIndex >= impl->buckets.size())
            {
                return GraphicsFrameError::Capacity;
            }

            auto& bucket = impl->buckets[bucketIndex];
            if (!bucket.freeCredits.empty())
            {
                auto credit = std::move(bucket.freeCredits.back());
                bucket.freeCredits.pop_back();
                const GraphicsAllocation* key = credit.backing.get();
                if (key == nullptr || credit.backing->state() != GraphicsAllocationState::Writable
                    || credit.backing->capacity() < bytes)
                {
                    return GraphicsFrameError::Allocation;
                }
                impl->reservedByAlloc[key] = GraphicsSharedCreditWallet::Impl::ReservedRecord{
                    credit.allocationId, credit.leaseId, credit.generation};
                return GraphicsAllocationSlice{std::move(credit.backing), 0U, bytes};
            }

            if (impl->requestCallback)
            {
                ++impl->asyncRequests;
                callback = impl->requestCallback;
                peer = impl->peerId;
                epoch = impl->epoch;
            }
        }

        if (callback)
        {
            callback(peer, epoch, bytes, alignment);
        }
        return GraphicsFrameError::Capacity;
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

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return false;

    const std::size_t bucketIndex = m_impl->findFittingBucketLocked(grant.classBytes, grant.alignment);
    if (bucketIndex >= m_impl->buckets.size()) return false;

    auto& bucket = m_impl->buckets[bucketIndex];
    if (bucket.spec.bytes != grant.classBytes || bucket.spec.alignment != grant.alignment)
    {
        return false;
    }
    if (bucket.freeCredits.size() >= bucket.spec.slotCount)
    {
        return false;
    }
    bucket.freeCredits.push_back(Impl::CreditEntry{
        grant.allocationId,
        grant.leaseId,
        grant.generation,
        std::move(writableBacking)
    });
    return true;
}

std::size_t GraphicsSharedCreditWallet::availableCredits() const noexcept
{
    if (!m_impl) return 0U;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    const std::size_t idx = m_impl->findFittingBucketLocked(bytes, alignment);
    return idx < m_impl->buckets.size() ? m_impl->buckets[idx].freeCredits.size() : 0U;
}

std::size_t GraphicsSharedCreditWallet::asyncRequestCount() const noexcept
{
    if (!m_impl) return 0U;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->asyncRequests;
}

std::vector<GraphicsSubmittedLease> GraphicsSharedCreditWallet::takeSubmittedLeases(const GraphicsFrame& frame)
{
    std::vector<GraphicsSubmittedLease> out;
    if (!m_impl) return out;
    LeaseSpanCollector collector;
    graphics_frame_detail::forEachSpan(frame, collector);

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    for (const GraphicsAllocation* alloc : collector.allocations)
    {
        const auto it = m_impl->reservedByAlloc.find(alloc);
        if (it != m_impl->reservedByAlloc.end())
        {
            out.push_back(GraphicsSubmittedLease{
                it->second.allocationId, it->second.leaseId, it->second.generation});
            m_impl->reservedByAlloc.erase(it);
        }
    }
    return out;
}

void GraphicsSharedCreditWallet::shutdown() noexcept
{
    if (!m_impl) return;
    std::vector<Impl::CreditEntry> toDrop;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->shuttingDown = true;
        for (auto& bucket : m_impl->buckets)
        {
            for (auto& entry : bucket.freeCredits)
            {
                toDrop.push_back(std::move(entry));
            }
            bucket.freeCredits.clear();
        }
        m_impl->reservedByAlloc.clear();
    }
    toDrop.clear();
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
        Published = 2,
        Released = 3,
        Quarantined = 4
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
        std::vector<ClassSlotState> classes;
    };

    struct BackingRecord
    {
        GraphicsAllocationId allocationId = 0;
        std::uint64_t producerId = 0;
        std::size_t classBytes = 0;
        std::size_t classAlignment = 0;
        GraphicsSharedAllocation* block = nullptr;
        GraphicsBackingState state = GraphicsBackingState::Installed;
        std::uint32_t generation = 0;
        std::uint64_t lastArenaSeq = 0;
        bool localRefsActive = false;
        std::size_t localViewPins = 0;
        bool countsAsInFlightSlot = false;
        bool countsAsGrantedCredit = false;
        GraphicsPeerId slotOwnerPeerId = 0;
        GraphicsConnectionEpoch slotOwnerEpoch = 0;

        GraphicsLeaseId activeWriterLeaseId = 0;
        GraphicsPeerId activeWriterPeerId = 0;
        GraphicsConnectionEpoch activeWriterEpoch = 0;
        std::vector<GraphicsLeaseId> activeReaderLeases;

        std::vector<PeerEpochKey> installedWriterPeers;
        std::vector<PeerEpochKey> installedReaderPeers;
        std::vector<PeerEpochKey> quarantineEpochs;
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

    struct LocalViewPinGuard final
    {
        LocalViewPinGuard(
            std::weak_ptr<Impl> brokerRef,
            const GraphicsAllocationId id,
            const std::uint32_t gen) noexcept
            : broker(std::move(brokerRef)), allocationId(id), generation(gen)
        {
        }
        LocalViewPinGuard(const LocalViewPinGuard&) = delete;
        LocalViewPinGuard& operator=(const LocalViewPinGuard&) = delete;

        std::weak_ptr<Impl> broker;
        GraphicsAllocationId allocationId = 0;
        std::uint32_t generation = 0;

        ~LocalViewPinGuard()
        {
            if (auto locked = broker.lock())
            {
                locked->releaseLocalViewPin(allocationId, generation);
            }
        }
    };

    explicit Impl(std::weak_ptr<graphics_backend_detail::ManagedArena> arenaRef) noexcept
        : arena(std::move(arenaRef))
    {
    }

    ~Impl() override = default;

    void onArenaBackingEvent(
        const std::uint64_t allocationId,
        const graphics_backend_detail::BrokerArenaEventKind kind,
        const std::uint64_t arenaSeq) noexcept override
    {
        std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (shuttingDown) return;
            const auto it = backings.find(allocationId);
            if (it == backings.end()) return;
            BackingRecord& backing = it->second;
            if (arenaSeq <= backing.lastArenaSeq) return;
            backing.lastArenaSeq = arenaSeq;

            if (kind == graphics_backend_detail::BrokerArenaEventKind::LocalRefsReleasedWhilePinned)
            {
                backing.localRefsActive = false;
            }
            else if (kind == graphics_backend_detail::BrokerArenaEventKind::BecameIdle)
            {
                backing.localRefsActive = false;
                releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
                backing.state = GraphicsBackingState::Idle;
                backing.activeWriterLeaseId = 0;
                backing.activeWriterPeerId = 0;
                backing.activeWriterEpoch = 0;
            }
            else if (kind == graphics_backend_detail::BrokerArenaEventKind::Freed)
            {
                backing.localRefsActive = false;
                releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
                backing.state = GraphicsBackingState::Freed;
                backing.block = nullptr;
                backings.erase(it);
            }
        }
        applyCreditAdjustments(creditAdjustments);
    }

    void releaseLocalViewPin(const GraphicsAllocationId allocationId, const std::uint32_t /*gen*/) noexcept
    {
        std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
        std::lock_guard<std::mutex> lock(mutex);
        if (shuttingDown) return;
        const auto it = backings.find(allocationId);
        if (it == backings.end()) return;
        BackingRecord& backing = it->second;
        if (backing.localViewPins > 0U) --backing.localViewPins;

        const bool stillPinned = computeDesiredPinnedLocked(backing);
        if (!stillPinned && !backing.localRefsActive && backing.block != nullptr)
        {
            if (auto lockedArena = arena.lock())
            {
                std::uint64_t newSeq = 0;
                const auto outcome = graphics_backend_detail::SharedArenaAccess::brokerUpdatePin(
                    lockedArena, backing.block, false,
                    backing.state == GraphicsBackingState::Retiring,
                    backing.state == GraphicsBackingState::Retiring, newSeq);
                if (newSeq > backing.lastArenaSeq)
                {
                    backing.lastArenaSeq = newSeq;
                    if (outcome == graphics_backend_detail::BrokerPinOutcome::Idle)
                    {
                        releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
                        backing.state = GraphicsBackingState::Idle;
                    }
                    else if (outcome == graphics_backend_detail::BrokerPinOutcome::Freed)
                    {
                        releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
                        backing.state = GraphicsBackingState::Freed;
                        backing.block = nullptr;
                        backings.erase(it);
                    }
                }
            }
        }
        applyCreditAdjustments(creditAdjustments);
    }

    [[nodiscard]] std::size_t findClassIndexLocked(
        const PeerEpochSession& session, const std::size_t bytes, const std::size_t alignment) const noexcept
    {
        for (std::size_t i = 0; i < session.classes.size(); ++i)
        {
            if (session.classes[i].spec.bytes >= bytes && session.classes[i].spec.alignment >= alignment)
            {
                return i;
            }
        }
        return session.classes.size();
    }

    [[nodiscard]] static bool computeDesiredPinnedLocked(const BackingRecord& backing) noexcept
    {
        if (backing.state == GraphicsBackingState::Installed
            || backing.state == GraphicsBackingState::Granted
            || backing.state == GraphicsBackingState::Published)
        {
            return true;
        }
        if (backing.state == GraphicsBackingState::Shared)
        {
            return !backing.activeReaderLeases.empty() || backing.localViewPins > 0U;
        }
        if (backing.state == GraphicsBackingState::Retiring)
        {
            return !backing.quarantineEpochs.empty()
                || !backing.activeReaderLeases.empty()
                || backing.localViewPins > 0U;
        }
        return false;
    }

    void releaseCreditAndSlotCountersLocked(
        BackingRecord& backing,
        std::vector<std::pair<std::uint64_t, std::ptrdiff_t>>& creditAdjustments)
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
            creditAdjustments.emplace_back(backing.producerId, std::ptrdiff_t{-1});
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

    void releaseGrantedCreditOnlyLocked(
        BackingRecord& backing,
        std::vector<std::pair<std::uint64_t, std::ptrdiff_t>>& creditAdjustments)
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
        creditAdjustments.emplace_back(backing.producerId, std::ptrdiff_t{-1});
    }

    void applyCreditAdjustments(const std::vector<std::pair<std::uint64_t, std::ptrdiff_t>>& adjustments) const noexcept
    {
        if (adjustments.empty()) return;
        if (auto lockedArena = arena.lock())
        {
            for (const auto& [pid, delta] : adjustments)
            {
                graphics_backend_detail::SharedArenaAccess::brokerAdjustGrantedCredits(
                    lockedArena, pid, delta);
            }
        }
    }

    [[nodiscard]] GraphicsSharedAllocation* findReusableBackingLocked(
        const PeerEpochSession& session,
        const GraphicsBackingClass& cls,
        const bool requireAlreadyInstalled,
        GraphicsAllocationId& outId,
        GraphicsBackingState& outCurrentState) const noexcept
    {
        const PeerEpochKey key{session.peerId, session.epoch};
        // Prefer an Installed backing already owned by this peer/epoch, then Idle already installed,
        // then any Idle backing of the exact class for this producer.
        for (const auto& [allocId, backing] : backings)
        {
            if (backing.producerId == session.producerId
                && backing.classBytes == cls.bytes
                && backing.classAlignment == cls.alignment
                && backing.state == GraphicsBackingState::Installed
                && backing.slotOwnerPeerId == session.peerId
                && backing.slotOwnerEpoch == session.epoch)
            {
                outId = allocId;
                outCurrentState = backing.state;
                return backing.block;
            }
        }
        for (const auto& [allocId, backing] : backings)
        {
            if (backing.producerId == session.producerId
                && backing.classBytes == cls.bytes
                && backing.classAlignment == cls.alignment
                && backing.state == GraphicsBackingState::Idle
                && containsPeerKey(backing.installedWriterPeers, key))
            {
                outId = allocId;
                outCurrentState = backing.state;
                return backing.block;
            }
        }
        if (requireAlreadyInstalled) return nullptr;
        for (const auto& [allocId, backing] : backings)
        {
            if (backing.producerId == session.producerId
                && backing.classBytes == cls.bytes
                && backing.classAlignment == cls.alignment
                && backing.state == GraphicsBackingState::Idle)
            {
                outId = allocId;
                outCurrentState = backing.state;
                return backing.block;
            }
        }
        return nullptr;
    }

    std::weak_ptr<graphics_backend_detail::ManagedArena> arena;
    mutable std::mutex mutex;
    bool shuttingDown = false;
    GraphicsAllocationId nextAllocationId = 1;
    GraphicsLeaseId nextLeaseId = 1;

    std::unordered_set<GraphicsConnectionEpoch> usedEpochs;
    std::unordered_map<GraphicsConnectionEpoch, PeerEpochSession> epochs;
    std::unordered_map<GraphicsAllocationId, BackingRecord> backings;
    std::unordered_map<GraphicsLeaseId, LeaseRecord> leases;
};

GraphicsSharedBroker::GraphicsSharedBroker(GraphicsEngine& engine)
    : m_impl(std::make_shared<Impl>(graphics_backend_detail::SharedArenaAccess::arenaOf(engine)))
{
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
    if (peerId == 0U || epoch == 0U || classes.empty())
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

    Impl::PeerEpochSession session;
    session.peerId = peerId;
    session.epoch = epoch;
    session.producerId = producerId;
    session.isWriter = true;
    session.status = Impl::EpochStatus::Active;
    session.classes.reserve(classes.size());
    for (const auto& cls : classes)
    {
        session.classes.push_back(Impl::ClassSlotState{cls, 0U, 0U});
    }

    m_impl->usedEpochs.insert(epoch);
    m_impl->epochs.emplace(epoch, std::move(session));
    return {};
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
    return {};
}

GraphicsBrokerResult<GraphicsAllocationId> GraphicsSharedBroker::installBacking(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t requestedBytes,
    const std::size_t alignment)
{
    if (peerId == 0U || epoch == 0U || requestedBytes == 0U || !isPowerOfTwo(alignment))
    {
        return GraphicsLeaseError::InvalidInput;
    }

    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
    GraphicsAllocationId resultId = 0;

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
        Impl::PeerEpochSession& session = epIt->second;
        if (session.peerId != peerId) return GraphicsLeaseError::WrongPeer;
        if (!session.isWriter) return GraphicsLeaseError::InvalidInput;
        if (session.status != Impl::EpochStatus::Active) return GraphicsLeaseError::Disconnected;

        const std::size_t classIdx = m_impl->findClassIndexLocked(session, requestedBytes, alignment);
        if (classIdx >= session.classes.size()) return GraphicsLeaseError::Capacity;
        Impl::ClassSlotState& clsState = session.classes[classIdx];
        if (clsState.inFlightSlots >= clsState.spec.slotCount) return GraphicsLeaseError::Capacity;

        const GraphicsAllocationId newAllocId = m_impl->nextAllocationId++;
        auto allocRes = graphics_backend_detail::SharedArenaAccess::brokerAllocateShared(
            lockedArena, session.producerId, clsState.spec.bytes, clsState.spec.alignment,
            newAllocId, m_impl, false);
        if (!allocRes)
        {
            switch (allocRes.error())
            {
            case GraphicsFrameError::Capacity: return GraphicsLeaseError::Capacity;
            case GraphicsFrameError::Disconnected: return GraphicsLeaseError::Disconnected;
            case GraphicsFrameError::InvalidInput: return GraphicsLeaseError::InvalidInput;
            default: return GraphicsLeaseError::Allocation;
            }
        }

        auto allocVal = std::move(allocRes).value();
        Impl::BackingRecord record;
        record.allocationId = newAllocId;
        record.producerId = session.producerId;
        record.classBytes = clsState.spec.bytes;
        record.classAlignment = clsState.spec.alignment;
        record.block = allocVal.block;
        record.state = GraphicsBackingState::Installed;
        record.generation = allocVal.block->generation();
        record.lastArenaSeq = allocVal.arenaSeq;
        record.localRefsActive = false;
        record.countsAsInFlightSlot = true;
        record.countsAsGrantedCredit = true;
        record.slotOwnerPeerId = peerId;
        record.slotOwnerEpoch = epoch;
        record.installedWriterPeers.push_back(PeerEpochKey{peerId, epoch});

        ++clsState.inFlightSlots;
        ++clsState.heldCredits;
        creditAdjustments.emplace_back(session.producerId, std::ptrdiff_t{1});

        m_impl->backings.emplace(newAllocId, std::move(record));
        resultId = newAllocId;
    }

    m_impl->applyCreditAdjustments(creditAdjustments);
    return resultId;
}

GraphicsBrokerResult<GraphicsWriterGrant> GraphicsSharedBroker::grantWriter(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t requestedBytes,
    const std::size_t alignment)
{
    if (peerId == 0U || epoch == 0U || requestedBytes == 0U || !isPowerOfTwo(alignment))
    {
        return GraphicsLeaseError::InvalidInput;
    }

    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
    GraphicsWriterGrant grant;

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto epIt = m_impl->epochs.find(epoch);
        if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
        Impl::PeerEpochSession& session = epIt->second;
        if (session.peerId != peerId) return GraphicsLeaseError::WrongPeer;
        if (!session.isWriter) return GraphicsLeaseError::InvalidInput;
        if (session.status != Impl::EpochStatus::Active) return GraphicsLeaseError::Disconnected;

        const std::size_t classIdx = m_impl->findClassIndexLocked(session, requestedBytes, alignment);
        if (classIdx >= session.classes.size()) return GraphicsLeaseError::Capacity;
        Impl::ClassSlotState& clsState = session.classes[classIdx];

        GraphicsAllocationId candidateId = 0;
        GraphicsBackingState candidateState = GraphicsBackingState::Freed;
        GraphicsSharedAllocation* reusableBlock = m_impl->findReusableBackingLocked(
            session, clsState.spec, false, candidateId, candidateState);

        if (reusableBlock != nullptr && candidateState == GraphicsBackingState::Installed)
        {
            Impl::BackingRecord& backing = m_impl->backings.at(candidateId);
            if (backing.activeWriterEpoch != 0U && backing.activeWriterEpoch != epoch)
            {
                return GraphicsLeaseError::WriterEpochConflict;
            }
            const GraphicsLeaseId leaseId = m_impl->nextLeaseId++;
            backing.state = GraphicsBackingState::Granted;
            backing.activeWriterLeaseId = leaseId;
            backing.activeWriterPeerId = peerId;
            backing.activeWriterEpoch = epoch;

            m_impl->leases.emplace(leaseId, Impl::LeaseRecord{
                leaseId, backing.allocationId, backing.generation, peerId, epoch,
                GraphicsLeaseRole::Writer, Impl::LeaseStatus::Active});

            grant.allocationId = backing.allocationId;
            grant.leaseId = leaseId;
            grant.generation = backing.generation;
            grant.peerId = peerId;
            grant.epoch = epoch;
            grant.classBytes = backing.classBytes;
            grant.alignment = backing.classAlignment;
            grant.mappedBytes = backing.block->mappedBytes();
            grant.payloadOffset = backing.block->payloadOffset();
            grant.needsInstall = false;
            return grant;
        }

        if (clsState.inFlightSlots >= clsState.spec.slotCount)
        {
            return GraphicsLeaseError::Capacity;
        }

        if (reusableBlock != nullptr && candidateState == GraphicsBackingState::Idle)
        {
            auto regrantRes = graphics_backend_detail::SharedArenaAccess::brokerRegrantIdle(
                lockedArena, reusableBlock, false);
            if (regrantRes)
            {
                auto regrantVal = std::move(regrantRes).value();
                Impl::BackingRecord& backing = m_impl->backings.at(candidateId);
                const PeerEpochKey key{peerId, epoch};
                const bool alreadyInstalled = containsPeerKey(backing.installedWriterPeers, key);
                if (!alreadyInstalled) addUniquePeerKey(backing.installedWriterPeers, key);

                const GraphicsLeaseId leaseId = m_impl->nextLeaseId++;
                backing.state = GraphicsBackingState::Granted;
                backing.generation = regrantVal.block->generation();
                backing.lastArenaSeq = regrantVal.arenaSeq;
                backing.localRefsActive = false;
                backing.countsAsInFlightSlot = true;
                backing.countsAsGrantedCredit = true;
                backing.slotOwnerPeerId = peerId;
                backing.slotOwnerEpoch = epoch;
                backing.activeWriterLeaseId = leaseId;
                backing.activeWriterPeerId = peerId;
                backing.activeWriterEpoch = epoch;

                ++clsState.inFlightSlots;
                ++clsState.heldCredits;
                creditAdjustments.emplace_back(session.producerId, std::ptrdiff_t{1});

                m_impl->leases.emplace(leaseId, Impl::LeaseRecord{
                    leaseId, backing.allocationId, backing.generation, peerId, epoch,
                    GraphicsLeaseRole::Writer, Impl::LeaseStatus::Active});

                grant.allocationId = backing.allocationId;
                grant.leaseId = leaseId;
                grant.generation = backing.generation;
                grant.peerId = peerId;
                grant.epoch = epoch;
                grant.classBytes = backing.classBytes;
                grant.alignment = backing.classAlignment;
                grant.mappedBytes = backing.block->mappedBytes();
                grant.payloadOffset = backing.block->payloadOffset();
                grant.needsInstall = !alreadyInstalled;
            }
            else if (regrantRes.error() == GraphicsFrameError::Disconnected)
            {
                return GraphicsLeaseError::Disconnected;
            }
        }

        if (grant.leaseId == 0U)
        {
            const GraphicsAllocationId newAllocId = m_impl->nextAllocationId++;
            auto allocRes = graphics_backend_detail::SharedArenaAccess::brokerAllocateShared(
                lockedArena, session.producerId, clsState.spec.bytes, clsState.spec.alignment,
                newAllocId, m_impl, false);
            if (!allocRes)
            {
                switch (allocRes.error())
                {
                case GraphicsFrameError::Capacity: return GraphicsLeaseError::Capacity;
                case GraphicsFrameError::Disconnected: return GraphicsLeaseError::Disconnected;
                case GraphicsFrameError::InvalidInput: return GraphicsLeaseError::InvalidInput;
                default: return GraphicsLeaseError::Allocation;
                }
            }

            auto allocVal = std::move(allocRes).value();
            const GraphicsLeaseId leaseId = m_impl->nextLeaseId++;

            Impl::BackingRecord record;
            record.allocationId = newAllocId;
            record.producerId = session.producerId;
            record.classBytes = clsState.spec.bytes;
            record.classAlignment = clsState.spec.alignment;
            record.block = allocVal.block;
            record.state = GraphicsBackingState::Granted;
            record.generation = allocVal.block->generation();
            record.lastArenaSeq = allocVal.arenaSeq;
            record.localRefsActive = false;
            record.countsAsInFlightSlot = true;
            record.countsAsGrantedCredit = true;
            record.slotOwnerPeerId = peerId;
            record.slotOwnerEpoch = epoch;
            record.activeWriterLeaseId = leaseId;
            record.activeWriterPeerId = peerId;
            record.activeWriterEpoch = epoch;
            record.installedWriterPeers.push_back(PeerEpochKey{peerId, epoch});

            ++clsState.inFlightSlots;
            ++clsState.heldCredits;
            creditAdjustments.emplace_back(session.producerId, std::ptrdiff_t{1});

            m_impl->leases.emplace(leaseId, Impl::LeaseRecord{
                leaseId, newAllocId, record.generation, peerId, epoch,
                GraphicsLeaseRole::Writer, Impl::LeaseStatus::Active});

            grant.allocationId = newAllocId;
            grant.leaseId = leaseId;
            grant.generation = record.generation;
            grant.peerId = peerId;
            grant.epoch = epoch;
            grant.classBytes = record.classBytes;
            grant.alignment = record.classAlignment;
            grant.mappedBytes = record.block->mappedBytes();
            grant.payloadOffset = record.block->payloadOffset();
            grant.needsInstall = true;

            m_impl->backings.emplace(newAllocId, std::move(record));
        }
    }

    m_impl->applyCreditAdjustments(creditAdjustments);
    return grant;
}

GraphicsBrokerResult<std::size_t> GraphicsSharedBroker::grantWriterCredits(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t requestedBytes,
    const std::size_t alignment,
    const std::size_t maxToGrant,
    std::vector<GraphicsWriterGrant>& outGrants)
{
    std::size_t granted = 0;
    for (std::size_t i = 0; i < maxToGrant; ++i)
    {
        auto res = grantWriter(peerId, epoch, requestedBytes, alignment);
        if (!res)
        {
            if (granted == 0U) return res.error();
            break;
        }
        outGrants.push_back(std::move(res).value());
        ++granted;
    }
    return granted;
}

GraphicsBrokerResult<GraphicsWriterGrant> GraphicsSharedBroker::deliverWriterCredit(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t requestedBytes,
    const std::size_t alignment,
    GraphicsSharedCreditWallet& wallet)
{
    auto grantRes = grantWriter(peerId, epoch, requestedBytes, alignment);
    if (!grantRes) return grantRes.error();
    GraphicsWriterGrant grant = std::move(grantRes).value();

    auto allocRes = acquireWritableAllocation(grant.leaseId, grant.generation);
    if (!allocRes)
    {
        (void)releaseLease(grant.leaseId, grant.generation, peerId, epoch);
        return allocRes.error();
    }
    if (!wallet.depositCredit(grant, std::move(allocRes).value()))
    {
        (void)releaseLease(grant.leaseId, grant.generation, peerId, epoch);
        return GraphicsLeaseError::InvalidInput;
    }
    return grant;
}

GraphicsBrokerResult<Ipc::RegionDescriptor> GraphicsSharedBroker::borrowWritableDescriptor(
    const GraphicsAllocationId allocationId,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch) const
{
    if (allocationId == 0U || peerId == 0U || epoch == 0U) return GraphicsLeaseError::InvalidInput;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
    if (!m_impl->arena.lock()) return GraphicsLeaseError::Disconnected;

    const auto it = m_impl->backings.find(allocationId);
    if (it == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    const Impl::BackingRecord& backing = it->second;
    if (backing.block == nullptr || !backing.block->sharedRegion()) return GraphicsLeaseError::InvalidState;
    if (!containsPeerKey(backing.installedWriterPeers, PeerEpochKey{peerId, epoch}))
    {
        return GraphicsLeaseError::WrongPeer;
    }
    const auto& desc = backing.block->sharedRegion()->descriptor();
    if (!desc.valid()) return GraphicsLeaseError::Allocation;
    return Ipc::RegionDescriptor::borrow(desc.native(), desc.sizeBytes());
}

GraphicsBrokerResult<Ipc::RegionDescriptor> GraphicsSharedBroker::exportReadOnlyDescriptor(
    const GraphicsAllocationId allocationId, const std::uint32_t expectedGeneration) const
{
    if (allocationId == 0U || expectedGeneration == 0U) return GraphicsLeaseError::InvalidInput;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
    if (!m_impl->arena.lock()) return GraphicsLeaseError::Disconnected;

    const auto it = m_impl->backings.find(allocationId);
    if (it == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    const Impl::BackingRecord& backing = it->second;
    if (backing.state != GraphicsBackingState::Published
        && backing.state != GraphicsBackingState::Shared)
    {
        return GraphicsLeaseError::InvalidState;
    }
    if (backing.generation != expectedGeneration || backing.block == nullptr
        || backing.block->loadPublishedGeneration() != expectedGeneration)
    {
        return GraphicsLeaseError::StaleGeneration;
    }
    auto desc = backing.block->exportReadOnlyDescriptor();
    if (!desc.valid()) return GraphicsLeaseError::Allocation;
    return desc;
}

GraphicsBrokerResult<GraphicsWritableView> GraphicsSharedBroker::writableView(
    const GraphicsLeaseId writerLeaseId, const std::uint32_t expectedGeneration)
{
    auto allocRes = acquireWritableAllocation(writerLeaseId, expectedGeneration);
    if (!allocRes) return allocRes.error();
    GraphicsAllocationRef ref = std::move(allocRes).value();
    auto* writablePtr = const_cast<std::byte*>(ref->base());
    const std::size_t cap = ref->capacity();
    return GraphicsWritableView{std::move(ref), writablePtr, cap};
}

GraphicsBrokerResult<GraphicsAllocationRef> GraphicsSharedBroker::acquireWritableAllocation(
    const GraphicsLeaseId writerLeaseId, const std::uint32_t expectedGeneration)
{
    if (writerLeaseId == 0U || expectedGeneration == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

    const auto lIt = m_impl->leases.find(writerLeaseId);
    if (lIt == m_impl->leases.end()) return GraphicsLeaseError::UnknownLease;
    const Impl::LeaseRecord& lease = lIt->second;
    if (lease.role != GraphicsLeaseRole::Writer) return GraphicsLeaseError::InvalidInput;
    if (lease.status == Impl::LeaseStatus::Released || lease.status == Impl::LeaseStatus::Published)
    {
        return GraphicsLeaseError::AlreadyReleased;
    }
    if (lease.status != Impl::LeaseStatus::Active) return GraphicsLeaseError::InvalidState;
    if (lease.generation != expectedGeneration) return GraphicsLeaseError::StaleGeneration;

    const auto bIt = m_impl->backings.find(lease.allocationId);
    if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    Impl::BackingRecord& backing = bIt->second;
    if (backing.state != GraphicsBackingState::Granted || backing.block == nullptr)
    {
        return GraphicsLeaseError::InvalidState;
    }

    auto refRes = graphics_backend_detail::SharedArenaAccess::brokerAcquireWritableRef(
        lockedArena, backing.block);
    if (!refRes) return GraphicsLeaseError::InvalidState;
    backing.localRefsActive = true;
    return std::move(refRes).value();
}

GraphicsBrokerResult<void> GraphicsSharedBroker::publish(
    const GraphicsLeaseId writerLeaseId,
    const std::uint32_t generation,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch)
{
    if (writerLeaseId == 0U || generation == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto lIt = m_impl->leases.find(writerLeaseId);
        if (lIt == m_impl->leases.end()) return GraphicsLeaseError::UnknownLease;
        Impl::LeaseRecord& lease = lIt->second;
        if (lease.role != GraphicsLeaseRole::Writer) return GraphicsLeaseError::InvalidInput;
        if (lease.status == Impl::LeaseStatus::Released || lease.status == Impl::LeaseStatus::Published)
        {
            return GraphicsLeaseError::AlreadyReleased;
        }
        if (lease.status == Impl::LeaseStatus::Quarantined) return GraphicsLeaseError::WrongEpoch;
        if (lease.generation != generation) return GraphicsLeaseError::StaleGeneration;
        if (peerId != 0U && lease.peerId != peerId) return GraphicsLeaseError::WrongPeer;
        if (epoch != 0U && lease.epoch != epoch) return GraphicsLeaseError::WrongEpoch;

        const auto epIt = m_impl->epochs.find(lease.epoch);
        if (epIt == m_impl->epochs.end() || epIt->second.status != Impl::EpochStatus::Active)
        {
            return GraphicsLeaseError::WrongEpoch;
        }

        const auto bIt = m_impl->backings.find(lease.allocationId);
        if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
        Impl::BackingRecord& backing = bIt->second;
        if (backing.state != GraphicsBackingState::Granted || backing.block == nullptr
            || backing.activeWriterLeaseId != writerLeaseId)
        {
            return GraphicsLeaseError::InvalidState;
        }
        if (backing.generation != generation) return GraphicsLeaseError::StaleGeneration;

        if (backing.block->state() == GraphicsAllocationState::Writable)
        {
            backing.block->publishFromBroker();
        }
        if (backing.block->state() != GraphicsAllocationState::Published
            || backing.block->loadPublishedGeneration() != generation)
        {
            return GraphicsLeaseError::InvalidState;
        }

        lease.status = Impl::LeaseStatus::Published;
        backing.state = GraphicsBackingState::Published;
        backing.activeWriterLeaseId = 0;
        backing.activeWriterPeerId = 0;
        backing.activeWriterEpoch = 0;
        m_impl->releaseGrantedCreditOnlyLocked(backing, creditAdjustments);
    }

    m_impl->applyCreditAdjustments(creditAdjustments);
    return {};
}

GraphicsBrokerResult<void> GraphicsSharedBroker::releasePublished(
    const GraphicsAllocationId allocationId, const std::uint32_t expectedGeneration)
{
    if (allocationId == 0U || expectedGeneration == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;
    const auto it = m_impl->backings.find(allocationId);
    if (it == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    Impl::BackingRecord& backing = it->second;
    if (backing.state != GraphicsBackingState::Published) return GraphicsLeaseError::InvalidState;
    if (backing.generation != expectedGeneration) return GraphicsLeaseError::StaleGeneration;

    backing.state = GraphicsBackingState::Shared;
    const bool updatePinned = (backing.localViewPins > 0U || !backing.activeReaderLeases.empty());
    if (backing.block != nullptr)
    {
        std::uint64_t newSeq = 0;
        const auto outcome = graphics_backend_detail::SharedArenaAccess::brokerUpdatePin(
            lockedArena, backing.block, updatePinned, false, false, newSeq);
        if (newSeq > backing.lastArenaSeq)
        {
            backing.lastArenaSeq = newSeq;
            if (outcome == graphics_backend_detail::BrokerPinOutcome::Idle)
            {
                m_impl->releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
                backing.state = GraphicsBackingState::Idle;
            }
            else if (outcome == graphics_backend_detail::BrokerPinOutcome::Freed)
            {
                m_impl->releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
                backing.state = GraphicsBackingState::Freed;
                backing.block = nullptr;
                m_impl->backings.erase(it);
            }
        }
    }
    m_impl->applyCreditAdjustments(creditAdjustments);
    return {};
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
    if (!m_impl->arena.lock()) return GraphicsLeaseError::Disconnected;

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
        epIt = m_impl->epochs.emplace(readerEpoch, std::move(readerSession)).first;
    }

    const auto bIt = m_impl->backings.find(allocationId);
    if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    Impl::BackingRecord& backing = bIt->second;
    if (backing.state != GraphicsBackingState::Published
        && backing.state != GraphicsBackingState::Shared)
    {
        return GraphicsLeaseError::InvalidState;
    }
    if (backing.generation != expectedGeneration || backing.block == nullptr
        || backing.block->loadPublishedGeneration() != expectedGeneration)
    {
        return GraphicsLeaseError::StaleGeneration;
    }

    const PeerEpochKey readerKey{readerPeerId, readerEpoch};
    const bool alreadyInstalled = containsPeerKey(backing.installedReaderPeers, readerKey);
    if (!alreadyInstalled) addUniquePeerKey(backing.installedReaderPeers, readerKey);

    const GraphicsLeaseId leaseId = m_impl->nextLeaseId++;
    backing.state = GraphicsBackingState::Shared;
    backing.activeReaderLeases.push_back(leaseId);

    m_impl->leases.emplace(leaseId, Impl::LeaseRecord{
        leaseId, allocationId, expectedGeneration, readerPeerId, readerEpoch,
        GraphicsLeaseRole::Reader, Impl::LeaseStatus::Active});

    GraphicsReaderLease out;
    out.leaseId = leaseId;
    out.allocationId = allocationId;
    out.generation = expectedGeneration;
    out.peerId = readerPeerId;
    out.epoch = readerEpoch;
    out.mappedBytes = backing.block->mappedBytes();
    out.payloadOffset = backing.block->payloadOffset();
    out.payloadCapacity = backing.block->capacity();
    out.alignment = backing.block->payloadAlignment();
    out.needsInstall = !alreadyInstalled;
    return out;
}

GraphicsBrokerResult<GraphicsAllocationRef> GraphicsSharedBroker::createLocalReaderView(
    const GraphicsAllocationId allocationId, const std::uint32_t expectedGeneration)
{
    if (allocationId == 0U || expectedGeneration == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    Ipc::RegionDescriptor descriptor;
    std::size_t mappedBytes = 0;
    std::size_t payloadOffset = 0;
    std::size_t payloadCapacity = 0;
    std::size_t alignment = 0;
    std::shared_ptr<Impl::LocalViewPinGuard> pinGuard;

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

        const auto bIt = m_impl->backings.find(allocationId);
        if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
        Impl::BackingRecord& backing = bIt->second;
        if (backing.state != GraphicsBackingState::Published
            && backing.state != GraphicsBackingState::Shared)
        {
            return GraphicsLeaseError::InvalidState;
        }
        if (backing.generation != expectedGeneration || backing.block == nullptr
            || backing.block->loadPublishedGeneration() != expectedGeneration)
        {
            return GraphicsLeaseError::StaleGeneration;
        }

        descriptor = backing.block->exportReadOnlyDescriptor();
        if (!descriptor.valid()) return GraphicsLeaseError::Allocation;
        mappedBytes = backing.block->mappedBytes();
        payloadOffset = backing.block->payloadOffset();
        payloadCapacity = backing.block->capacity();
        alignment = backing.block->payloadAlignment();

        pinGuard = std::make_shared<Impl::LocalViewPinGuard>(
            m_impl, allocationId, expectedGeneration);
        ++backing.localViewPins;
        if (backing.state == GraphicsBackingState::Published)
        {
            backing.state = GraphicsBackingState::Shared;
        }
    }

    auto viewRes = GraphicsSharedAllocation::openReadOnly(
        std::move(descriptor), mappedBytes, payloadOffset, payloadCapacity, alignment, expectedGeneration);
    if (!viewRes)
    {
        pinGuard.reset();
        switch (viewRes.error())
        {
        case GraphicsFrameError::StaleGeneration: return GraphicsLeaseError::StaleGeneration;
        case GraphicsFrameError::InvalidInput: return GraphicsLeaseError::InvalidInput;
        default: return GraphicsLeaseError::Allocation;
        }
    }

    GraphicsAllocationRef viewRef = std::move(viewRes).value();
    auto* sharedView = static_cast<GraphicsSharedAllocation*>(
        const_cast<GraphicsAllocation*>(viewRef.get()));
    sharedView->setBrokerPin(std::move(pinGuard));
    return viewRef;
}

GraphicsBrokerResult<void> GraphicsSharedBroker::releaseLease(
    const GraphicsLeaseId leaseId,
    const std::uint32_t expectedGeneration,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch)
{
    if (leaseId == 0U || expectedGeneration == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

    const auto lIt = m_impl->leases.find(leaseId);
    if (lIt == m_impl->leases.end()) return GraphicsLeaseError::UnknownLease;
    Impl::LeaseRecord& lease = lIt->second;

    if (lease.status == Impl::LeaseStatus::Released || lease.status == Impl::LeaseStatus::Published)
    {
        return GraphicsLeaseError::AlreadyReleased;
    }
    if (lease.generation != expectedGeneration)
    {
        return GraphicsLeaseError::StaleGeneration;
    }
    if (epoch != 0U && lease.epoch != epoch)
    {
        return GraphicsLeaseError::WrongEpoch;
    }
    if (peerId != 0U && lease.peerId != peerId)
    {
        return GraphicsLeaseError::WrongPeer;
    }
    if (lease.status == Impl::LeaseStatus::Quarantined)
    {
        return GraphicsLeaseError::WrongEpoch;
    }

    const auto epIt = m_impl->epochs.find(lease.epoch);
    if (epIt == m_impl->epochs.end() || epIt->second.status != Impl::EpochStatus::Active)
    {
        return GraphicsLeaseError::WrongEpoch;
    }

    const auto bIt = m_impl->backings.find(lease.allocationId);
    if (bIt == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    Impl::BackingRecord& backing = bIt->second;
    if (backing.generation != expectedGeneration) return GraphicsLeaseError::StaleGeneration;

    lease.status = Impl::LeaseStatus::Released;

    GraphicsSharedAllocation* blockToUpdate = nullptr;
    bool updatePinned = false;
    bool updateQuarantined = false;
    bool updateRetired = false;

    if (lease.role == GraphicsLeaseRole::Writer)
    {
        if (backing.activeWriterLeaseId == leaseId)
        {
            backing.activeWriterLeaseId = 0;
            backing.activeWriterPeerId = 0;
            backing.activeWriterEpoch = 0;
        }
        m_impl->releaseGrantedCreditOnlyLocked(backing, creditAdjustments);
        if (backing.state == GraphicsBackingState::Granted)
        {
            if (backing.block != nullptr)
            {
                blockToUpdate = backing.block;
                updatePinned = false;
                updateQuarantined = false;
                updateRetired = false;
            }
            else
            {
                backing.state = GraphicsBackingState::Idle;
                m_impl->releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
            }
        }
    }
    else
    {
        auto& readerLeases = backing.activeReaderLeases;
        readerLeases.erase(std::remove(readerLeases.begin(), readerLeases.end(), leaseId),
                           readerLeases.end());

        updatePinned = Impl::computeDesiredPinnedLocked(backing);
        if (backing.state == GraphicsBackingState::Shared && !updatePinned && backing.block != nullptr)
        {
            blockToUpdate = backing.block;
            updateQuarantined = false;
            updateRetired = false;
        }
        else if (backing.state == GraphicsBackingState::Retiring && !updatePinned && backing.block != nullptr)
        {
            blockToUpdate = backing.block;
            updateQuarantined = true;
            updateRetired = true;
        }
    }

    if (blockToUpdate != nullptr)
    {
        std::uint64_t newSeq = 0;
        const auto outcome = graphics_backend_detail::SharedArenaAccess::brokerUpdatePin(
            lockedArena, blockToUpdate, updatePinned, updateQuarantined, updateRetired, newSeq);

        if (newSeq > backing.lastArenaSeq)
        {
            backing.lastArenaSeq = newSeq;
            if (outcome == graphics_backend_detail::BrokerPinOutcome::Idle)
            {
                m_impl->releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
                backing.state = GraphicsBackingState::Idle;
            }
            else if (outcome == graphics_backend_detail::BrokerPinOutcome::Freed)
            {
                m_impl->releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
                backing.state = GraphicsBackingState::Freed;
                backing.block = nullptr;
                m_impl->backings.erase(bIt);
            }
        }
    }

    m_impl->applyCreditAdjustments(creditAdjustments);
    return {};
}

GraphicsBrokerResult<void> GraphicsSharedBroker::markEpochDisconnectedUncertain(
    const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch)
{
    if (peerId == 0U || epoch == 0U) return GraphicsLeaseError::InvalidInput;
    auto lockedArena = m_impl->arena.lock();
    if (!lockedArena) return GraphicsLeaseError::Disconnected;

    std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

    const auto epIt = m_impl->epochs.find(epoch);
    if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
    if (epIt->second.peerId != peerId) return GraphicsLeaseError::WrongPeer;
    if (epIt->second.status == Impl::EpochStatus::Dead) return GraphicsLeaseError::WrongEpoch;

    epIt->second.status = Impl::EpochStatus::UncertainDisconnected;
    const PeerEpochKey key{peerId, epoch};

    for (auto& [leaseId, lease] : m_impl->leases)
    {
        (void)leaseId;
        if (lease.epoch == epoch && lease.peerId == peerId && lease.status == Impl::LeaseStatus::Active)
        {
            lease.status = Impl::LeaseStatus::Quarantined;
        }
    }

    for (auto& [allocId, backing] : m_impl->backings)
    {
        (void)allocId;
        bool affectsBacking = false;
        if (backing.activeWriterEpoch == epoch && backing.activeWriterPeerId == peerId)
        {
            affectsBacking = true;
            backing.activeWriterLeaseId = 0;
            backing.activeWriterPeerId = 0;
            backing.activeWriterEpoch = 0;
        }
        for (auto it = backing.activeReaderLeases.begin(); it != backing.activeReaderLeases.end();)
        {
            const auto lIt = m_impl->leases.find(*it);
            if (lIt != m_impl->leases.end() && lIt->second.epoch == epoch && lIt->second.peerId == peerId)
            {
                affectsBacking = true;
                it = backing.activeReaderLeases.erase(it);
            }
            else
            {
                ++it;
            }
        }
        if (containsPeerKey(backing.installedWriterPeers, key))
        {
            affectsBacking = true;
        }

        if (affectsBacking && backing.state != GraphicsBackingState::Freed)
        {
            addUniquePeerKey(backing.quarantineEpochs, key);
            backing.state = GraphicsBackingState::Retiring;
            m_impl->releaseGrantedCreditOnlyLocked(backing, creditAdjustments);
            if (backing.block != nullptr)
            {
                std::uint64_t newSeq = 0;
                (void)graphics_backend_detail::SharedArenaAccess::brokerUpdatePin(
                    lockedArena, backing.block, true, true, true, newSeq);
                if (newSeq > backing.lastArenaSeq)
                {
                    backing.lastArenaSeq = newSeq;
                }
            }
        }
    }

    m_impl->applyCreditAdjustments(creditAdjustments);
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

    std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return GraphicsLeaseError::Disconnected;

    const auto epIt = m_impl->epochs.find(epoch);
    if (epIt == m_impl->epochs.end()) return GraphicsLeaseError::WrongEpoch;
    if (epIt->second.peerId != peerId) return GraphicsLeaseError::WrongPeer;

    epIt->second.status = Impl::EpochStatus::Dead;
    const PeerEpochKey key{peerId, epoch};

    for (auto& [leaseId, lease] : m_impl->leases)
    {
        (void)leaseId;
        if (lease.epoch == epoch && lease.peerId == peerId
            && (lease.status == Impl::LeaseStatus::Active
                || lease.status == Impl::LeaseStatus::Quarantined))
        {
            lease.status = Impl::LeaseStatus::Released;
        }
    }

    for (auto bIt = m_impl->backings.begin(); bIt != m_impl->backings.end();)
    {
        Impl::BackingRecord& backing = bIt->second;
        bool touched = false;
        if (containsPeerKey(backing.quarantineEpochs, key))
        {
            erasePeerKey(backing.quarantineEpochs, key);
            touched = true;
        }
        if (backing.activeWriterEpoch == epoch && backing.activeWriterPeerId == peerId)
        {
            backing.activeWriterLeaseId = 0;
            backing.activeWriterPeerId = 0;
            backing.activeWriterEpoch = 0;
            touched = true;
        }
        for (auto it = backing.activeReaderLeases.begin(); it != backing.activeReaderLeases.end();)
        {
            const auto lIt = m_impl->leases.find(*it);
            if (lIt != m_impl->leases.end() && lIt->second.epoch == epoch && lIt->second.peerId == peerId)
            {
                touched = true;
                it = backing.activeReaderLeases.erase(it);
            }
            else
            {
                ++it;
            }
        }
        if (containsPeerKey(backing.installedWriterPeers, key))
        {
            erasePeerKey(backing.installedWriterPeers, key);
            touched = true;
        }
        if (containsPeerKey(backing.installedReaderPeers, key))
        {
            erasePeerKey(backing.installedReaderPeers, key);
        }

        bool erased = false;
        if (touched && backing.state != GraphicsBackingState::Freed)
        {
            backing.state = GraphicsBackingState::Retiring;
            m_impl->releaseGrantedCreditOnlyLocked(backing, creditAdjustments);
            if (backing.block != nullptr)
            {
                const bool desiredPinned = Impl::computeDesiredPinnedLocked(backing);
                std::uint64_t newSeq = 0;
                const auto outcome = graphics_backend_detail::SharedArenaAccess::brokerUpdatePin(
                    lockedArena, backing.block, desiredPinned, true, true, newSeq);
                if (newSeq > backing.lastArenaSeq)
                {
                    backing.lastArenaSeq = newSeq;
                }
                if (outcome == graphics_backend_detail::BrokerPinOutcome::Freed)
                {
                    m_impl->releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
                    backing.state = GraphicsBackingState::Freed;
                    backing.block = nullptr;
                    bIt = m_impl->backings.erase(bIt);
                    erased = true;
                }
            }
        }
        if (!erased) ++bIt;
    }

    m_impl->applyCreditAdjustments(creditAdjustments);
    return {};
}

GraphicsBrokerResult<GraphicsBackingState> GraphicsSharedBroker::backingState(
    const GraphicsAllocationId allocationId) const
{
    if (allocationId == 0U) return GraphicsLeaseError::InvalidInput;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->backings.find(allocationId);
    if (it == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    return it->second.state;
}

GraphicsBrokerResult<std::uint32_t> GraphicsSharedBroker::backingGeneration(
    const GraphicsAllocationId allocationId) const
{
    if (allocationId == 0U) return GraphicsLeaseError::InvalidInput;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->backings.find(allocationId);
    if (it == m_impl->backings.end()) return GraphicsLeaseError::UnknownBacking;
    return it->second.generation;
}

std::size_t GraphicsSharedBroker::activeLeaseCount(const GraphicsAllocationId allocationId) const
{
    if (allocationId == 0U) return 0U;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->backings.find(allocationId);
    if (it == m_impl->backings.end()) return 0U;
    std::size_t count = it->second.activeReaderLeases.size();
    if (it->second.activeWriterLeaseId != 0U) ++count;
    return count;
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
    for (const auto& [id, backing] : m_impl->backings)
    {
        (void)id;
        if (backing.state == GraphicsBackingState::Retiring) ++count;
    }
    return count;
}

void GraphicsSharedBroker::shutdown() noexcept
{
    if (!m_impl) return;

    std::vector<GraphicsSharedAllocation*> blocksToRetire;
    std::vector<std::pair<std::uint64_t, std::ptrdiff_t>> creditAdjustments;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->shuttingDown) return;
        m_impl->shuttingDown = true;

        blocksToRetire.reserve(m_impl->backings.size());
        for (auto& [allocId, backing] : m_impl->backings)
        {
            (void)allocId;
            m_impl->releaseCreditAndSlotCountersLocked(backing, creditAdjustments);
            if (backing.block != nullptr)
            {
                blocksToRetire.push_back(backing.block);
                backing.block = nullptr;
            }
            backing.state = GraphicsBackingState::Freed;
        }
        m_impl->backings.clear();
        m_impl->leases.clear();
        m_impl->epochs.clear();
    }

    if (auto lockedArena = m_impl->arena.lock())
    {
        for (GraphicsSharedAllocation* block : blocksToRetire)
        {
            std::uint64_t seq = 0;
            (void)graphics_backend_detail::SharedArenaAccess::brokerUpdatePin(
                lockedArena, block, false, false, true, seq);
        }
        m_impl->applyCreditAdjustments(creditAdjustments);
    }
}
