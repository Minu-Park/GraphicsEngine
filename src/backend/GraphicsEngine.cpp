#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/GraphicsSharedBroker.h"
#include "backend/ManagedArenaBlock.h"

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
#include "backend/GraphicsEngineTestHooks.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
thread_local bool gForceAllocationFailure = false;
thread_local bool gForceCapacityRefusal = false;
thread_local std::ptrdiff_t gRegistrationFailureCountdown = -1;

[[nodiscard]] bool shouldForceAllocationFailure() noexcept
{
    return gForceAllocationFailure;
}

[[nodiscard]] bool shouldForceRegistrationFailure() noexcept
{
    if (gRegistrationFailureCountdown < 0) return false;
    if (gRegistrationFailureCountdown == 0)
    {
        gRegistrationFailureCountdown = -1;
        return true;
    }
    --gRegistrationFailureCountdown;
    return false;
}

[[nodiscard]] bool shouldForceCapacityRefusal() noexcept
{
    return gForceCapacityRefusal;
}
#else
[[nodiscard]] constexpr bool shouldForceAllocationFailure() noexcept
{
    return false;
}

[[nodiscard]] constexpr bool shouldForceRegistrationFailure() noexcept
{
    return false;
}

[[nodiscard]] constexpr bool shouldForceCapacityRefusal() noexcept
{
    return false;
}
#endif

std::atomic<std::uint64_t> gNextDomainId{1U};
/** Claim marker of an in-flight multi-backing admission: domain 0, no release hook, never freed. */
GraphicsAllocationAdmission gPendingAdmissionMarker{};
thread_local std::uint64_t gCollectingBrokerId = 0U;
thread_local graphics_backend_detail::BrokerArenaEventBatch* gCollectedBrokerEvents = nullptr;

class ScopedBrokerEventCollector final
{
public:
    ScopedBrokerEventCollector(
        const std::uint64_t brokerId,
        graphics_backend_detail::BrokerArenaEventBatch& events) noexcept
        : m_prevBrokerId(gCollectingBrokerId)
        , m_prevEvents(gCollectedBrokerEvents)
    {
        gCollectingBrokerId = brokerId;
        gCollectedBrokerEvents = &events;
    }

    ~ScopedBrokerEventCollector()
    {
        gCollectingBrokerId = m_prevBrokerId;
        gCollectedBrokerEvents = m_prevEvents;
    }

    ScopedBrokerEventCollector(const ScopedBrokerEventCollector&) = delete;
    ScopedBrokerEventCollector& operator=(const ScopedBrokerEventCollector&) = delete;

private:
    std::uint64_t m_prevBrokerId = 0U;
    graphics_backend_detail::BrokerArenaEventBatch* m_prevEvents = nullptr;
};

[[nodiscard]] constexpr bool isPowerOfTwo(const std::size_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

[[nodiscard]] constexpr std::size_t maxReusableCapacity(const std::size_t request) noexcept
{
    const std::size_t quarter = request / 4U;
    const std::size_t maxValue = (std::numeric_limits<std::size_t>::max)();
    return request <= maxValue - quarter ? request + quarter : maxValue;
}

} // namespace

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
namespace graphics_backend_testing {

ScopedAllocationFailure::ScopedAllocationFailure(const bool enabled) noexcept
    : m_previous(gForceAllocationFailure)
{
    gForceAllocationFailure = enabled;
}

ScopedAllocationFailure::~ScopedAllocationFailure()
{
    gForceAllocationFailure = m_previous;
}

ScopedRegistrationFailure::ScopedRegistrationFailure(const std::size_t callNumber) noexcept
    : m_previous(gRegistrationFailureCountdown)
{
    gRegistrationFailureCountdown = callNumber == 0U
        ? -1
        : static_cast<std::ptrdiff_t>(callNumber - 1U);
}

ScopedRegistrationFailure::~ScopedRegistrationFailure()
{
    gRegistrationFailureCountdown = m_previous;
}

ScopedCapacityRefusalAfterEviction::ScopedCapacityRefusalAfterEviction(const bool enabled) noexcept
    : m_previous(gForceCapacityRefusal)
{
    gForceCapacityRefusal = enabled;
}

ScopedCapacityRefusalAfterEviction::~ScopedCapacityRefusalAfterEviction()
{
    gForceCapacityRefusal = m_previous;
}

} // namespace graphics_backend_testing
#endif

namespace graphics_backend_detail {

BrokerArenaEventBatch::~BrokerArenaEventBatch()
{
    clear();
}

BrokerArenaEventBatch::BrokerArenaEventBatch(BrokerArenaEventBatch&& other) noexcept
    : m_inlineEvents(other.m_inlineEvents)
    , m_inlineCount(std::exchange(other.m_inlineCount, 0U))
    , m_freedHead(std::exchange(other.m_freedHead, nullptr))
    , m_freedTail(std::exchange(other.m_freedTail, nullptr))
{
}

BrokerArenaEventBatch& BrokerArenaEventBatch::operator=(BrokerArenaEventBatch&& other) noexcept
{
    if (this != &other)
    {
        clear();
        m_inlineEvents = other.m_inlineEvents;
        m_inlineCount = std::exchange(other.m_inlineCount, 0U);
        m_freedHead = std::exchange(other.m_freedHead, nullptr);
        m_freedTail = std::exchange(other.m_freedTail, nullptr);
    }
    return *this;
}

void BrokerArenaEventBatch::pushFreedBlock(ManagedArenaBlock* const block) noexcept
{
    if (block == nullptr) return;
    block->m_eventNext = nullptr;
    if (m_freedTail != nullptr)
    {
        m_freedTail->m_eventNext = block;
    }
    else
    {
        m_freedHead = block;
    }
    m_freedTail = block;
}

void BrokerArenaEventBatch::notifyAndDestroyFreedBlocks() noexcept
{
    if (m_freedHead == nullptr) return;
    // Clear inline entries without observers: the failure paths that use this
    // method only hold detached blocks collected from a free chain.
    m_inlineCount = 0;
    ManagedArenaBlock* cur = m_freedHead;
    m_freedHead = nullptr;
    m_freedTail = nullptr;
    while (cur != nullptr)
    {
        ManagedArenaBlock* next = cur->m_eventNext;
        cur->m_eventNext = nullptr;
        cur->m_prev = nullptr;
        cur->m_next = nullptr;
        // Collected blocks already consumed their pending notification flag
        // when they entered this batch; each entry is one Freed event.
        if (auto observer = cur->m_brokerObserver.lock())
        {
            observer->onArenaBackingEvent(
                cur->m_brokerAllocationId,
                BrokerArenaEventKind::Freed,
                cur->m_brokerArenaSeq);
        }
        cur->destroyAccounted();
        cur = next;
    }
}

void BrokerArenaEventBatch::clear() noexcept
{
    m_inlineCount = 0;
    ManagedArenaBlock* cur = m_freedHead;
    m_freedHead = nullptr;
    m_freedTail = nullptr;
    while (cur != nullptr)
    {
        ManagedArenaBlock* next = cur->m_eventNext;
        cur->m_eventNext = nullptr;
        cur->destroyAccounted();
        cur = next;
    }
}

class ManagedArena final : public std::enable_shared_from_this<ManagedArena>
{
public:
    explicit ManagedArena(const GraphicsEngine::Config config) noexcept
        : m_adaptive(config.budgetMode == GraphicsEngine::Config::BudgetMode::Adaptive)
        , m_pageSize(m_adaptive ? memoryPageSize() : 0U)
        , m_adaptiveFloorBytes(m_adaptive ? config.adaptiveFloorBytes : 0U)
        , m_globalBudgetBytes(m_adaptive ? 0U : config.globalBudgetBytes)
    {
    }

    ~ManagedArena() = default;
    void startSampler();
    void stopSampler() noexcept;
    void observeBudget(std::weak_ptr<BrokerArenaObserver> observer);
#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
    [[nodiscard]] std::optional<std::size_t> nativeBudgetForTesting() const noexcept;
#endif
    /** Adaptive reclaim target T (never below the floor); no value in Fixed mode, which has no sampled target. */
    [[nodiscard]] std::optional<std::size_t> reclaimTargetBytes() const noexcept;
    /** Payload charge above the reclaim target; no value in Fixed mode. */
    [[nodiscard]] std::optional<std::size_t> reclaimExcessBytes() const noexcept;
    [[nodiscard]] std::size_t payloadChargeBytes() const noexcept;
    void applyMemorySample(const MemoryBudgetSample& sample, BudgetClock::time_point timestamp,
                           std::uint64_t revision, std::size_t charge, std::size_t footprint,
                           std::size_t reflectedSectionBytes, PressureReading pressureAtStart) noexcept;
    void sampleMemory(const MemoryBudgetSample* injected = nullptr,
                      BudgetClock::time_point injectedTimestamp = {},
                      void (*duringRead)(void*) noexcept = nullptr, void* context = nullptr) noexcept;
    void releaseCommitment(std::size_t footprint, std::size_t reflectedSectionBytes,
                           bool destructionPending = false) noexcept;

    [[nodiscard]] GraphicsResult<std::pair<std::uint64_t, std::string>> registerProducer(
        GraphicsProducerConfig config);
    void unregisterProducer(std::uint64_t producerId) noexcept;
    [[nodiscard]] bool isProducerActive(std::uint64_t producerId) const noexcept;

    [[nodiscard]] std::uint64_t attachViewer(std::string name);
    void detachViewer(std::uint64_t viewerId) noexcept;
    [[nodiscard]] bool hasViewer(std::uint64_t viewerId) const noexcept;

    [[nodiscard]] std::uint64_t domainId() const noexcept { return m_domainId; }

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> allocate(
        std::uint64_t producerId, std::size_t bytes, std::size_t alignment) noexcept;
    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> allocateShared(
        std::uint64_t producerId, std::size_t bytes, std::size_t alignment) noexcept;
    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(
        std::uint64_t producerId, GraphicsAllocationOrigin origin, std::size_t bytes,
        GraphicsFrameAllocator::ExternalAllocationFactory factory, void* state) noexcept;
    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(
        std::uint64_t producerId, const GraphicsAllocationRef& allocation) noexcept;
    /**
     * Binds every allocation of the set into the domain or none: capacity is checked once for the whole
     * set, admission records are created before any allocation is touched, and the allocations are
     * claimed before any charge is added. Returns the bytes newly charged.
     */
    [[nodiscard]] GraphicsResult<std::size_t> rebindExternal(
        std::uint64_t producerId, const GraphicsAllocationRef* const* allocations, std::size_t count) noexcept;
    void recordImport(std::uint64_t producerId, const GraphicsImportCounters& counters) noexcept;

    void markPublished(ManagedArenaBlock* allocation) noexcept;
    /** Returns true if the block was retained in the idle pool; false means caller must free it. */
    [[nodiscard]] bool retireOrFree(ManagedArenaBlock* allocation) noexcept;
    void releaseExternal(
        std::uint64_t producerId, GraphicsAllocationOrigin origin, std::size_t bytes,
        std::size_t mappedBytes, std::size_t mappedRegions, std::size_t footprint) noexcept;

    [[nodiscard]] std::uint64_t registerBroker() noexcept;

    [[nodiscard]] GraphicsResult<BrokerAllocateResult> brokerAllocateShared(
        std::uint64_t brokerId,
        std::uint64_t producerId,
        std::size_t bytes,
        std::size_t alignment,
        std::uint64_t allocationId,
        std::uint64_t pinEpoch,
        std::weak_ptr<BrokerArenaObserver> observer,
        Ipc::SharedRegion::CreateFailure& commitmentFailure, GraphicsResourceEvidence* evidence);
    [[nodiscard]] GraphicsResult<BrokerAllocateBatchResult> brokerAllocateFixedBatch(
        std::uint64_t brokerId,
        std::uint64_t producerId,
        std::size_t bytes,
        std::size_t alignment,
        std::uint64_t firstAllocationId,
        std::size_t count,
        std::size_t managementBytes,
        std::uint64_t pinEpoch,
        std::weak_ptr<BrokerArenaObserver> observer,
        Ipc::SharedRegion::CreateFailure& commitmentFailure, GraphicsResourceEvidence* evidence);
    [[nodiscard]] BrokerRegrantResult brokerRegrantFixed(
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint64_t pinEpoch) noexcept;
    [[nodiscard]] BrokerRegrantResult brokerRegrantIdle(
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint64_t pinEpoch, GraphicsResourceEvidence* evidence) noexcept;
    [[nodiscard]] BrokerPinRetainResult brokerPinAndRetain(
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint32_t expectedGeneration,
        std::uint64_t pinEpoch) noexcept;
    [[nodiscard]] BrokerPinResult brokerUpdatePin(
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint64_t pinEpoch,
        bool pinned,
        bool quarantined,
        bool retired,
        GraphicsAllocationRef refToRelease) noexcept;
    [[nodiscard]] GraphicsResult<Ipc::RegionDescriptor> brokerExportReadOnlyDescriptor(
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint32_t expectedGeneration) const noexcept;
    void brokerAdjustGrantedCredits(std::uint64_t producerId, std::ptrdiff_t delta) noexcept;
    [[nodiscard]] GraphicsClassFeasibility producerClassFeasibility(std::uint64_t producerId, std::size_t bytes) const noexcept;

    [[nodiscard]] GraphicsEngineStats stats(bool includeProducers = true) const;
    void beginShutdown() noexcept;
    void shutdown() noexcept;

private:
    struct PendingSingleBrokerEvent
    {
        std::weak_ptr<BrokerArenaObserver> observer;
        std::uint64_t brokerId = 0;
        std::uint64_t allocationId = 0;
        BrokerArenaEventKind kind = BrokerArenaEventKind::Freed;
        std::uint64_t arenaSeq = 0;
        bool valid = false;
    };

    struct BrokerBlockKey
    {
        std::uint64_t brokerId = 0;
        std::uint64_t allocationId = 0;

        friend bool operator==(const BrokerBlockKey& lhs, const BrokerBlockKey& rhs) noexcept
        {
            return lhs.brokerId == rhs.brokerId && lhs.allocationId == rhs.allocationId;
        }
    };

    struct BrokerBlockKeyHash
    {
        [[nodiscard]] std::size_t operator()(const BrokerBlockKey& key) const noexcept
        {
            const std::size_t h1 = std::hash<std::uint64_t>{}(key.brokerId);
            const std::size_t h2 = std::hash<std::uint64_t>{}(key.allocationId);
            return h1 ^ (h2 * 0x9e3779b97f4a7c15ULL + 0x517cc1b727220a95ULL + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct InFlightCreate
    {
        std::thread::id threadId;
        std::size_t payloadBytes = 0;
        std::size_t footprint = 0;
        ManagedBackingKind kind = ManagedBackingKind::Heap;
        InFlightCreate* prev = nullptr;
        InFlightCreate* next = nullptr;
    };

    struct ProducerRecord
    {
        std::uint64_t id = 0;
        std::string name;
        std::size_t reservedBytes = 0;
        std::optional<std::size_t> maxBytes;
        bool active = true;

        std::size_t writableBytes = 0;
        std::size_t publishedBytes = 0;
        std::size_t idleBytes = 0;
        std::size_t quarantinedBytes = 0;
        std::size_t adoptedBytes = 0;
        std::size_t borrowedBytes = 0;
        std::size_t mappedBytes = 0;
        std::size_t mappedIdleBytes = 0;
        std::size_t mappedRegions = 0;
        std::size_t grantedCredits = 0;
        GraphicsImportCounters imports;

        // Intrusive doubly-linked idle list kept sorted ascending by capacity().
        ManagedArenaBlock* idleHead = nullptr;
        ManagedArenaBlock* idleTail = nullptr;

        [[nodiscard]] std::size_t activeNonIdleBytes() const noexcept
        {
            return writableBytes + publishedBytes + quarantinedBytes + adoptedBytes + borrowedBytes;
        }
        [[nodiscard]] std::size_t managedBytes() const noexcept
        {
            return activeNonIdleBytes() + idleBytes;
        }
    };

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> allocateWithKind(
        ManagedBackingKind kind, std::uint64_t producerId, std::size_t bytes, std::size_t alignment) noexcept;

    using BrokerBlockMap = std::unordered_map<BrokerBlockKey, ManagedArenaBlock*, BrokerBlockKeyHash>;

    void linkWritableLocked(ManagedArenaBlock* allocation) noexcept;
    [[nodiscard]] bool unlinkWritableLocked(ManagedArenaBlock* allocation) noexcept;
    void linkBrokerBlockLocked(ManagedArenaBlock* allocation, BrokerBlockMap::node_type brokerNode) noexcept;
    void unlinkBrokerBlockLocked(ManagedArenaBlock* allocation) noexcept;
    [[nodiscard]] ManagedArenaBlock* findBrokerBlockLocked(
        std::uint64_t brokerId, std::uint64_t allocationId) const noexcept;
    void insertIdleSortedLocked(ProducerRecord& producer, ManagedArenaBlock* allocation) noexcept;
    void unlinkIdleLocked(ProducerRecord& producer, ManagedArenaBlock* allocation) noexcept;
    void deductIdleBlockLocked(ProducerRecord& producer, ManagedArenaBlock* block) noexcept;
    void linkInFlightLocked(InFlightCreate& node) noexcept;
    void unlinkInFlightLocked(InFlightCreate& node) noexcept;
    static void pushToFreeChain(ManagedArenaBlock*& head, ManagedArenaBlock* allocation) noexcept;
    static void dispatchAndDestroyFreeChain(ManagedArenaBlock* head) noexcept;
    static void dispatchSingleBrokerEvent(const PendingSingleBrokerEvent& pending) noexcept;
    void queueBrokerFreeLocked(ManagedArenaBlock* block) noexcept;
    void releaseQuarantineHeldLocked(ManagedArenaBlock* block) noexcept;
    void releaseFixedHeldLocked(ManagedArenaBlock* block) noexcept;

    [[nodiscard]] ManagedArenaBlock* findReusableIdleLocked(
        ProducerRecord& producer, ManagedBackingKind kind, std::size_t requestedBytes, std::size_t alignment) noexcept;
    [[nodiscard]] bool ensureCapacityLocked(
        ProducerRecord& requester, std::size_t neededBytes, ManagedArenaBlock*& toFreeHead, std::size_t limit) noexcept;
    [[nodiscard]] ManagedArenaBlock* popLargestIdleBlockLocked(ProducerRecord& producer) noexcept;
    [[nodiscard]] ManagedArenaBlock* popTrimmableOtherBlockLocked(ProducerRecord& producer) noexcept;
    [[nodiscard]] bool producerCommitmentsFitLocked(
        std::size_t remaining, std::uint64_t excludedId, bool irreducibleOnly) const noexcept;
    [[nodiscard]] bool liveCommitmentsFitLocked(
        const ProducerRecord& requester, std::size_t bytes, std::size_t limit) const noexcept;
    /** Trimmable idle payload a floor admission may still evict to reach the floor. Caller holds the mutex. */
    [[nodiscard]] std::size_t floorTrimmableIdleLocked(const ProducerRecord& requester) const noexcept;
    /** Whether a fresh commitment fits the Adaptive floor exactly as Fixed admission would. Caller holds the mutex. */
    [[nodiscard]] bool floorFitsLocked(const ProducerRecord& requester, std::size_t bytes) const noexcept;
    /** Payload limit fresh admission is checked against: the floor, the effective budget, or the Fixed budget. */
    [[nodiscard]] std::size_t admissionLimitLocked(const ProducerRecord& requester, std::size_t bytes) const noexcept;
    /** Single source of truth for the reported budget. Caller holds the mutex. */
    [[nodiscard]] std::size_t effectiveBudgetLocked() const noexcept;
    /**
     * Single reclaim target for arena trim, broker retire and host pressure reclaim. Caller holds the
     * mutex. The effective budget B when above-floor admission is open and the sample covers the
     * footprint (Warning included: it freezes ceiling and room growth but stays admissible, and
     * Critical already closes admission); otherwise the Adaptive floor F. Never below F in Adaptive
     * mode, and independent of the current charge so reaching it settles the excess.
     */
    [[nodiscard]] std::size_t reclaimTargetLocked() const noexcept;
    /** Whether a retiring block may stay idle: above-floor admission open, or the charge is at/below the floor. */
    [[nodiscard]] bool canRetainIdleLocked() const noexcept;
    [[nodiscard]] ManagedArenaBlock* popOtherIdleBlockLocked(std::uint64_t excludedId) noexcept;
    void eraseRetiredProducerIfEmptyLocked(std::unordered_map<std::uint64_t, ProducerRecord>::iterator it) noexcept;
    void rollbackWritableChargeLocked(std::uint64_t producerId, std::size_t bytes) noexcept;
    void addExternalChargeLocked(
        ProducerRecord& producer, GraphicsAllocationOrigin origin, std::size_t bytes,
        std::size_t mappedBytes, std::size_t mappedRegions) noexcept;

    [[nodiscard]] bool resourceSampleValidLocked() const noexcept;
    [[nodiscard]] GraphicsResourceEvidence resourceEvidenceLocked(GraphicsResourceCause cause) const noexcept;
    [[nodiscard]] GraphicsResourceCause capacityCauseLocked(
        const ProducerRecord& producer, std::size_t bytes, std::size_t footprint) const noexcept;
    [[nodiscard]] std::size_t payloadChargeLocked() const noexcept;
    [[nodiscard]] std::size_t roundedFootprint(std::size_t bytes, std::size_t overhead) const noexcept;
    [[nodiscard]] std::size_t backingFootprint(ManagedBackingKind kind, std::size_t bytes,
                                               std::size_t alignment) const noexcept;
    /** Whether growth above the Adaptive floor is currently admissible (fresh, covering, not critical). */
    [[nodiscard]] bool admissionOpenLocked() const noexcept;
    [[nodiscard]] bool canCommitLocked(
        std::size_t footprint, std::size_t bytes, const ProducerRecord& requester) const noexcept;
    [[nodiscard]] bool canReuseLocked(const ProducerRecord& requester, std::size_t capacity) const noexcept;
    void accountCommitmentLocked(std::size_t footprint) noexcept;
    void commitBackingLocked(ManagedArenaBlock& block, const InFlightCreate& create) noexcept;
    void detachBackingLocked(ManagedArenaBlock& block) noexcept;
    void runSampler() noexcept;

    const bool m_adaptive;
    const std::size_t m_pageSize;
    /** Adaptive floor (0 in Fixed mode): the always-admissible payload budget. */
    const std::size_t m_adaptiveFloorBytes;
    // Distinct existing and pending-destruction footprint. It is released after the
    // owning destructors run; eviction only moves the payload out of the arena charge.
    std::size_t m_footprint = 0;
    std::size_t m_reflectedSectionBytes = 0;
    std::size_t m_destructionPendingBytes = 0;
    std::uint64_t m_commitmentRevision = 0;
    std::uint64_t m_budgetRevision = 0;
    std::uint64_t m_resourceSampleRevision = 0;
    std::size_t m_sampleRoom = 0;
    bool m_sampleCoversFootprint = false;
    BudgetClock::time_point m_sampledAt{};
    BudgetAdmissionState m_budgetState = BudgetAdmissionState::Unavailable;
    MemoryPressure m_pressure = MemoryPressure::Normal;
    std::uint64_t m_sampleCriticalRevision = 0;
    using BudgetObservers = std::vector<std::weak_ptr<BrokerArenaObserver>>;
    std::shared_ptr<const BudgetObservers> m_budgetObservers;
    std::condition_variable m_samplerWake;
    bool m_samplerStopping = false;
    std::thread m_sampler;
    const BudgetPressureMonitor* m_pressureMonitor = nullptr;

    const std::uint64_t m_domainId = gNextDomainId.fetch_add(1U, std::memory_order_relaxed);
    /** Fixed budget, or in Adaptive mode the last sampled ceiling before the floor is applied. */
    std::size_t m_globalBudgetBytes = 0;
    mutable std::mutex m_mutex;
    std::condition_variable m_quiesceCv;
    bool m_shuttingDown = false;

    std::uint64_t m_nextProducerId = 1;
    std::uint64_t m_nextViewerId = 1;
    std::uint64_t m_nextBrokerId = 1;
    std::size_t m_activeProducers = 0;

    std::size_t m_globalWritableBytes = 0;
    std::size_t m_globalPublishedBytes = 0;
    std::size_t m_globalIdleBytes = 0;
    std::size_t m_globalQuarantinedBytes = 0;
    std::size_t m_globalAdoptedBytes = 0;
    std::size_t m_globalBorrowedBytes = 0;
    std::size_t m_globalMappedBytes = 0;
    std::size_t m_globalMappedIdleBytes = 0;
    std::size_t m_globalMappedRegions = 0;
    std::size_t m_globalGrantedCredits = 0;
    GraphicsImportCounters m_globalImports;

    std::unordered_map<std::uint64_t, ProducerRecord> m_producers;
    std::unordered_map<std::uint64_t, std::string> m_viewers;
    BrokerBlockMap m_brokerBlocksByKey;
    ManagedArenaBlock* m_writableHead = nullptr;
    ManagedArenaBlock* m_brokerBlocksHead = nullptr;
    InFlightCreate* m_inFlightHead = nullptr;
};

/** Aligned heap block granted by ManagedArena and surviving backend destruction. */
class ManagedAllocation final : public ManagedArenaBlock
{
public:
    [[nodiscard]] static ManagedAllocation* create(
        std::weak_ptr<ManagedArena> arena, const std::uint64_t domainId, const std::uint64_t producerId,
        const std::size_t bytes, const std::size_t alignment, const std::uint32_t generation,
        const std::thread::id reserveThread) noexcept
    {
        if (shouldForceAllocationFailure()) return nullptr;
        const std::size_t effectiveAlign = std::max(alignment, alignof(ManagedAllocation));
        const std::size_t header = graphics_frame_detail::roundUp(sizeof(ManagedAllocation), effectiveAlign);
        if (bytes > (std::numeric_limits<std::size_t>::max)() - header) return nullptr;
        void* raw = ::operator new(header + bytes, std::align_val_t(effectiveAlign), std::nothrow);
        if (raw == nullptr) return nullptr;
        auto* data = static_cast<std::byte*>(raw) + header;
        return ::new (raw) ManagedAllocation(
            std::move(arena), domainId, producerId, data, bytes, effectiveAlign, generation, reserveThread);
    }

    [[nodiscard]] static bool canAllocateSize(const std::size_t bytes, const std::size_t alignment) noexcept
    {
        if (bytes == 0U || !isPowerOfTwo(alignment)) return false;
        const std::size_t effectiveAlign = std::max(alignment, alignof(ManagedAllocation));
        const std::size_t header = graphics_frame_detail::roundUp(sizeof(ManagedAllocation), effectiveAlign);
        return bytes <= (std::numeric_limits<std::size_t>::max)() - header;
    }

private:
    ManagedAllocation(std::weak_ptr<ManagedArena> arena, const std::uint64_t domainId,
                      const std::uint64_t producerId, std::byte* data,
                      const std::size_t bytes, const std::size_t alignment, const std::uint32_t generation,
                      const std::thread::id reserveThread) noexcept
        : ManagedArenaBlock(std::move(arena), domainId, producerId, data, bytes, generation,
                            GraphicsAllocationOrigin::Managed, GraphicsAllocationState::Writable,
                            reserveThread, ManagedBackingKind::Heap)
        , m_alignment(alignment)
    {
    }

    void regrant(const std::thread::id reserveThread) noexcept override
    {
        m_reserveThread = reserveThread;
        resetForRegrant(generation() + 1U);
    }

    void destroySelf() noexcept override
    {
        const std::size_t alignment = m_alignment;
        this->~ManagedAllocation();
        ::operator delete(static_cast<void*>(this), std::align_val_t(alignment));
    }

    void onPublish() noexcept override
    {
        if (auto arena = m_arena.lock())
        {
            arena->markPublished(this);
        }
    }

    void destroy() noexcept override
    {
        if (auto arena = m_arena.lock())
        {
            if (arena->retireOrFree(this))
            {
                return;
            }
        }
        destroyAccounted();
    }

    std::size_t m_alignment = 0;
};

void notifyArenaPublished(const std::shared_ptr<ManagedArena>& arena, ManagedArenaBlock* allocation) noexcept
{
    if (arena) arena->markPublished(allocation);
}

bool retireOrFreeInArena(const std::shared_ptr<ManagedArena>& arena, ManagedArenaBlock* allocation) noexcept
{
    return arena && arena->retireOrFree(allocation);
}

/** Attaches once to an Adopted or Borrowed allocation to release its arena charge on last drop. */
struct ManagedExternalAdmission final : GraphicsAllocationAdmission
{
    [[nodiscard]] static ManagedExternalAdmission* create(
        const std::uint64_t domain, std::weak_ptr<ManagedArena> arenaRef, const std::uint64_t producer,
        const GraphicsAllocationOrigin allocOrigin, const std::size_t bytes,
        const std::size_t mappedBytes, const std::size_t mappedRegions) noexcept
    {
        return new (std::nothrow) ManagedExternalAdmission(
            domain, std::move(arenaRef), producer, allocOrigin, bytes, mappedBytes, mappedRegions);
    }

    void destroySelf() noexcept { delete this; }

private:
    ManagedExternalAdmission(const std::uint64_t domain, std::weak_ptr<ManagedArena> arenaRef,
                             const std::uint64_t producer, const GraphicsAllocationOrigin allocOrigin,
                             const std::size_t bytes, const std::size_t extMappedBytes,
                             const std::size_t extMappedRegions) noexcept
        : GraphicsAllocationAdmission{domain, &ManagedExternalAdmission::releaseCallback}
        , arena(std::move(arenaRef))
        , producerId(producer)
        , origin(allocOrigin)
        , chargedBytes(bytes)
        , mappedBytes(extMappedBytes)
        , mappedRegions(extMappedRegions)
    {
    }

    static void releaseCallback(GraphicsAllocationAdmission* const base) noexcept
    {
        auto* self = static_cast<ManagedExternalAdmission*>(base);
        std::weak_ptr<ManagedArena> arenaWeak = std::move(self->arena);
        const std::uint64_t pid = self->producerId;
        const GraphicsAllocationOrigin orig = self->origin;
        const std::size_t bytes = self->chargedBytes;
        const std::size_t extMapped = self->mappedBytes;
        const std::size_t extRegions = self->mappedRegions;
        const auto footprint = self->footprint;
        delete self;
        if (auto locked = arenaWeak.lock())
        {
            locked->releaseExternal(pid, orig, bytes, extMapped, extRegions, footprint);
        }
    }

    friend class ManagedArena;
    std::size_t footprint = 0;
    std::weak_ptr<ManagedArena> arena;
    std::uint64_t producerId = 0;
    GraphicsAllocationOrigin origin = GraphicsAllocationOrigin::Borrowed;
    std::size_t chargedBytes = 0;
    std::size_t mappedBytes = 0;
    std::size_t mappedRegions = 0;
};

class ManagedAllocator final : public GraphicsFrameAllocator
{
public:
    ManagedAllocator(std::weak_ptr<ManagedArena> arena, const std::uint64_t producerId,
                     const std::uint64_t domainId,
                     const ManagedBackingKind kind = ManagedBackingKind::Heap) noexcept
        : m_arena(std::move(arena)), m_producerId(producerId), m_domainId(domainId), m_kind(kind)
    {
    }

    /** Binds a preallocated context before it is handed to a registered producer. */
    void bindProducer(const std::uint64_t producerId) noexcept { m_producerId = producerId; }

    [[nodiscard]] static bool installAdmission(const GraphicsAllocationRef& allocation,
                                               ManagedExternalAdmission* const admission) noexcept
    {
        return tryInstallAdmission(allocation, admission);
    }

    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes,
                                                   const std::size_t alignment) noexcept override
    {
        auto arena = m_arena.lock();
        if (!arena) return GraphicsFrameError::Disconnected;
        auto result = (m_kind == ManagedBackingKind::Shared)
            ? arena->allocateShared(m_producerId, bytes, alignment)
            : arena->allocate(m_producerId, bytes, alignment);
        if (!result) return result.error();
        return GraphicsAllocationSlice{std::move(result).value(), 0U, bytes};
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationOrigin origin, const std::size_t bytes,
        const ExternalAllocationFactory factory, void* const state) noexcept override
    {
        auto arena = m_arena.lock();
        if (!arena) return GraphicsFrameError::Disconnected;
        return arena->admitExternal(m_producerId, origin, bytes, factory, state);
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationRef& allocation) noexcept override
    {
        auto arena = m_arena.lock();
        if (!arena) return GraphicsFrameError::Disconnected;
        return arena->admitExternal(m_producerId, allocation);
    }

    /**
     * Import classification. A Published backing already in this domain is Admitted (in a Shared context only
     * a shareable mapping-backed block is). A backing of another domain is Materialized. An unclaimed
     * LocalHeap, Adopted or canonical external (Borrowed) backing is Rebind: once Published it is immutable (no
     * write region can be granted again) and its lifetime is its own reference count; a Shared context cannot
     * share such a block, so it Materializes it. A span-only owner borrow does not attribute its whole block and
     * is Materialized as UnattributedBorrow. Writable backings and any other origin are Invalid.
     */
    GraphicsImportDecision classifyImport(const GraphicsAllocation& allocation) const noexcept override
    {
        using Action = GraphicsImportAction;
        using Reason = GraphicsMaterializeReason;
        if (allocation.state() != GraphicsAllocationState::Published) return {Action::Invalid, Reason::NotCopied};
        const bool shareable = dynamic_cast<const GraphicsSharedAllocation*>(&allocation) != nullptr;
        const std::uint64_t domain = allocation.domainId();
        if (domain == m_domainId)
        {
            if (m_kind == ManagedBackingKind::Shared && !shareable) return {Action::Materialize, Reason::NotShareable};
            return {Action::Admitted, Reason::NotCopied};
        }
        if (domain != 0U) return {Action::Materialize, Reason::ForeignDomain};
        const GraphicsAllocationOrigin origin = allocation.origin();
        if (allocation.base() == nullptr || allocation.capacity() == 0U
            || (origin != GraphicsAllocationOrigin::LocalHeap && origin != GraphicsAllocationOrigin::Adopted
                && origin != GraphicsAllocationOrigin::Borrowed))
        {
            return {Action::Invalid, Reason::NotCopied};
        }
        if (m_kind == ManagedBackingKind::Shared) return {Action::Materialize, Reason::NotShareable};
        // The builder refuses span-only Immutable owner borrows in a Managed context because a span cannot
        // attribute or deduplicate its owner's block; import follows the same single rule and copies them.
        if (!allocation.attributesWholeBlock()) return {Action::Materialize, Reason::UnattributedBorrow};
        return {Action::Rebind, Reason::NotCopied};
    }

    GraphicsResult<std::size_t> rebindExternal(
        const GraphicsAllocationRef* const* const allocations, const std::size_t count) noexcept override
    {
        auto arena = m_arena.lock();
        if (!arena) return GraphicsFrameError::Disconnected;
        return arena->rebindExternal(m_producerId, allocations, count);
    }

    bool isConnected() const noexcept override
    {
        const auto arena = m_arena.lock();
        return arena && arena->isProducerActive(m_producerId);
    }

    [[nodiscard]] static bool claimAdmission(const GraphicsAllocationRef& allocation) noexcept
    {
        return tryClaimAdmission(allocation, &gPendingAdmissionMarker);
    }
    static void completeClaim(const GraphicsAllocationRef& allocation,
                              ManagedExternalAdmission* const admission) noexcept
    {
        completeAdmissionClaim(allocation, &gPendingAdmissionMarker, admission);
    }
    static void abandonClaim(const GraphicsAllocationRef& allocation) noexcept
    {
        abandonAdmissionClaim(allocation, &gPendingAdmissionMarker);
    }

    bool isManaged() const noexcept override { return true; }
    std::uint64_t domainId() const noexcept override { return m_domainId; }

private:
    std::weak_ptr<ManagedArena> m_arena;
    std::uint64_t m_producerId = 0;
    std::uint64_t m_domainId = 0;
    ManagedBackingKind m_kind = ManagedBackingKind::Heap;
};

void ManagedArenaBlock::destroyAccounted() noexcept
{
    const auto footprint = m_commitmentBytes;
    const auto section = m_reflectedSectionBytes;
    const auto pending = m_destructionPending;
    auto arena = footprint != 0U ? m_arena.lock() : nullptr;
    destroySelf();
    if (arena) arena->releaseCommitment(footprint, section, pending);
}

std::size_t ManagedArena::payloadChargeLocked() const noexcept
{
    return m_globalWritableBytes + m_globalPublishedBytes + m_globalIdleBytes
        + m_globalQuarantinedBytes + m_globalAdoptedBytes + m_globalBorrowedBytes;
}

std::size_t ManagedArena::roundedFootprint(const std::size_t bytes, const std::size_t overhead) const noexcept
{
    if (!m_adaptive) return 0U;
    const auto max = (std::numeric_limits<std::size_t>::max)();
    if (m_pageSize == 0U || overhead > max - bytes) return 0U;
    const auto extent = bytes + overhead;
    const auto remainder = extent % m_pageSize;
    const auto padding = remainder != 0U ? m_pageSize - remainder : 0U;
    return padding <= max - extent ? extent + padding : 0U;
}

std::size_t ManagedArena::backingFootprint(
    const ManagedBackingKind kind, const std::size_t bytes, const std::size_t alignment) const noexcept
{
    if (!m_adaptive) return 0U;
    if (kind == ManagedBackingKind::Shared)
        return roundedFootprint(GraphicsSharedAllocation::mappingSize(bytes, alignment), 0U);

    // Charge for the aligned object/payload header, allocator metadata, and the
    // leading alignment slack in addition to the page-rounded requested extent.
    const auto effectiveAlignment = std::max(alignment, alignof(ManagedAllocation));
    const auto header = graphics_frame_detail::roundUp(sizeof(ManagedAllocation), effectiveAlignment);
    const auto max = (std::numeric_limits<std::size_t>::max)();
    if (effectiveAlignment > max - header || m_pageSize > max - header - effectiveAlignment) return 0U;
    return roundedFootprint(bytes, header + effectiveAlignment + m_pageSize);
}

bool ManagedArena::admissionOpenLocked() const noexcept
{
    if (!m_adaptive) return true;
    if (m_budgetState != BudgetAdmissionState::Admissible
        || BudgetClock::now() - m_sampledAt >= kBudgetSampleLifetime) return false;
    if (!m_pressureMonitor) return true;
    const auto pressure = m_pressureMonitor->reading();
    return pressure.pressure != MemoryPressure::Critical
        && pressure.criticalRevision == m_sampleCriticalRevision;
}

bool ManagedArena::resourceSampleValidLocked() const noexcept
{
    if (!m_adaptive || m_budgetState == BudgetAdmissionState::Unavailable
        || BudgetClock::now() - m_sampledAt >= kBudgetSampleLifetime) return false;
    return !m_pressureMonitor || m_pressureMonitor->reading().criticalRevision == m_sampleCriticalRevision;
}

std::size_t ManagedArena::effectiveBudgetLocked() const noexcept
{
    if (!m_adaptive) return m_globalBudgetBytes;
    if (!resourceSampleValidLocked()) return m_adaptiveFloorBytes;
    return std::max(m_adaptiveFloorBytes, m_globalBudgetBytes);
}

std::size_t ManagedArena::reclaimTargetLocked() const noexcept
{
    if (!m_adaptive) return m_globalBudgetBytes;
    if (admissionOpenLocked() && m_sampleCoversFootprint)
        return effectiveBudgetLocked();
    return m_adaptiveFloorBytes;
}

std::optional<std::size_t> ManagedArena::reclaimTargetBytes() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_adaptive) return std::nullopt;
    return reclaimTargetLocked();
}

std::optional<std::size_t> ManagedArena::reclaimExcessBytes() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_adaptive) return std::nullopt;
    const auto charge = payloadChargeLocked();
    const auto target = reclaimTargetLocked();
    return charge > target ? charge - target : 0U;
}

std::size_t ManagedArena::payloadChargeBytes() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return payloadChargeLocked();
}

bool ManagedArena::canRetainIdleLocked() const noexcept
{
    return !m_adaptive || admissionOpenLocked() || payloadChargeLocked() <= m_adaptiveFloorBytes;
}

std::size_t ManagedArena::floorTrimmableIdleLocked(const ProducerRecord& requester) const noexcept
{
    std::size_t trimmable = requester.idleBytes;
    for (const auto& [id, producer] : m_producers)
    {
        if (id == requester.id || !producer.active) continue;
        // Other producers keep idle charge down to their reservation, mirroring
        // popTrimmableOtherBlockLocked; the requester's own idle is fully trimmable.
        const std::size_t keep = producer.reservedBytes > producer.activeNonIdleBytes()
            ? producer.reservedBytes - producer.activeNonIdleBytes()
            : 0U;
        trimmable += producer.idleBytes > keep ? producer.idleBytes - keep : 0U;
    }
    return trimmable;
}

bool ManagedArena::floorFitsLocked(const ProducerRecord& requester, const std::size_t bytes) const noexcept
{
    if (!m_adaptive || bytes > m_adaptiveFloorBytes) return false;
    const std::size_t charge = payloadChargeLocked();
    const std::size_t trimmable = std::min(charge, floorTrimmableIdleLocked(requester));
    // Resulting charge after the trimming Fixed admission would perform, then
    // the same irreducible-commitment fit Fixed admission requires.
    return charge - trimmable + bytes <= m_adaptiveFloorBytes
        && liveCommitmentsFitLocked(requester, bytes, m_adaptiveFloorBytes);
}

std::size_t ManagedArena::admissionLimitLocked(
    const ProducerRecord& requester, const std::size_t bytes) const noexcept
{
    if (!m_adaptive) return m_globalBudgetBytes;
    return floorFitsLocked(requester, bytes) ? m_adaptiveFloorBytes : effectiveBudgetLocked();
}

GraphicsResourceEvidence ManagedArena::resourceEvidenceLocked(const GraphicsResourceCause cause) const noexcept
{
    GraphicsResourceEvidence evidence{GraphicsResourceComponent::Arena, cause};
    if (m_adaptive)
    {
        const bool valid = resourceSampleValidLocked();
        evidence.sample = GraphicsResourceSample{valid, m_sampledAt, m_resourceSampleRevision};
    }
    // The effective budget is always reported (Adaptive: at least the floor);
    // the sample fields above still tell whether a native sample was valid.
    evidence.globalMemoryBudgetBytes = effectiveBudgetLocked();
    evidence.globalManagedBytes = payloadChargeLocked();
    return evidence;
}

GraphicsResourceCause ManagedArena::capacityCauseLocked(
    const ProducerRecord& producer, const std::size_t bytes, const std::size_t footprint) const noexcept
{
    using Cause = GraphicsResourceCause;
    if ((producer.maxBytes && bytes > *producer.maxBytes)
        || (!m_adaptive && bytes > m_globalBudgetBytes)) return Cause::ConfiguredLimit;

    const bool valid = resourceSampleValidLocked();
    const auto budget = effectiveBudgetLocked();
    // A refusal whose charge+request stays at/below the Adaptive floor is never
    // headroom pressure; headroom attribution applies only above the floor.
    const std::size_t charge = payloadChargeLocked();
    const bool atOrBelowFloor = m_adaptive && charge <= m_adaptiveFloorBytes
        && bytes <= m_adaptiveFloorBytes - charge;
    if (m_adaptive && !atOrBelowFloor) {
        const bool critical = m_pressureMonitor ? m_pressureMonitor->reading().pressure == MemoryPressure::Critical
                                               : valid && m_pressure == MemoryPressure::Critical;
        if (critical || (valid && (!m_sampleCoversFootprint || footprint > m_sampleRoom
            || bytes > budget))) {
            return Cause::SystemHeadroomPressure;
        }
    }

    // Attribute retention only if published/quarantined bytes on their own block an otherwise fitting payload.
    if ((!m_adaptive || valid || atOrBelowFloor) && bytes <= budget) {
        const auto afterPublished = budget - std::min(budget, m_globalPublishedBytes);
        const auto afterQuarantine = afterPublished - std::min(afterPublished, m_globalQuarantinedBytes);
        if (bytes > afterQuarantine) return Cause::RetainedBackingShortage;
    }
    return Cause::Unknown;
}

bool ManagedArena::canCommitLocked(
    const std::size_t footprint, const std::size_t bytes, const ProducerRecord& requester) const noexcept
{
    if (!m_adaptive) return true;
    if (footprint == 0U) return false;
    // At/below the floor admission needs no sample, freshness, room or pressure.
    if (floorFitsLocked(requester, bytes)) return true;
    const auto max = (std::numeric_limits<std::size_t>::max)();
    return admissionOpenLocked()
        && footprint <= m_sampleRoom && footprint <= max - m_footprint;
}

bool ManagedArena::canReuseLocked(const ProducerRecord& requester, const std::size_t capacity) const noexcept
{
    if (!m_adaptive) return true;
    // Regranting an idle backing does not change the payload charge, so a charge
    // at/below the floor regrants exactly as in Fixed mode.
    if (payloadChargeLocked() <= m_adaptiveFloorBytes) return true;
    // Above the floor, regranting lazy backing can still fault. Its full possible
    // residency is already withheld in the sample, so it does not debit room again.
    return admissionOpenLocked() && m_sampleCoversFootprint
        && liveCommitmentsFitLocked(requester, capacity, effectiveBudgetLocked());
}

void ManagedArena::accountCommitmentLocked(const std::size_t footprint) noexcept
{
    if (footprint == 0U) return;
    m_footprint += footprint;
    // A floor commitment may exceed the sampled room; saturate instead of wrapping.
    m_sampleRoom = footprint <= m_sampleRoom ? m_sampleRoom - footprint : 0U;
    ++m_commitmentRevision;
}

void ManagedArena::commitBackingLocked(ManagedArenaBlock& block, const InFlightCreate& create) noexcept
{
    block.m_commitmentBytes = create.footprint;
#if defined(_WIN32)
    if (create.footprint != 0U && create.kind == ManagedBackingKind::Shared)
    {
        // A completed paging-file section reserves system commit, while its pages
        // may still fault into physical memory. Keep credit through actual close.
        block.m_reflectedSectionBytes = create.footprint;
        m_reflectedSectionBytes += create.footprint;
    }
#endif
    if (create.footprint != 0U) ++m_commitmentRevision;
}

void ManagedArena::detachBackingLocked(ManagedArenaBlock& block) noexcept
{
    if (block.m_commitmentBytes == 0U || block.m_destructionPending) return;
    block.m_destructionPending = true;
    m_destructionPendingBytes += block.m_commitmentBytes;
    // A concurrent OS read may already miss a section being closed. Until close
    // completes, keep its whole footprint pending for each applicable constraint.
    m_reflectedSectionBytes -= std::exchange(block.m_reflectedSectionBytes, 0U);
    ++m_commitmentRevision;
}

void ManagedArena::releaseCommitment(
    const std::size_t footprint, const std::size_t reflectedSectionBytes, const bool destructionPending) noexcept
{
    if (footprint == 0U) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_footprint -= footprint;
    m_reflectedSectionBytes -= reflectedSectionBytes;
    if (destructionPending) m_destructionPendingBytes -= footprint;
    ++m_commitmentRevision;
    // Only a new OS reading can restore room.
}

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
std::optional<std::size_t> ManagedArena::nativeBudgetForTesting() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_pressureMonitor || m_budgetState == BudgetAdmissionState::Unavailable
        || BudgetClock::now() - m_sampledAt >= kBudgetSampleLifetime)
        return std::nullopt;
    return effectiveBudgetLocked();
}
#endif

void ManagedArena::observeBudget(std::weak_ptr<BrokerArenaObserver> observer)
{
    if (!m_adaptive) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return;
    auto observers = std::make_shared<BudgetObservers>();
    if (m_budgetObservers)
    {
        for (const auto& current : *m_budgetObservers)
            if (!current.expired()) observers->push_back(current);
    }
    observers->push_back(std::move(observer));
    m_budgetObservers = std::move(observers);
}

void ManagedArena::startSampler()
{
    if (m_adaptive)
        m_sampler = std::thread([self = shared_from_this()] { self->runSampler(); });
}

void ManagedArena::stopSampler() noexcept
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_samplerStopping = true;
    }
    m_samplerWake.notify_all();
    if (!m_sampler.joinable()) return;
    // A notification can release the last owner on the sampling thread itself.
    if (m_sampler.get_id() == std::this_thread::get_id()) m_sampler.detach();
    else m_sampler.join();
}

void ManagedArena::runSampler() noexcept
{
    BudgetPressureMonitor monitor;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pressureMonitor = &monitor;
    }
    for (;;)
    {
        const auto next = BudgetClock::now() + kBudgetSamplePeriod;
        sampleMemory();
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_samplerWake.wait_until(lock, next, [this] { return m_samplerStopping; }))
        {
            m_pressureMonitor = nullptr;
            return;
        }
    }
}

void ManagedArena::sampleMemory(
    const MemoryBudgetSample* const injected, const BudgetClock::time_point injectedTimestamp,
    void (*duringRead)(void*) noexcept, void* const context) noexcept
{
    std::unique_lock<std::mutex> lock(m_mutex);
    if (!m_adaptive || m_shuttingDown || m_samplerStopping) return;
    const auto revision = m_commitmentRevision;
    const auto charge = payloadChargeLocked();
    const auto footprint = m_footprint;
    const auto reflected = m_reflectedSectionBytes;
    const auto pressureAtStart = m_pressureMonitor ? m_pressureMonitor->reading() : PressureReading{};
    const auto timestamp = injected ? injectedTimestamp : BudgetClock::now();
    lock.unlock();

    if (duringRead) duringRead(context);
    const auto sample = injected ? *injected : readMemoryBudgetSample();
    applyMemorySample(sample, timestamp, revision, charge, footprint, reflected, pressureAtStart);
}

void ManagedArena::applyMemorySample(
    const MemoryBudgetSample& sample, const BudgetClock::time_point timestamp, const std::uint64_t revision,
    const std::size_t charge, const std::size_t footprint, const std::size_t reflectedSectionBytes,
    const PressureReading pressureAtStart) noexcept
{
    ManagedArenaBlock* toFreeHead = nullptr;
    BrokerBudgetEvent event;
    std::shared_ptr<const BudgetObservers> observers;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shuttingDown || m_samplerStopping || timestamp < m_sampledAt) return;
        const auto now = BudgetClock::now();
        const auto latestPressure = m_pressureMonitor ? m_pressureMonitor->reading() : PressureReading{sample.pressure, 0U};
        const bool pressureChangedSinceStart = m_pressureMonitor
            && (latestPressure.criticalRevision != pressureAtStart.criticalRevision
                || latestPressure.pressure != pressureAtStart.pressure);
        const bool valid = timestamp <= now && now - timestamp < kBudgetSampleLifetime
            && !pressureChangedSinceStart && sample.count != 0U && sample.count <= sample.constraints.size();

        // The native reading straddled an allocation, a detach, or a finish. Keep
        // using the previously debited allowance until a stable sample or expiry.
        if (revision != m_commitmentRevision && valid && latestPressure.pressure != MemoryPressure::Critical
            && admissionOpenLocked())
            return;

        auto ceiling = std::size_t{0};
        auto room = std::size_t{0};
        auto covers = false;
        auto state = BudgetAdmissionState::Unavailable;
        if (valid)
        {
            state = BudgetAdmissionState::Blocked;
            if (latestPressure.pressure != MemoryPressure::Critical && revision == m_commitmentRevision)
            {
                // No configured ceiling: the sampled allowance alone bounds growth above the floor.
                ceiling = (std::numeric_limits<std::size_t>::max)();
                room = (std::numeric_limits<std::size_t>::max)();
                covers = true;
                for (std::size_t i = 0; i < sample.count; ++i)
                {
                    const auto& constraint = sample.constraints[i];
                    if (constraint.available > constraint.total)
                    {
                        ceiling = room = 0U;
                        covers = false;
                        state = BudgetAdmissionState::Unavailable;
                        break;
                    }
                    const auto pending = footprint - (constraint.sectionCommit ? reflectedSectionBytes : 0U);
                    const auto limit = constraintAllowance(
                        charge, constraint.available, memoryHeadroom(constraint.total), pending);
                    ceiling = std::min(ceiling, limit.ceiling);
                    room = std::min(room, limit.room);
                    covers = covers && limit.coversExistingFootprint;
                }
                if (latestPressure.pressure == MemoryPressure::Warning)
                {
                    ceiling = std::min(ceiling, m_globalBudgetBytes);
                    room = std::min(room, m_sampleRoom);
                }
                if (state != BudgetAdmissionState::Unavailable && ceiling != 0U && covers)
                    state = BudgetAdmissionState::Admissible;
            }
        }

        const bool wasOpen = admissionOpenLocked();
        const bool open = state == BudgetAdmissionState::Admissible;
        const auto oldBudget = effectiveBudgetLocked();
        const auto oldState = m_budgetState;
        const auto oldRoom = m_sampleRoom;
        const auto oldPressure = m_pressure;
        m_globalBudgetBytes = ceiling;
        m_sampleRoom = room;
        m_sampleCoversFootprint = covers;
        m_sampledAt = timestamp;
        ++m_resourceSampleRevision;
        m_budgetState = state;
        m_pressure = latestPressure.pressure;
        m_sampleCriticalRevision = latestPressure.criticalRevision;
        const auto budget = effectiveBudgetLocked();
        // Recovery: admission above the floor opens, the effective budget grows,
        // or native room reopens from zero for a request that fits the budget.
        const bool roomRecovered = room > oldRoom && oldRoom == 0U;
        const bool available = open && (!wasOpen || budget > oldBudget || roomRecovered);
        // Reclaim only above the floor, and only when the new state cannot admit
        // the current obligations above it. Elevated pressure alone is not
        // reclaim: Warning freezes ceiling and room growth but stays admissible,
        // so a covering, open sample with charge <= budget reclaims nothing. A
        // Warning whose frozen ceiling falls below the charge reclaims the
        // excess above the budget; the target is never below the floor.
        const auto currentCharge = payloadChargeLocked();
        const bool reclaim = currentCharge > m_adaptiveFloorBytes
            && (currentCharge > budget || !covers || !open);
        const auto target = reclaimTargetLocked();
        if (budget != oldBudget || oldState != state || oldPressure != m_pressure || available)
        {
            event = {++m_budgetRevision, oldBudget, budget, oldState, state, m_pressure, available, reclaim};
            const bool nativePressure = reclaim
                && (latestPressure.pressure == MemoryPressure::Critical || !covers
                    || latestPressure.pressure == MemoryPressure::Warning || budget < oldBudget);
            event.evidence = resourceEvidenceLocked(nativePressure
                ? GraphicsResourceCause::SystemHeadroomPressure : GraphicsResourceCause::Unknown);
            observers = m_budgetObservers;
        }

        if (reclaim)
        {
            // Trim idle only while the charge is above the reclaim target T,
            // which is never below the floor. A trimmed block is whole, so the
            // charge can end up to one block below T. The
            // broker and the frame-plane host reclaim the same excess (charge
            // above T, including granted credits this trim cannot free).
            for (auto& [id, producer] : m_producers)
            {
                (void)id;
                while (payloadChargeLocked() > target && producer.idleTail)
                {
                    auto* block = popLargestIdleBlockLocked(producer);
                    queueBrokerFreeLocked(block);
                    pushToFreeChain(toFreeHead, block);
                }
            }
        }
        if (observers)
        {
            event.reclaimTarget = target;
            const auto chargeAfterTrim = payloadChargeLocked();
            event.reclaimExcess = chargeAfterTrim > target ? chargeAfterTrim - target : 0U;
        }
    }
    if (observers)
    {
        for (const auto& weak : *observers)
            if (auto observer = weak.lock()) observer->onArenaBudgetEvent(event);
    }
    dispatchAndDestroyFreeChain(toFreeHead);
}

void ManagedArena::linkWritableLocked(ManagedArenaBlock* const allocation) noexcept
{
    allocation->m_inWritableList = true;
    allocation->m_prev = nullptr;
    allocation->m_next = m_writableHead;
    if (m_writableHead != nullptr) m_writableHead->m_prev = allocation;
    m_writableHead = allocation;
}

bool ManagedArena::unlinkWritableLocked(ManagedArenaBlock* const allocation) noexcept
{
    if (!allocation->m_inWritableList) return false;
    allocation->m_inWritableList = false;
    if (allocation->m_prev != nullptr)
        allocation->m_prev->m_next = allocation->m_next;
    else
        m_writableHead = allocation->m_next;
    if (allocation->m_next != nullptr)
        allocation->m_next->m_prev = allocation->m_prev;
    allocation->m_prev = nullptr;
    allocation->m_next = nullptr;
    return true;
}

void ManagedArena::linkBrokerBlockLocked(
    ManagedArenaBlock* const allocation, BrokerBlockMap::node_type brokerNode) noexcept
{
    if (allocation->m_inBrokerList) return;
    allocation->m_inBrokerList = true;
    allocation->m_brokerPrev = nullptr;
    allocation->m_brokerNext = m_brokerBlocksHead;
    if (m_brokerBlocksHead != nullptr) m_brokerBlocksHead->m_brokerPrev = allocation;
    m_brokerBlocksHead = allocation;
    m_brokerBlocksByKey.insert(std::move(brokerNode));
}

void ManagedArena::unlinkBrokerBlockLocked(ManagedArenaBlock* const allocation) noexcept
{
    if (!allocation->m_inBrokerList) return;
    allocation->m_inBrokerList = false;
    m_brokerBlocksByKey.erase(
        BrokerBlockKey{allocation->m_brokerId, allocation->m_brokerAllocationId});
    if (allocation->m_brokerPrev != nullptr)
        allocation->m_brokerPrev->m_brokerNext = allocation->m_brokerNext;
    else
        m_brokerBlocksHead = allocation->m_brokerNext;
    if (allocation->m_brokerNext != nullptr)
        allocation->m_brokerNext->m_brokerPrev = allocation->m_brokerPrev;
    allocation->m_brokerPrev = nullptr;
    allocation->m_brokerNext = nullptr;
}

ManagedArenaBlock* ManagedArena::findBrokerBlockLocked(
    const std::uint64_t brokerId, const std::uint64_t allocationId) const noexcept
{
    if (brokerId == 0U || allocationId == 0U) return nullptr;
    const auto it = m_brokerBlocksByKey.find(BrokerBlockKey{brokerId, allocationId});
    return it != m_brokerBlocksByKey.end() ? it->second : nullptr;
}

void ManagedArena::insertIdleSortedLocked(ProducerRecord& producer, ManagedArenaBlock* const allocation) noexcept
{
    allocation->m_inIdleList = true;
    const std::size_t cap = allocation->capacity();
    ManagedArenaBlock* pos = producer.idleHead;
    while (pos != nullptr && pos->capacity() < cap)
    {
        pos = pos->m_next;
    }
    if (pos == nullptr)
    {
        allocation->m_prev = producer.idleTail;
        allocation->m_next = nullptr;
        if (producer.idleTail != nullptr)
            producer.idleTail->m_next = allocation;
        else
            producer.idleHead = allocation;
        producer.idleTail = allocation;
    }
    else
    {
        allocation->m_prev = pos->m_prev;
        allocation->m_next = pos;
        if (pos->m_prev != nullptr)
            pos->m_prev->m_next = allocation;
        else
            producer.idleHead = allocation;
        pos->m_prev = allocation;
    }
}

void ManagedArena::unlinkIdleLocked(ProducerRecord& producer, ManagedArenaBlock* const allocation) noexcept
{
    allocation->m_inIdleList = false;
    if (allocation->m_prev != nullptr)
        allocation->m_prev->m_next = allocation->m_next;
    else
        producer.idleHead = allocation->m_next;
    if (allocation->m_next != nullptr)
        allocation->m_next->m_prev = allocation->m_prev;
    else
        producer.idleTail = allocation->m_prev;
    allocation->m_prev = nullptr;
    allocation->m_next = nullptr;
}

void ManagedArena::deductIdleBlockLocked(ProducerRecord& producer, ManagedArenaBlock* const block) noexcept
{
    const std::size_t cap = block->capacity();
    detachBackingLocked(*block);
    producer.idleBytes -= cap;
    m_globalIdleBytes -= cap;
    if (block->isSharedBacking())
    {
        const std::size_t mapped = block->mappedBytesForArena();
        producer.mappedIdleBytes -= mapped;
        m_globalMappedIdleBytes -= mapped;
        producer.mappedBytes -= mapped;
        m_globalMappedBytes -= mapped;
        --producer.mappedRegions;
        --m_globalMappedRegions;
    }
}

void ManagedArena::linkInFlightLocked(InFlightCreate& node) noexcept
{
    node.prev = nullptr;
    node.next = m_inFlightHead;
    if (m_inFlightHead != nullptr) m_inFlightHead->prev = &node;
    m_inFlightHead = &node;
}

void ManagedArena::unlinkInFlightLocked(InFlightCreate& node) noexcept
{
    if (node.prev != nullptr)
        node.prev->next = node.next;
    else
        m_inFlightHead = node.next;
    if (node.next != nullptr)
        node.next->prev = node.prev;
    node.prev = nullptr;
    node.next = nullptr;
}

void ManagedArena::pushToFreeChain(ManagedArenaBlock*& head, ManagedArenaBlock* const allocation) noexcept
{
    allocation->m_prev = nullptr;
    allocation->m_next = head;
    head = allocation;
}

void ManagedArena::dispatchAndDestroyFreeChain(ManagedArenaBlock* head) noexcept
{
    while (head != nullptr)
    {
        ManagedArenaBlock* next = head->m_next;
        head->m_prev = nullptr;
        head->m_next = nullptr;
        if (head->m_pendingBrokerFreeNotify)
        {
            head->m_pendingBrokerFreeNotify = false;
            if (gCollectedBrokerEvents != nullptr
                && head->m_brokerId != 0U
                && head->m_brokerId == gCollectingBrokerId)
            {
                gCollectedBrokerEvents->pushFreedBlock(head);
                head = next;
                continue;
            }
            if (auto observer = head->m_brokerObserver.lock())
            {
                observer->onArenaBackingEvent(
                    head->m_brokerAllocationId,
                    BrokerArenaEventKind::Freed,
                    head->m_brokerArenaSeq);
            }
        }
        head->destroyAccounted();
        head = next;
    }
}

void ManagedArena::dispatchSingleBrokerEvent(const PendingSingleBrokerEvent& pending) noexcept
{
    if (!pending.valid) return;
    if (gCollectedBrokerEvents != nullptr
        && pending.brokerId != 0U
        && pending.brokerId == gCollectingBrokerId)
    {
        gCollectedBrokerEvents->pushInlineEvent(
            BrokerArenaEvent{pending.allocationId, pending.kind, pending.arenaSeq});
        return;
    }
    if (auto observer = pending.observer.lock())
    {
        observer->onArenaBackingEvent(pending.allocationId, pending.kind, pending.arenaSeq);
    }
}

void ManagedArena::queueBrokerFreeLocked(ManagedArenaBlock* const block) noexcept
{
    if (!block->m_brokerManaged) return;
    unlinkBrokerBlockLocked(block);
    ++block->m_brokerArenaSeq;
    block->m_pendingBrokerFreeNotify = true;
}

void ManagedArena::releaseQuarantineHeldLocked(ManagedArenaBlock* const block) noexcept
{
    const std::size_t bytes = block->capacity();
    const auto it = m_producers.find(block->producerId());
    block->m_brokerQuarantineHeld = false;
    block->m_brokerQuarantined = false;
    detachBackingLocked(*block);
    m_globalQuarantinedBytes -= bytes;
    if (it != m_producers.end()) it->second.quarantinedBytes -= bytes;
    if (block->isSharedBacking())
    {
        const std::size_t mapped = block->mappedBytesForArena();
        m_globalMappedBytes -= mapped;
        --m_globalMappedRegions;
        if (it != m_producers.end())
        {
            it->second.mappedBytes -= mapped;
            --it->second.mappedRegions;
        }
    }
    queueBrokerFreeLocked(block);
    if (it != m_producers.end()) eraseRetiredProducerIfEmptyLocked(it);
}

void ManagedArena::releaseFixedHeldLocked(ManagedArenaBlock* const block) noexcept
{
    const std::size_t bytes = block->capacity();
    const auto it = m_producers.find(block->producerId());
    block->m_brokerFixedHeld = false;
    detachBackingLocked(*block);
    m_globalWritableBytes -= bytes;
    if (it != m_producers.end()) it->second.writableBytes -= bytes;
    if (block->isSharedBacking())
    {
        const std::size_t mapped = block->mappedBytesForArena();
        m_globalMappedBytes -= mapped;
        --m_globalMappedRegions;
        if (it != m_producers.end())
        {
            it->second.mappedBytes -= mapped;
            --it->second.mappedRegions;
        }
    }
    queueBrokerFreeLocked(block);
    if (it != m_producers.end()) eraseRetiredProducerIfEmptyLocked(it);
}

GraphicsResult<std::pair<std::uint64_t, std::string>> ManagedArena::registerProducer(GraphicsProducerConfig config)
{
    ManagedArenaBlock* toFreeHead = nullptr;
    std::uint64_t id = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        if (config.name.empty()
            || (config.maxBytes && (*config.maxBytes == 0U || config.reservedBytes > *config.maxBytes)))
        {
            return GraphicsFrameError::InvalidInput;
        }

        const auto budget = effectiveBudgetLocked();
        const bool floorReserved = m_adaptive && config.reservedBytes <= m_adaptiveFloorBytes
            && producerCommitmentsFitLocked(m_adaptiveFloorBytes - config.reservedBytes, 0U, true);
        if (config.reservedBytes != 0U && !floorReserved
            && (!admissionOpenLocked() || config.reservedBytes > budget
                || !producerCommitmentsFitLocked(budget - config.reservedBytes, 0U, true)))
        {
            return GraphicsFrameError::Capacity;
        }

        if (m_nextProducerId == 0U) return GraphicsFrameError::Allocation;
        id = m_nextProducerId++;
        try
        {
            ProducerRecord record;
            record.id = id;
            record.name = config.name;
            record.reservedBytes = config.reservedBytes;
            record.maxBytes = config.maxBytes;
            m_producers.emplace(id, std::move(record));
        }
        catch (const std::bad_alloc&)
        {
            return GraphicsFrameError::Allocation;
        }

        if (config.reservedBytes != 0U)
        {
            const std::size_t limit = floorReserved ? m_adaptiveFloorBytes : budget;
            const std::size_t remaining = limit - config.reservedBytes;
            while (!producerCommitmentsFitLocked(remaining, id, false))
            {
                auto* block = popOtherIdleBlockLocked(id);
                if (block == nullptr)
                {
                    m_producers.erase(id);
                    id = 0U;
                    break;
                }
                queueBrokerFreeLocked(block);
                pushToFreeChain(toFreeHead, block);
            }
        }
        if (id != 0U) ++m_activeProducers;
    }
    dispatchAndDestroyFreeChain(toFreeHead);
    if (id == 0U) return GraphicsFrameError::Capacity;
    return std::pair<std::uint64_t, std::string>{id, std::move(config.name)};
}

void ManagedArena::unregisterProducer(const std::uint64_t producerId) noexcept
{
    ManagedArenaBlock* toFreeHead = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_producers.find(producerId);
        if (it == m_producers.end()) return;
        ProducerRecord& producer = it->second;
        if (producer.active)
        {
            producer.active = false;
            if (m_activeProducers > 0U) --m_activeProducers;
            producer.reservedBytes = 0;
        }
        while (producer.idleHead != nullptr)
        {
            ManagedArenaBlock* block = producer.idleHead;
            unlinkIdleLocked(producer, block);
            deductIdleBlockLocked(producer, block);
            queueBrokerFreeLocked(block);
            pushToFreeChain(toFreeHead, block);
        }
        eraseRetiredProducerIfEmptyLocked(it);
    }
    dispatchAndDestroyFreeChain(toFreeHead);
}

bool ManagedArena::isProducerActive(const std::uint64_t producerId) const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return false;
    const auto it = m_producers.find(producerId);
    return it != m_producers.end() && it->second.active;
}

std::uint64_t ManagedArena::attachViewer(std::string name)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return 0U;
    const std::uint64_t id = m_nextViewerId++;
    m_viewers.emplace(id, std::move(name));
    return id;
}

void ManagedArena::detachViewer(const std::uint64_t viewerId) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_viewers.erase(viewerId);
}

bool ManagedArena::hasViewer(const std::uint64_t viewerId) const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_shuttingDown && m_viewers.find(viewerId) != m_viewers.end();
}

ManagedArenaBlock* ManagedArena::findReusableIdleLocked(
    ProducerRecord& producer, const ManagedBackingKind kind,
    const std::size_t requestedBytes, const std::size_t alignment) noexcept
{
    const std::size_t maxCap = maxReusableCapacity(requestedBytes);
    ManagedArenaBlock* cur = producer.idleHead;
    while (cur != nullptr && cur->capacity() < requestedBytes)
    {
        cur = cur->m_next;
    }
    while (cur != nullptr && cur->capacity() <= maxCap)
    {
        if (!cur->m_brokerManaged
            && cur->backingKind() == kind
            && cur->generation() < (std::numeric_limits<std::uint32_t>::max)()
            && reinterpret_cast<std::uintptr_t>(cur->base()) % alignment == 0U)
        {
            return cur;
        }
        cur = cur->m_next;
    }
    return nullptr;
}

ManagedArenaBlock* ManagedArena::popLargestIdleBlockLocked(ProducerRecord& producer) noexcept
{
    ManagedArenaBlock* block = producer.idleTail;
    if (block == nullptr) return nullptr;
    unlinkIdleLocked(producer, block);
    deductIdleBlockLocked(producer, block);
    return block;
}

ManagedArenaBlock* ManagedArena::popTrimmableOtherBlockLocked(ProducerRecord& producer) noexcept
{
    if (!producer.active || producer.managedBytes() <= producer.reservedBytes || producer.idleTail == nullptr)
        return nullptr;

    const std::size_t managed = producer.managedBytes();
    // Prefer the largest block that keeps the producer at or above its reserved floor.
    for (ManagedArenaBlock* cur = producer.idleTail; cur != nullptr; cur = cur->m_prev)
    {
        const std::size_t cap = cur->capacity();
        if (managed >= cap && managed - cap >= producer.reservedBytes)
        {
            unlinkIdleLocked(producer, cur);
            deductIdleBlockLocked(producer, cur);
            return cur;
        }
    }

    // All idle blocks cross the reserved floor individually; trim the smallest overshoot.
    ManagedArenaBlock* smallest = producer.idleHead;
    unlinkIdleLocked(producer, smallest);
    deductIdleBlockLocked(producer, smallest);
    return smallest;
}

bool ManagedArena::producerCommitmentsFitLocked(
    std::size_t remaining, const std::uint64_t excludedId, const bool irreducibleOnly) const noexcept
{
    for (const auto& [id, producer] : m_producers)
    {
        if (id == excludedId) continue;
        const std::size_t charged = irreducibleOnly ? producer.activeNonIdleBytes() : producer.managedBytes();
        const std::size_t commitment = std::max(charged, producer.active ? producer.reservedBytes : std::size_t{0});
        if (commitment > remaining) return false;
        remaining -= commitment;
    }
    return true;
}

bool ManagedArena::liveCommitmentsFitLocked(
    const ProducerRecord& requester, const std::size_t bytes, const std::size_t limit) const noexcept
{
    const auto producerLimit = std::min(limit, requester.maxBytes.value_or(limit));
    const auto live = requester.activeNonIdleBytes();
    if (live > producerLimit || bytes > producerLimit - live) return false;
    const auto commitmentFloor = std::max(live + bytes, requester.reservedBytes);
    return commitmentFloor <= limit
        && producerCommitmentsFitLocked(limit - commitmentFloor, requester.id, true);
}

ManagedArenaBlock* ManagedArena::popOtherIdleBlockLocked(const std::uint64_t excludedId) noexcept
{
    for (auto& [id, producer] : m_producers)
    {
        if (id == excludedId) continue;
        if (auto* block = popTrimmableOtherBlockLocked(producer)) return block;
    }
    return nullptr;
}

bool ManagedArena::ensureCapacityLocked(
    ProducerRecord& requester, const std::size_t neededBytes, ManagedArenaBlock*& toFreeHead,
    const std::size_t limit) noexcept
{
    const std::size_t producerLimit = requester.maxBytes.value_or((std::numeric_limits<std::size_t>::max)());
    if (!liveCommitmentsFitLocked(requester, neededBytes, limit)) return false;

    while (requester.managedBytes() > producerLimit - neededBytes)
    {
        ManagedArenaBlock* block = popLargestIdleBlockLocked(requester);
        if (block == nullptr) return false;
        pushToFreeChain(toFreeHead, block);
    }

    for (;;)
    {
        const std::size_t requesterCharge = std::max(requester.managedBytes() + neededBytes, requester.reservedBytes);
        if (requesterCharge <= limit
            && producerCommitmentsFitLocked(limit - requesterCharge, requester.id, false))
        {
            break;
        }

        ManagedArenaBlock* block = popOtherIdleBlockLocked(requester.id);
        if (block == nullptr) block = popLargestIdleBlockLocked(requester);
        if (block == nullptr) return false;
        pushToFreeChain(toFreeHead, block);
    }
    // Test hook: refuse after the evictions above, the state a refusal leaves behind once blocks were queued.
    if (shouldForceCapacityRefusal()) return false;
    return true;
}

void ManagedArena::eraseRetiredProducerIfEmptyLocked(
    const std::unordered_map<std::uint64_t, ProducerRecord>::iterator it) noexcept
{
    if (!it->second.active && it->second.managedBytes() == 0U && it->second.grantedCredits == 0U)
    {
        m_producers.erase(it);
    }
}

void ManagedArena::rollbackWritableChargeLocked(const std::uint64_t producerId, const std::size_t bytes) noexcept
{
    m_globalWritableBytes -= bytes;
    const auto it = m_producers.find(producerId);
    if (it != m_producers.end())
    {
        it->second.writableBytes -= bytes;
        eraseRetiredProducerIfEmptyLocked(it);
    }
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::allocate(
    const std::uint64_t producerId, const std::size_t bytes, const std::size_t alignment) noexcept
{
    return allocateWithKind(ManagedBackingKind::Heap, producerId, bytes, alignment);
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::allocateShared(
    const std::uint64_t producerId, const std::size_t bytes, const std::size_t alignment) noexcept
{
    return allocateWithKind(ManagedBackingKind::Shared, producerId, bytes, alignment);
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::allocateWithKind(
    const ManagedBackingKind kind,
    const std::uint64_t producerId,
    const std::size_t bytes,
    const std::size_t alignment) noexcept
{
    const bool validSize = (kind == ManagedBackingKind::Shared)
        ? GraphicsSharedAllocation::canAllocateSize(bytes, alignment)
        : ManagedAllocation::canAllocateSize(bytes, alignment);
    if (!validSize)
    {
        return GraphicsFrameError::InvalidInput;
    }

    const std::thread::id callerThread = std::this_thread::get_id();
    ManagedArenaBlock* toFreeHead = nullptr;
    const auto footprint = backingFootprint(kind, bytes, alignment);
    InFlightCreate inFlight{callerThread, bytes, footprint, kind};

    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        ProducerRecord& producer = producerIt->second;

        if (ManagedArenaBlock* reused = findReusableIdleLocked(producer, kind, bytes, alignment))
        {
            const std::size_t capacity = reused->capacity();
            if (!canReuseLocked(producer, capacity)) return GraphicsFrameError::Capacity;
            unlinkIdleLocked(producer, reused);
            producer.idleBytes -= capacity;
            m_globalIdleBytes -= capacity;
            if (reused->isSharedBacking())
            {
                const std::size_t mapped = reused->mappedBytesForArena();
                producer.mappedIdleBytes -= mapped;
                m_globalMappedIdleBytes -= mapped;
            }
            producer.writableBytes += capacity;
            m_globalWritableBytes += capacity;
            reused->regrant(callerThread);
            linkWritableLocked(reused);
            return GraphicsAllocationRef::adoptNew(reused);
        }

        if (!canCommitLocked(footprint, bytes, producer)
            || !ensureCapacityLocked(producer, bytes, toFreeHead, admissionLimitLocked(producer, bytes)))
        {
            // Blocks evicted before the refusal are already out of the idle lists and must still be destroyed.
            for (ManagedArenaBlock* evicted = toFreeHead; evicted != nullptr; evicted = evicted->m_next)
            {
                queueBrokerFreeLocked(evicted);
            }
            lock.unlock();
            dispatchAndDestroyFreeChain(toFreeHead);
            return GraphicsFrameError::Capacity;
        }

        for (ManagedArenaBlock* evicted = toFreeHead; evicted != nullptr; evicted = evicted->m_next)
        {
            queueBrokerFreeLocked(evicted);
        }

        producer.writableBytes += bytes;
        m_globalWritableBytes += bytes;
        accountCommitmentLocked(footprint);
        linkInFlightLocked(inFlight);
    }

    // Free trimmed idle blocks and allocate new backing storage outside the arena mutex.
    dispatchAndDestroyFreeChain(toFreeHead);
    ManagedArenaBlock* created = nullptr;
    auto commitmentFailure = Ipc::SharedRegion::CreateFailure::Platform;
    if (!shouldForceAllocationFailure())
    {
        if (kind == ManagedBackingKind::Shared)
        {
            created = GraphicsSharedAllocation::createForArena(
                weak_from_this(), m_domainId, producerId, bytes, alignment, 1U, callerThread,
                m_adaptive ? &commitmentFailure : nullptr);
        }
        else
        {
            created = ManagedAllocation::create(
                weak_from_this(), m_domainId, producerId, bytes, alignment, 1U, callerThread);
        }
    }

    bool commitOk = false;
    GraphicsFrameError error = GraphicsFrameError::Allocation;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        unlinkInFlightLocked(inFlight);
        if (m_adaptive) ++m_commitmentRevision;

        if (created == nullptr)
        {
            rollbackWritableChargeLocked(producerId, bytes);
            if (commitmentFailure != Ipc::SharedRegion::CreateFailure::Platform)
                error = GraphicsFrameError::Capacity;
        }
        else if (m_shuttingDown)
        {
            rollbackWritableChargeLocked(producerId, bytes);
            error = GraphicsFrameError::Disconnected;
        }
        else
        {
            const auto producerIt = m_producers.find(producerId);
            if (producerIt == m_producers.end() || !producerIt->second.active)
            {
                rollbackWritableChargeLocked(producerId, bytes);
                error = GraphicsFrameError::Disconnected;
            }
            else
            {
                if (created->isSharedBacking())
                {
                    const std::size_t mapped = created->mappedBytesForArena();
                    producerIt->second.mappedBytes += mapped;
                    m_globalMappedBytes += mapped;
                    ++producerIt->second.mappedRegions;
                    ++m_globalMappedRegions;
                }
                commitBackingLocked(*created, inFlight);
                linkWritableLocked(created);
                commitOk = true;
            }
        }
        if (!commitOk && created)
        {
            created->m_commitmentBytes = footprint;
            detachBackingLocked(*created);
        }
        m_quiesceCv.notify_all();
    }

    if (!commitOk)
    {
        if (created) created->destroyAccounted();
        else releaseCommitment(footprint, 0U);
        return error;
    }
    return GraphicsAllocationRef::adoptNew(created);
}

void ManagedArena::addExternalChargeLocked(
    ProducerRecord& producer, const GraphicsAllocationOrigin origin, const std::size_t bytes,
    const std::size_t mappedBytes, const std::size_t mappedRegions) noexcept
{
    if (origin == GraphicsAllocationOrigin::Adopted)
    {
        producer.adoptedBytes += bytes;
        m_globalAdoptedBytes += bytes;
    }
    else
    {
        producer.borrowedBytes += bytes;
        m_globalBorrowedBytes += bytes;
    }
    producer.mappedBytes += mappedBytes;
    m_globalMappedBytes += mappedBytes;
    producer.mappedRegions += mappedRegions;
    m_globalMappedRegions += mappedRegions;
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::admitExternal(
    const std::uint64_t producerId, const GraphicsAllocationOrigin origin, const std::size_t bytes,
    const GraphicsFrameAllocator::ExternalAllocationFactory factory, void* const state) noexcept
{
    // Managed contexts admit Adopted vectors via factory; Borrowed storage enters through
    // GraphicsExternalBacking and admitExternal(const GraphicsAllocationRef&) so capacity is
    // attributed once per backing block rather than per span.
    if (factory == nullptr || bytes == 0U || origin != GraphicsAllocationOrigin::Adopted)
    {
        return GraphicsFrameError::InvalidInput;
    }

    const auto footprint = roundedFootprint(bytes, m_pageSize);
    ManagedArenaBlock* toFreeHead = nullptr;
    InFlightCreate inFlight{std::this_thread::get_id(), bytes, footprint, ManagedBackingKind::Heap};
    ManagedExternalAdmission* admission = nullptr;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;
        if (!canCommitLocked(footprint, bytes, producerIt->second)) return GraphicsFrameError::Capacity;

        admission = shouldForceAllocationFailure() ? nullptr
            : ManagedExternalAdmission::create(m_domainId, weak_from_this(), producerId, origin, bytes, 0U, 0U);
        if (!admission) return GraphicsFrameError::Allocation;

        ProducerRecord& producer = producerIt->second;
        const bool fits = ensureCapacityLocked(producer, bytes, toFreeHead, admissionLimitLocked(producer, bytes));
        for (auto* block = toFreeHead; block != nullptr; block = block->m_next) queueBrokerFreeLocked(block);
        if (!fits)
        {
            admission->destroySelf();
            lock.unlock();
            dispatchAndDestroyFreeChain(toFreeHead);
            return GraphicsFrameError::Capacity;
        }

        producer.writableBytes += bytes;
        m_globalWritableBytes += bytes;
        accountCommitmentLocked(footprint);
        linkInFlightLocked(inFlight);
    }

    dispatchAndDestroyFreeChain(toFreeHead);
    auto inner = GraphicsAllocationRef::adoptNew(factory(state));
    auto error = GraphicsFrameError::Allocation;
    bool committed = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto producerIt = m_producers.find(producerId);
        if (m_shuttingDown || producerIt == m_producers.end() || !producerIt->second.active)
        {
            error = GraphicsFrameError::Disconnected;
        }
        else if (inner)
        {
            if (inner->origin() == origin && inner->capacity() == bytes
                && inner->state() == GraphicsAllocationState::Published
                && ManagedAllocator::installAdmission(inner, admission))
            {
                admission->footprint = footprint;
                addExternalChargeLocked(producerIt->second, origin, bytes, 0U, 0U);
                committed = true;
            }
            else
            {
                error = GraphicsFrameError::InvalidInput;
            }
        }
        rollbackWritableChargeLocked(producerId, bytes);
        if (m_adaptive) ++m_commitmentRevision;
    }
    if (!committed)
    {
        inner = {};
        admission->destroySelf();
        releaseCommitment(footprint, 0U);
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        unlinkInFlightLocked(inFlight);
        m_quiesceCv.notify_all();
    }
    if (!committed) return error;
    return inner;
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::admitExternal(
    const std::uint64_t producerId, const GraphicsAllocationRef& allocation) noexcept
{
    if (!allocation || !allocation->base() || allocation->capacity() == 0U
        || allocation->state() != GraphicsAllocationState::Published)
    {
        return GraphicsFrameError::InvalidInput;
    }

    ManagedArenaBlock* toFreeHead = nullptr;
    GraphicsResult<GraphicsAllocationRef> result(GraphicsFrameError::Disconnected);
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        const std::uint64_t existingDomain = allocation->domainId();
        if (existingDomain == m_domainId)
        {
            return allocation;
        }
        const GraphicsAllocationOrigin allocOrigin = allocation->origin();
        if (existingDomain != 0U || (allocOrigin != GraphicsAllocationOrigin::Adopted
            && (allocOrigin != GraphicsAllocationOrigin::Borrowed || !allocation->attributesWholeBlock())))
            return GraphicsFrameError::InvalidInput;

        const std::size_t bytes = allocation->capacity();
        const auto* sharedExt = dynamic_cast<const GraphicsSharedAllocation*>(allocation.get());
        const std::size_t extMappedBytes = sharedExt != nullptr ? sharedExt->mappedBytes() : 0U;
        const std::size_t extMappedRegions = sharedExt != nullptr ? 1U : 0U;

        const auto footprint = roundedFootprint(std::max(bytes, extMappedBytes), m_pageSize);
        if (!canCommitLocked(footprint, bytes, producerIt->second)) return GraphicsFrameError::Capacity;

        auto* admission = shouldForceAllocationFailure() ? nullptr
            : ManagedExternalAdmission::create(m_domainId, weak_from_this(), producerId, allocOrigin,
                                               bytes, extMappedBytes, extMappedRegions);
        if (!admission) return GraphicsFrameError::Allocation;
        if (!ManagedAllocator::claimAdmission(allocation))
        {
            admission->destroySelf();
            return allocation->domainId() == m_domainId
                ? GraphicsResult<GraphicsAllocationRef>(allocation)
                : GraphicsResult<GraphicsAllocationRef>(GraphicsFrameError::InvalidInput);
        }

        ProducerRecord& producer = producerIt->second;
        const bool fits = ensureCapacityLocked(producer, bytes, toFreeHead, admissionLimitLocked(producer, bytes));
        for (auto* block = toFreeHead; block != nullptr; block = block->m_next) queueBrokerFreeLocked(block);
        if (fits)
        {
            admission->footprint = footprint;
            accountCommitmentLocked(footprint);
            addExternalChargeLocked(producer, allocOrigin, bytes, extMappedBytes, extMappedRegions);
            ManagedAllocator::completeClaim(allocation, admission);
            result = allocation;
        }
        else
        {
            ManagedAllocator::abandonClaim(allocation);
            admission->destroySelf();
            result = GraphicsFrameError::Capacity;
        }
    }

    dispatchAndDestroyFreeChain(toFreeHead);
    return result;
}

GraphicsResult<std::size_t> ManagedArena::rebindExternal(
    const std::uint64_t producerId, const GraphicsAllocationRef* const* const allocations,
    const std::size_t count) noexcept
{
    if (count > kGraphicsImportMaxBackings || (count != 0U && allocations == nullptr))
        return GraphicsFrameError::Capacity;

    struct Pending
    {
        const GraphicsAllocationRef* allocation = nullptr;
        ManagedExternalAdmission* admission = nullptr;
        GraphicsAllocationOrigin chargeOrigin = GraphicsAllocationOrigin::Adopted;
        std::size_t bytes = 0;
        std::size_t mappedBytes = 0;
        std::size_t mappedRegions = 0;
        std::size_t footprint = 0;
    };
    std::array<Pending, kGraphicsImportMaxBackings> pending;
    std::size_t pendingCount = 0;

    ManagedArenaBlock* toFreeHead = nullptr;
    GraphicsResult<std::size_t> result(GraphicsFrameError::Disconnected);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        const std::size_t maxValue = (std::numeric_limits<std::size_t>::max)();
        std::size_t total = 0;
        std::size_t totalFootprint = 0;
        for (std::size_t index = 0; index < count; ++index)
        {
            if (!allocations[index]) return GraphicsFrameError::InvalidInput;
            const GraphicsAllocationRef& allocation = *allocations[index];
            if (!allocation || !allocation->base() || allocation->capacity() == 0U
                || allocation->state() != GraphicsAllocationState::Published)
            {
                return GraphicsFrameError::InvalidInput;
            }
            const std::uint64_t existingDomain = allocation->domainId();
            if (existingDomain == m_domainId) continue;
            // A concurrent claim in another arena wins before this one mutates any backing.
            if (existingDomain != 0U) return GraphicsFrameError::InvalidInput;
            const GraphicsAllocationOrigin origin = allocation->origin();
            if ((origin != GraphicsAllocationOrigin::LocalHeap && origin != GraphicsAllocationOrigin::Adopted
                 && origin != GraphicsAllocationOrigin::Borrowed)
                || !allocation->attributesWholeBlock())
                return GraphicsFrameError::InvalidInput;

            const auto end = pending.begin() + static_cast<std::ptrdiff_t>(pendingCount);
            if (std::any_of(pending.begin(), end, [&](const Pending& entry) {
                    return entry.allocation->get() == allocation.get();
                })) continue;
            const std::size_t bytes = allocation->capacity();
            if (bytes > maxValue - total) return GraphicsFrameError::Capacity;
            total += bytes;
            const auto* sharedExt = dynamic_cast<const GraphicsSharedAllocation*>(allocation.get());
            Pending& entry = pending[pendingCount++];
            entry.allocation = &allocation;
            // A Local heap block becomes owned by the frames that reference it, like an adopted vector.
            entry.chargeOrigin = origin == GraphicsAllocationOrigin::Borrowed ? GraphicsAllocationOrigin::Borrowed
                                                                              : GraphicsAllocationOrigin::Adopted;
            entry.bytes = bytes;
            entry.mappedBytes = sharedExt != nullptr ? sharedExt->mappedBytes() : 0U;
            entry.mappedRegions = sharedExt != nullptr ? 1U : 0U;
            entry.footprint = roundedFootprint(std::max(bytes, entry.mappedBytes), m_pageSize);
            if (m_adaptive && (entry.footprint == 0U || entry.footprint > maxValue - totalFootprint))
                return GraphicsFrameError::Capacity;
            totalFootprint += entry.footprint;
        }
        if (pendingCount == 0U) return std::size_t{0};
        if (!canCommitLocked(totalFootprint, total, producerIt->second)) return GraphicsFrameError::Capacity;

        std::size_t created = 0;
        for (; created < pendingCount; ++created)
        {
            Pending& entry = pending[created];
            entry.admission = shouldForceAllocationFailure() ? nullptr
                : ManagedExternalAdmission::create(m_domainId, weak_from_this(), producerId, entry.chargeOrigin,
                                                   entry.bytes, entry.mappedBytes, entry.mappedRegions);
            if (!entry.admission) break;
        }

        std::size_t claimed = 0;
        if (created == pendingCount)
        {
            while (claimed < pendingCount && ManagedAllocator::claimAdmission(*pending[claimed].allocation))
                ++claimed;
        }

        ProducerRecord& producer = producerIt->second;
        if (claimed == pendingCount
            && ensureCapacityLocked(producer, total, toFreeHead, admissionLimitLocked(producer, total)))
        {
            accountCommitmentLocked(totalFootprint);
            for (std::size_t index = 0; index < pendingCount; ++index)
            {
                const Pending& entry = pending[index];
                entry.admission->footprint = entry.footprint;
                addExternalChargeLocked(producer, entry.chargeOrigin, entry.bytes, entry.mappedBytes, entry.mappedRegions);
                ManagedAllocator::completeClaim(*entry.allocation, entry.admission);
            }
            result = total;
        }
        else
        {
            for (std::size_t index = 0; index < claimed; ++index)
                ManagedAllocator::abandonClaim(*pending[index].allocation);
            for (std::size_t index = 0; index < created; ++index)
                pending[index].admission->destroySelf();
            if (created != pendingCount) result = GraphicsFrameError::Allocation;
            else if (claimed != pendingCount) result = GraphicsFrameError::InvalidInput;
            else result = GraphicsFrameError::Capacity;
        }
        for (auto* block = toFreeHead; block != nullptr; block = block->m_next) queueBrokerFreeLocked(block);
    }

    dispatchAndDestroyFreeChain(toFreeHead);
    return result;
}

void ManagedArena::recordImport(const std::uint64_t producerId, const GraphicsImportCounters& counters) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_globalImports += counters;
    const auto it = m_producers.find(producerId);
    if (it != m_producers.end()) it->second.imports += counters;
}

void ManagedArena::markPublished(ManagedArenaBlock* const allocation) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!unlinkWritableLocked(allocation)) return;

    const std::size_t bytes = allocation->capacity();
    m_globalWritableBytes -= bytes;
    m_globalPublishedBytes += bytes;

    const auto it = m_producers.find(allocation->producerId());
    if (it != m_producers.end())
    {
        it->second.writableBytes -= bytes;
        it->second.publishedBytes += bytes;
    }
    m_quiesceCv.notify_all();
}

bool ManagedArena::retireOrFree(ManagedArenaBlock* const allocation) noexcept
{
    PendingSingleBrokerEvent pendingEvent;
    bool keepAlive = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::size_t bytes = allocation->capacity();
        const bool isShared = allocation->isSharedBacking();
        const std::size_t mapped = isShared ? allocation->mappedBytesForArena() : 0U;
        const auto it = m_producers.find(allocation->producerId());

        if (allocation->m_brokerManaged && allocation->m_brokerQuarantined && !m_shuttingDown)
        {
            // An uncertain epoch may still map this storage: keep it charged and alive until the broker
            // clears the quarantine with a death proof or shuts down.
            allocation->m_brokerQuarantineHeld = true;
            keepAlive = true;
        }
        else if (allocation->m_brokerManaged)
        {
            const bool wasWritable = unlinkWritableLocked(allocation);
            if (wasWritable)
            {
                m_globalWritableBytes -= bytes;
                if (it != m_producers.end()) it->second.writableBytes -= bytes;
                m_quiesceCv.notify_all();
            }
            else if (allocation->m_brokerQuarantined)
            {
                m_globalQuarantinedBytes -= bytes;
                if (it != m_producers.end()) it->second.quarantinedBytes -= bytes;
            }
            else
            {
                m_globalPublishedBytes -= bytes;
                if (it != m_producers.end()) it->second.publishedBytes -= bytes;
            }

            if (!allocation->m_brokerPinned && !allocation->m_brokerQuarantined && !allocation->m_brokerRetired
                && allocation->m_brokerFixedSet && !m_shuttingDown
                && it != m_producers.end() && it->second.active)
            {
                // Keep the fixed backing charged inside writableBytes and out of the trimmable idle list
                // until its set regrants it or releases the set.
                it->second.writableBytes += bytes;
                m_globalWritableBytes += bytes;
                allocation->m_brokerFixedHeld = true;
                const std::uint64_t seq = ++allocation->m_brokerArenaSeq;
                pendingEvent = PendingSingleBrokerEvent{
                    allocation->m_brokerObserver,
                    allocation->m_brokerId,
                    allocation->m_brokerAllocationId,
                    BrokerArenaEventKind::FixedReturned,
                    seq,
                    true
                };
                keepAlive = true;
            }
            else if (!allocation->m_brokerPinned && !allocation->m_brokerQuarantined && !allocation->m_brokerRetired
                && !m_shuttingDown && canRetainIdleLocked() && it != m_producers.end() && it->second.active)
            {
                insertIdleSortedLocked(it->second, allocation);
                it->second.idleBytes += bytes;
                m_globalIdleBytes += bytes;
                if (isShared)
                {
                    it->second.mappedIdleBytes += mapped;
                    m_globalMappedIdleBytes += mapped;
                }
                const std::uint64_t seq = ++allocation->m_brokerArenaSeq;
                pendingEvent = PendingSingleBrokerEvent{
                    allocation->m_brokerObserver,
                    allocation->m_brokerId,
                    allocation->m_brokerAllocationId,
                    BrokerArenaEventKind::BecameIdle,
                    seq,
                    true
                };
                keepAlive = true;
            }
            else
            {
                unlinkBrokerBlockLocked(allocation);
                if (isShared)
                {
                    m_globalMappedBytes -= mapped;
                    --m_globalMappedRegions;
                    if (it != m_producers.end())
                    {
                        it->second.mappedBytes -= mapped;
                        --it->second.mappedRegions;
                    }
                }
                const std::uint64_t seq = ++allocation->m_brokerArenaSeq;
                pendingEvent = PendingSingleBrokerEvent{
                    allocation->m_brokerObserver,
                    allocation->m_brokerId,
                    allocation->m_brokerAllocationId,
                    BrokerArenaEventKind::Freed,
                    seq,
                    true
                };
                if (it != m_producers.end())
                {
                    eraseRetiredProducerIfEmptyLocked(it);
                }
                detachBackingLocked(*allocation);
                keepAlive = false;
            }
        }
        else
        {
            const bool wasWritable = unlinkWritableLocked(allocation);
            if (wasWritable)
            {
                m_globalWritableBytes -= bytes;
                if (it != m_producers.end()) it->second.writableBytes -= bytes;
                m_quiesceCv.notify_all();
            }
            else
            {
                m_globalPublishedBytes -= bytes;
                if (it != m_producers.end()) it->second.publishedBytes -= bytes;
            }

            if (!m_shuttingDown && canRetainIdleLocked() && it != m_producers.end() && it->second.active)
            {
                insertIdleSortedLocked(it->second, allocation);
                it->second.idleBytes += bytes;
                m_globalIdleBytes += bytes;
                if (isShared)
                {
                    it->second.mappedIdleBytes += mapped;
                    m_globalMappedIdleBytes += mapped;
                }
                return true;
            }

            if (isShared)
            {
                m_globalMappedBytes -= mapped;
                --m_globalMappedRegions;
                if (it != m_producers.end())
                {
                    it->second.mappedBytes -= mapped;
                    --it->second.mappedRegions;
                }
            }
            if (it != m_producers.end())
            {
                eraseRetiredProducerIfEmptyLocked(it);
            }
            detachBackingLocked(*allocation);
            return false;
        }
    }

    dispatchSingleBrokerEvent(pendingEvent);
    return keepAlive;
}

void ManagedArena::releaseExternal(
    const std::uint64_t producerId, const GraphicsAllocationOrigin origin, const std::size_t bytes,
    const std::size_t mappedBytes, const std::size_t mappedRegions, const std::size_t footprint) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (footprint != 0U)
    {
        m_footprint -= footprint;
        ++m_commitmentRevision;
    }
    if (origin == GraphicsAllocationOrigin::Adopted)
    {
        m_globalAdoptedBytes -= bytes;
    }
    else
    {
        m_globalBorrowedBytes -= bytes;
    }
    m_globalMappedBytes -= mappedBytes;
    m_globalMappedRegions -= mappedRegions;

    const auto it = m_producers.find(producerId);
    if (it != m_producers.end())
    {
        if (origin == GraphicsAllocationOrigin::Adopted)
        {
            it->second.adoptedBytes -= bytes;
        }
        else
        {
            it->second.borrowedBytes -= bytes;
        }
        it->second.mappedBytes -= mappedBytes;
        it->second.mappedRegions -= mappedRegions;
        eraseRetiredProducerIfEmptyLocked(it);
    }
}

GraphicsEngineStats ManagedArena::stats(const bool includeProducers) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    GraphicsEngineStats out;
    out.globalBudgetBytes = effectiveBudgetLocked();
    out.commitmentBytes = m_footprint;
    out.destructionPendingBytes = m_destructionPendingBytes;
    out.writableBytes = m_globalWritableBytes;
    out.publishedBytes = m_globalPublishedBytes;
    out.idleBytes = m_globalIdleBytes;
    out.quarantinedBytes = m_globalQuarantinedBytes;
    out.adoptedBytes = m_globalAdoptedBytes;
    out.borrowedBytes = m_globalBorrowedBytes;
    out.managedBytes = m_globalWritableBytes + m_globalPublishedBytes + m_globalIdleBytes
                       + m_globalQuarantinedBytes + m_globalAdoptedBytes + m_globalBorrowedBytes;
    out.mappedBytes = m_globalMappedBytes;
    out.mappedIdleBytes = m_globalMappedIdleBytes;
    out.mappedRegions = m_globalMappedRegions;
    out.grantedCredits = m_globalGrantedCredits;
    out.activeProducers = m_activeProducers;
    out.attachedViewers = m_viewers.size();
    out.imports = m_globalImports;
    if (!includeProducers) return out;
    out.producers.reserve(m_producers.size());
    for (const auto& [id, producer] : m_producers)
    {
        GraphicsProducerStats pStats;
        pStats.id = id;
        pStats.name = producer.name;
        pStats.reservedBytes = producer.reservedBytes;
        pStats.maxBytes = producer.maxBytes;
        pStats.writableBytes = producer.writableBytes;
        pStats.publishedBytes = producer.publishedBytes;
        pStats.idleBytes = producer.idleBytes;
        pStats.quarantinedBytes = producer.quarantinedBytes;
        pStats.adoptedBytes = producer.adoptedBytes;
        pStats.borrowedBytes = producer.borrowedBytes;
        pStats.managedBytes = producer.managedBytes();
        pStats.mappedBytes = producer.mappedBytes;
        pStats.mappedIdleBytes = producer.mappedIdleBytes;
        pStats.mappedRegions = producer.mappedRegions;
        pStats.grantedCredits = producer.grantedCredits;
        pStats.imports = producer.imports;
        out.producers.push_back(std::move(pStats));
    }
    std::sort(out.producers.begin(), out.producers.end(),
              [](const GraphicsProducerStats& lhs, const GraphicsProducerStats& rhs) {
                  return lhs.id < rhs.id;
              });
    return out;
}

void ManagedArena::beginShutdown() noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_shuttingDown = true;
}

void ManagedArena::shutdown() noexcept
{
    ManagedArenaBlock* toFreeHead = nullptr;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_shuttingDown = true;
        const std::thread::id selfThread = std::this_thread::get_id();
        m_quiesceCv.wait(lock, [&]() noexcept {
            for (const InFlightCreate* cur = m_inFlightHead; cur != nullptr; cur = cur->next)
            {
                if (cur->threadId != selfThread) return false;
            }
            for (const ManagedArenaBlock* cur = m_writableHead; cur != nullptr; cur = cur->m_next)
            {
                if (cur->m_brokerManaged) continue;
                if (cur->reserveThread() != selfThread) return false;
            }
            return true;
        });

        m_viewers.clear();
        m_activeProducers = 0;
        m_globalGrantedCredits = 0;

        for (auto& [id, producer] : m_producers)
        {
            (void)id;
            producer.active = false;
            producer.reservedBytes = 0;
            producer.grantedCredits = 0;
            while (producer.idleHead != nullptr)
            {
                ManagedArenaBlock* block = producer.idleHead;
                unlinkIdleLocked(producer, block);
                deductIdleBlockLocked(producer, block);
                queueBrokerFreeLocked(block);
                pushToFreeChain(toFreeHead, block);
            }
        }

        // Remaining broker blocks are still retained by GraphicsAllocationRef holders; mark them
        // retired and detach them from the arena index so each frees when its last ref drops.
        ManagedArenaBlock* brokerCur = m_brokerBlocksHead;
        while (brokerCur != nullptr)
        {
            ManagedArenaBlock* next = brokerCur->m_brokerNext;
            brokerCur->m_brokerRetired = true;
            brokerCur->m_brokerPinned = false;
            if (brokerCur->m_brokerQuarantineHeld)
            {
                releaseQuarantineHeldLocked(brokerCur);
                pushToFreeChain(toFreeHead, brokerCur);
            }
            else if (brokerCur->m_brokerFixedHeld)
            {
                releaseFixedHeldLocked(brokerCur);
                pushToFreeChain(toFreeHead, brokerCur);
            }
            else
            {
                unlinkBrokerBlockLocked(brokerCur);
            }
            brokerCur = next;
        }
        m_brokerBlocksByKey.clear();

        for (auto it = m_producers.begin(); it != m_producers.end();)
        {
            if (it->second.managedBytes() == 0U && it->second.grantedCredits == 0U)
            {
                it = m_producers.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    dispatchAndDestroyFreeChain(toFreeHead);
}

std::uint64_t ManagedArena::registerBroker() noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_nextBrokerId++;
}

GraphicsResult<BrokerAllocateResult> ManagedArena::brokerAllocateShared(
    const std::uint64_t brokerId,
    const std::uint64_t producerId,
    const std::size_t bytes,
    const std::size_t alignment,
    const std::uint64_t allocationId,
    const std::uint64_t pinEpoch,
    std::weak_ptr<BrokerArenaObserver> observer,
    Ipc::SharedRegion::CreateFailure& commitmentFailure, GraphicsResourceEvidence* const evidence)
{
    if (brokerId == 0U || allocationId == 0U || !GraphicsSharedAllocation::canAllocateSize(bytes, alignment))
    {
        return GraphicsFrameError::InvalidInput;
    }

    BrokerArenaEventBatch events;
    ScopedBrokerEventCollector collector(brokerId, events);

    const std::thread::id callerThread = std::this_thread::get_id();
    ManagedArenaBlock* toFreeHead = nullptr;
    const auto footprint = backingFootprint(ManagedBackingKind::Shared, bytes, alignment);
    InFlightCreate inFlight{callerThread, bytes, footprint, ManagedBackingKind::Shared};

    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        ProducerRecord& producer = producerIt->second;
        if (!canCommitLocked(footprint, bytes, producer)
            || !ensureCapacityLocked(producer, bytes, toFreeHead, admissionLimitLocked(producer, bytes)))
        {
            if (evidence) *evidence = resourceEvidenceLocked(capacityCauseLocked(producer, bytes, footprint));
            // Blocks evicted before the refusal are already out of the idle lists and must still be destroyed.
            for (ManagedArenaBlock* evicted = toFreeHead; evicted != nullptr; evicted = evicted->m_next)
            {
                queueBrokerFreeLocked(evicted);
            }
            lock.unlock();
            {
                // An error carries no event batch back to the broker, so the evicted broker blocks report
                // their Freed to the observer directly instead of into this call's batch.
                const std::uint64_t previousBrokerId = gCollectingBrokerId;
                BrokerArenaEventBatch* const previousEvents = gCollectedBrokerEvents;
                gCollectingBrokerId = 0U;
                gCollectedBrokerEvents = nullptr;
                dispatchAndDestroyFreeChain(toFreeHead);
                gCollectingBrokerId = previousBrokerId;
                gCollectedBrokerEvents = previousEvents;
            }
            return GraphicsFrameError::Capacity;
        }
        for (ManagedArenaBlock* evicted = toFreeHead; evicted != nullptr; evicted = evicted->m_next)
        {
            queueBrokerFreeLocked(evicted);
        }

        producer.writableBytes += bytes;
        m_globalWritableBytes += bytes;
        accountCommitmentLocked(footprint);
        linkInFlightLocked(inFlight);
    }

    dispatchAndDestroyFreeChain(toFreeHead);

    GraphicsSharedAllocation* created = nullptr;
    bool platformFailure = false;
    if (!shouldForceAllocationFailure())
    {
        created = GraphicsSharedAllocation::createForArena(
            weak_from_this(), m_domainId, producerId, bytes, alignment, 1U, callerThread,
            m_adaptive ? &commitmentFailure : nullptr, &platformFailure);
        if (created == nullptr && forcedBackingStoreFailure(bytes))
            commitmentFailure = Ipc::SharedRegion::CreateFailure::BackingStoreCapacity;
    }

    BrokerBlockMap::node_type brokerIndexNode;
    if (created != nullptr)
    {
        if (shouldForceAllocationFailure())
        {
            created->destroySelf();
            created = nullptr;
        }
        else
        {
            try
            {
                BrokerBlockMap tmp;
                tmp.emplace(BrokerBlockKey{brokerId, allocationId}, created);
                brokerIndexNode = tmp.extract(tmp.begin());
            }
            catch (const std::bad_alloc&)
            {
                created->destroySelf();
                created = nullptr;
            }
        }
    }

    bool commitOk = false;
    GraphicsFrameError error = GraphicsFrameError::Allocation;
    std::uint64_t arenaSeq = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        unlinkInFlightLocked(inFlight);
        if (m_adaptive) ++m_commitmentRevision;

        if (created == nullptr)
        {
            if (evidence) *evidence = resourceEvidenceLocked(platformFailure
                ? GraphicsResourceCause::PlatformAllocation : GraphicsResourceCause::InternalFailure);
            rollbackWritableChargeLocked(producerId, bytes);
            if (commitmentFailure != Ipc::SharedRegion::CreateFailure::Platform)
                error = GraphicsFrameError::Capacity;
        }
        else if (m_shuttingDown)
        {
            rollbackWritableChargeLocked(producerId, bytes);
            error = GraphicsFrameError::Disconnected;
        }
        else
        {
            const auto producerIt = m_producers.find(producerId);
            if (producerIt == m_producers.end() || !producerIt->second.active)
            {
                rollbackWritableChargeLocked(producerId, bytes);
                error = GraphicsFrameError::Disconnected;
            }
            else
            {
                bool reservedIndex = false;
                try
                {
                    m_brokerBlocksByKey.reserve(m_brokerBlocksByKey.size() + 1U);
                    reservedIndex = true;
                }
                catch (const std::bad_alloc&)
                {
                    if (evidence) *evidence = resourceEvidenceLocked(GraphicsResourceCause::InternalFailure);
                    rollbackWritableChargeLocked(producerId, bytes);
                    error = GraphicsFrameError::Allocation;
                }
                if (reservedIndex)
                {
                    const std::size_t mapped = created->mappedBytesForArena();
                    producerIt->second.mappedBytes += mapped;
                    m_globalMappedBytes += mapped;
                    ++producerIt->second.mappedRegions;
                    ++m_globalMappedRegions;

                    created->m_brokerManaged = true;
                    created->m_brokerPinned = true;
                    created->m_brokerQuarantined = false;
                    created->m_brokerRetired = false;
                    created->m_brokerId = brokerId;
                    created->m_brokerAllocationId = allocationId;
                    created->m_brokerPinEpoch = pinEpoch;
                    created->m_brokerArenaSeq = 1U;
                    created->m_brokerObserver = std::move(observer);
                    arenaSeq = created->m_brokerArenaSeq;
                    linkBrokerBlockLocked(created, std::move(brokerIndexNode));
                    commitBackingLocked(*created, inFlight);
                linkWritableLocked(created);
                    commitOk = true;
                }
            }
        }
        if (!commitOk && created)
        {
            created->m_commitmentBytes = footprint;
            detachBackingLocked(*created);
        }
        m_quiesceCv.notify_all();
    }

    if (!commitOk)
    {
        // The caller receives only the error, so any Freed events collected
        // from blocks evicted before this failure must reach their observers
        // directly instead of disappearing with the unreturned batch.
        const std::uint64_t previousBrokerId = gCollectingBrokerId;
        BrokerArenaEventBatch* const previousEvents = gCollectedBrokerEvents;
        gCollectingBrokerId = 0U;
        gCollectedBrokerEvents = nullptr;
        events.notifyAndDestroyFreedBlocks();
        gCollectingBrokerId = previousBrokerId;
        gCollectedBrokerEvents = previousEvents;
        if (created) created->destroyAccounted();
        else releaseCommitment(footprint, 0U);
        return error;
    }

    return BrokerAllocateResult{GraphicsAllocationRef::adoptNew(created), arenaSeq, std::move(events)};
}

GraphicsResult<BrokerAllocateBatchResult> ManagedArena::brokerAllocateFixedBatch(
    const std::uint64_t brokerId,
    const std::uint64_t producerId,
    const std::size_t bytes,
    const std::size_t alignment,
    const std::uint64_t firstAllocationId,
    const std::size_t count,
    const std::size_t managementBytes,
    const std::uint64_t pinEpoch,
    std::weak_ptr<BrokerArenaObserver> observer,
    Ipc::SharedRegion::CreateFailure& commitmentFailure,
    GraphicsResourceEvidence* const evidence)
{
    // The caller reserves one contiguous nonzero ID range, so the whole range is
    // validated in O(1): a zero first ID or a wrap into zero refuses the batch.
    if (brokerId == 0U || firstAllocationId == 0U || count == 0U
        || count - 1U > (std::numeric_limits<std::uint64_t>::max)() - firstAllocationId
        || !GraphicsSharedAllocation::canAllocateSize(bytes, alignment))
    {
        return GraphicsFrameError::InvalidInput;
    }

    const auto footprint = backingFootprint(ManagedBackingKind::Shared, bytes, alignment);
    const auto managementExceedsLocked = [&](const ProducerRecord& producer) noexcept {
        return managementBytes > reclaimTargetLocked()
            || (producer.maxBytes && managementBytes > *producer.maxBytes);
    };
    if (count > (std::numeric_limits<std::size_t>::max)() / bytes
        || (footprint != 0U && count > (std::numeric_limits<std::size_t>::max)() / footprint))
    {
        // An overflowing total must not hide a simultaneous management refusal:
        // evaluate the same gate under the lock so only a list that itself
        // exceeds the budget reports MetadataExhaustion. An overflowing total
        // whose management storage fits keeps the ordinary Capacity outcome
        // and evidence, as does a missing producer.
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_shuttingDown)
        {
            const auto producerIt = m_producers.find(producerId);
            if (producerIt != m_producers.end() && producerIt->second.active
                && managementExceedsLocked(producerIt->second))
            {
                if (evidence) *evidence = resourceEvidenceLocked(GraphicsResourceCause::MetadataExhaustion);
            }
        }
        return GraphicsFrameError::Capacity;
    }
    const std::size_t totalBytes = bytes * count;
    const std::size_t totalFootprint = footprint * count;

    BrokerArenaEventBatch events;
    ScopedBrokerEventCollector collector(brokerId, events);

    const std::thread::id callerThread = std::this_thread::get_id();
    ManagedArenaBlock* toFreeHead = nullptr;
    InFlightCreate inFlight{callerThread, totalBytes, totalFootprint, ManagedBackingKind::Shared};

    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        ProducerRecord& producer = producerIt->second;
        // Management storage is feasible on its own against the reclaim target,
        // independent of payload size: comparing against the payload admission
        // limit would refuse a floor-sized payload whose metadata fits the
        // effective budget while admitting the same count with a larger payload.
        // The reclaim target is the effective budget while admission is open and
        // covering, and the adaptive floor (or fixed global budget) otherwise.
        // The estimate never consumes payload budget, so an exactly fitting
        // payload keeps fitting; a count whose lists and records alone exceed
        // the target is refused here, before any block is created or evicted.
        if (managementExceedsLocked(producer))
        {
            // Only this gate reports MetadataExhaustion; the caller keeps the
            // ordinary Capacity outcome and can tell the two refusals apart.
            if (evidence) *evidence = resourceEvidenceLocked(GraphicsResourceCause::MetadataExhaustion);
            return GraphicsFrameError::Capacity;
        }
        if (!canCommitLocked(totalFootprint, totalBytes, producer)
            || !ensureCapacityLocked(producer, totalBytes, toFreeHead, admissionLimitLocked(producer, totalBytes)))
        {
            if (evidence) *evidence = resourceEvidenceLocked(capacityCauseLocked(producer, totalBytes, totalFootprint));
            for (ManagedArenaBlock* evicted = toFreeHead; evicted != nullptr; evicted = evicted->m_next)
            {
                queueBrokerFreeLocked(evicted);
            }
            lock.unlock();
            {
                const std::uint64_t previousBrokerId = gCollectingBrokerId;
                BrokerArenaEventBatch* const previousEvents = gCollectedBrokerEvents;
                gCollectingBrokerId = 0U;
                gCollectedBrokerEvents = nullptr;
                dispatchAndDestroyFreeChain(toFreeHead);
                gCollectingBrokerId = previousBrokerId;
                gCollectedBrokerEvents = previousEvents;
            }
            return GraphicsFrameError::Capacity;
        }
        for (ManagedArenaBlock* evicted = toFreeHead; evicted != nullptr; evicted = evicted->m_next)
        {
            queueBrokerFreeLocked(evicted);
        }

        producer.writableBytes += totalBytes;
        m_globalWritableBytes += totalBytes;
        accountCommitmentLocked(totalFootprint);
        linkInFlightLocked(inFlight);
    }

    dispatchAndDestroyFreeChain(toFreeHead);

    std::vector<GraphicsSharedAllocation*> created;
    std::vector<BrokerBlockMap::node_type> brokerNodes;
    bool platformFailure = false;
    bool createOk = true;
    try
    {
        created.reserve(count);
        brokerNodes.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            GraphicsSharedAllocation* block = nullptr;
            if (!shouldForceAllocationFailure())
            {
                block = GraphicsSharedAllocation::createForArena(
                    weak_from_this(), m_domainId, producerId, bytes, alignment, 1U, callerThread,
                    m_adaptive ? &commitmentFailure : nullptr, &platformFailure);
                if (block == nullptr && forcedBackingStoreFailure(bytes))
                    commitmentFailure = Ipc::SharedRegion::CreateFailure::BackingStoreCapacity;
            }
            if (block == nullptr || shouldForceAllocationFailure())
            {
                if (block != nullptr) block->destroySelf();
                createOk = false;
                break;
            }
            BrokerBlockMap tmp;
            tmp.emplace(BrokerBlockKey{brokerId, firstAllocationId + static_cast<std::uint64_t>(i)}, block);
            brokerNodes.push_back(tmp.extract(tmp.begin()));
            created.push_back(block);
        }
    }
    catch (const std::bad_alloc&)
    {
        createOk = false;
    }

    bool commitOk = false;
    GraphicsFrameError error = GraphicsFrameError::Allocation;
    BrokerAllocateBatchResult batchResult;
    const InFlightCreate perBlockInFlight{callerThread, bytes, footprint, ManagedBackingKind::Shared};
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        unlinkInFlightLocked(inFlight);
        if (m_adaptive) ++m_commitmentRevision;

        if (!createOk)
        {
            if (evidence) *evidence = resourceEvidenceLocked(platformFailure
                ? GraphicsResourceCause::PlatformAllocation : GraphicsResourceCause::InternalFailure);
            rollbackWritableChargeLocked(producerId, totalBytes);
            if (commitmentFailure != Ipc::SharedRegion::CreateFailure::Platform)
                error = GraphicsFrameError::Capacity;
        }
        else if (m_shuttingDown)
        {
            rollbackWritableChargeLocked(producerId, totalBytes);
            error = GraphicsFrameError::Disconnected;
        }
        else
        {
            const auto producerIt = m_producers.find(producerId);
            if (producerIt == m_producers.end() || !producerIt->second.active)
            {
                rollbackWritableChargeLocked(producerId, totalBytes);
                error = GraphicsFrameError::Disconnected;
            }
            else
            {
                bool reserved = false;
                try
                {
                    m_brokerBlocksByKey.reserve(m_brokerBlocksByKey.size() + count);
                    batchResult.allocations.reserve(count);
                    batchResult.arenaSeqs.reserve(count);
                    reserved = true;
                }
                catch (const std::bad_alloc&)
                {
                    if (evidence) *evidence = resourceEvidenceLocked(GraphicsResourceCause::InternalFailure);
                    rollbackWritableChargeLocked(producerId, totalBytes);
                    error = GraphicsFrameError::Allocation;
                }
                if (reserved)
                {
                    for (std::size_t i = 0; i < count; ++i)
                    {
                        GraphicsSharedAllocation* const block = created[i];
                        const std::size_t mapped = block->mappedBytesForArena();
                        producerIt->second.mappedBytes += mapped;
                        m_globalMappedBytes += mapped;
                        ++producerIt->second.mappedRegions;
                        ++m_globalMappedRegions;

                        block->m_brokerManaged = true;
                        block->m_brokerFixedSet = true;
                        block->m_brokerFixedHeld = false;
                        block->m_brokerPinned = true;
                        block->m_brokerQuarantined = false;
                        block->m_brokerRetired = false;
                        block->m_brokerId = brokerId;
                        block->m_brokerAllocationId = firstAllocationId + static_cast<std::uint64_t>(i);
                        block->m_brokerPinEpoch = pinEpoch;
                        block->m_brokerArenaSeq = 1U;
                        block->m_brokerObserver = observer;
                        linkBrokerBlockLocked(block, std::move(brokerNodes[i]));
                        commitBackingLocked(*block, perBlockInFlight);
                        linkWritableLocked(block);
                        batchResult.allocations.push_back(GraphicsAllocationRef::adoptNew(block));
                        batchResult.arenaSeqs.push_back(1U);
                    }
                    commitOk = true;
                }
            }
        }
        if (!commitOk)
        {
            for (GraphicsSharedAllocation* const block : created)
            {
                block->m_commitmentBytes = footprint;
                detachBackingLocked(*block);
            }
        }
        m_quiesceCv.notify_all();
    }

    if (!commitOk)
    {
        const std::uint64_t previousBrokerId = gCollectingBrokerId;
        BrokerArenaEventBatch* const previousEvents = gCollectedBrokerEvents;
        gCollectingBrokerId = 0U;
        gCollectedBrokerEvents = nullptr;
        events.notifyAndDestroyFreedBlocks();
        gCollectingBrokerId = previousBrokerId;
        gCollectedBrokerEvents = previousEvents;
        for (GraphicsSharedAllocation* const block : created)
        {
            block->destroyAccounted();
        }
        const std::size_t uncreatedFootprint = (count - created.size()) * footprint;
        if (uncreatedFootprint != 0U) releaseCommitment(uncreatedFootprint, 0U);
        return error;
    }

    batchResult.events = std::move(events);
    return batchResult;
}

BrokerRegrantResult ManagedArena::brokerRegrantFixed(
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint64_t pinEpoch) noexcept
{
    if (brokerId == 0U || allocationId == 0U) return {BrokerRegrantOutcome::CandidateUnavailable};
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return {BrokerRegrantOutcome::Disconnected};

    auto* const block = dynamic_cast<GraphicsSharedAllocation*>(findBrokerBlockLocked(brokerId, allocationId));
    if (block == nullptr || !block->m_brokerManaged || !block->m_brokerFixedSet || !block->m_brokerFixedHeld
        || block->m_brokerPinned || block->m_brokerQuarantined || block->m_brokerRetired
        || pinEpoch < block->m_brokerPinEpoch)
    {
        return {BrokerRegrantOutcome::CandidateUnavailable};
    }
    if (block->generation() >= (std::numeric_limits<std::uint32_t>::max)())
    {
        return {BrokerRegrantOutcome::CandidateUnavailable};
    }
    const auto producerIt = m_producers.find(block->producerId());
    if (producerIt == m_producers.end() || !producerIt->second.active)
    {
        return {BrokerRegrantOutcome::Disconnected};
    }

    // Bytes and commitment never left writableBytes while m_brokerFixedHeld was true,
    // so regranting a fixed-set slot succeeds regardless of current memory pressure.
    block->m_brokerFixedHeld = false;
    block->regrant(std::this_thread::get_id());
    block->m_brokerPinned = true;
    block->m_brokerPinEpoch = pinEpoch;
    const std::uint64_t seq = ++block->m_brokerArenaSeq;
    linkWritableLocked(block);

    return {BrokerRegrantOutcome::Granted, {GraphicsAllocationRef::adoptNew(block), seq, {}}};
}

BrokerRegrantResult ManagedArena::brokerRegrantIdle(
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint64_t pinEpoch, GraphicsResourceEvidence* const evidence) noexcept
{
    if (brokerId == 0U || allocationId == 0U) return {BrokerRegrantOutcome::CandidateUnavailable};
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return {BrokerRegrantOutcome::Disconnected};

    auto* const block = dynamic_cast<GraphicsSharedAllocation*>(findBrokerBlockLocked(brokerId, allocationId));
    if (block == nullptr || !block->m_brokerManaged || !block->m_inIdleList || block->m_brokerPinned
        || block->m_brokerQuarantined || block->m_brokerRetired || pinEpoch < block->m_brokerPinEpoch)
    {
        return {BrokerRegrantOutcome::CandidateUnavailable};
    }
    if (block->generation() >= (std::numeric_limits<std::uint32_t>::max)())
    {
        return {BrokerRegrantOutcome::CandidateUnavailable};
    }

    const auto producerIt = m_producers.find(block->producerId());
    if (producerIt == m_producers.end() || !producerIt->second.active)
    {
        return {BrokerRegrantOutcome::Disconnected};
    }

    ProducerRecord& producer = producerIt->second;
    const std::size_t capacity = block->capacity();
    if (!canReuseLocked(producer, capacity)) {
        if (evidence) *evidence = resourceEvidenceLocked(capacityCauseLocked(producer, capacity, 0U));
        return {BrokerRegrantOutcome::CommitmentDenied};
    }

    const std::size_t mapped = block->mappedBytesForArena();
    unlinkIdleLocked(producer, block);
    producer.idleBytes -= capacity;
    m_globalIdleBytes -= capacity;
    producer.mappedIdleBytes -= mapped;
    m_globalMappedIdleBytes -= mapped;
    producer.writableBytes += capacity;
    m_globalWritableBytes += capacity;

    block->regrant(std::this_thread::get_id());
    block->m_brokerPinned = true;
    block->m_brokerPinEpoch = pinEpoch;
    const std::uint64_t seq = ++block->m_brokerArenaSeq;
    linkWritableLocked(block);

    return {BrokerRegrantOutcome::Granted, {GraphicsAllocationRef::adoptNew(block), seq, {}}};
}

BrokerPinRetainResult ManagedArena::brokerPinAndRetain(
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint32_t expectedGeneration,
    const std::uint64_t pinEpoch) noexcept
{
    if (brokerId == 0U || allocationId == 0U || expectedGeneration == 0U) return {};
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return {};

    auto* const block = dynamic_cast<GraphicsSharedAllocation*>(findBrokerBlockLocked(brokerId, allocationId));
    if (block == nullptr || !block->m_brokerManaged || block->m_inIdleList
        || block->m_brokerQuarantined || block->m_brokerRetired
        || block->generation() != expectedGeneration
        || block->state() != GraphicsAllocationState::Published
        || block->loadPublishedGeneration() != expectedGeneration
        || pinEpoch < block->m_brokerPinEpoch)
    {
        return {false, {}, block != nullptr ? block->m_brokerArenaSeq : 0U};
    }

    GraphicsAllocationRef retained = block->tryRetainFromBroker();
    if (!retained)
    {
        return {false, {}, block->m_brokerArenaSeq};
    }

    block->m_brokerPinned = true;
    block->m_brokerPinEpoch = pinEpoch;
    const std::uint64_t seq = ++block->m_brokerArenaSeq;
    return {true, std::move(retained), seq};
}

BrokerPinResult ManagedArena::brokerUpdatePin(
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint64_t pinEpoch,
    const bool pinned,
    const bool quarantined,
    const bool retired,
    GraphicsAllocationRef refToRelease) noexcept
{
    BrokerPinResult result;
    if (brokerId == 0U || allocationId == 0U)
    {
        refToRelease = {};
        return result;
    }

    ScopedBrokerEventCollector collector(brokerId, result.events);
    ManagedArenaBlock* idleToFree = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto* const block = dynamic_cast<GraphicsSharedAllocation*>(findBrokerBlockLocked(brokerId, allocationId));
        if (block == nullptr || !block->m_brokerManaged)
        {
            result.outcome = BrokerPinOutcome::Freed;
        }
        else if (pinEpoch < block->m_brokerPinEpoch)
        {
            // A newer broker state transition already superseded this pin update.
            result.outcome = BrokerPinOutcome::Retained;
            result.arenaSeq = block->m_brokerArenaSeq;
        }
        else
        {
            const std::size_t bytes = block->capacity();
            const auto it = m_producers.find(block->producerId());

            block->m_brokerPinEpoch = pinEpoch;
            block->m_brokerPinned = pinned;
            if (retired) block->m_brokerRetired = true;

            if (quarantined && !block->m_brokerQuarantined)
            {
                block->m_brokerQuarantined = true;
                if (unlinkWritableLocked(block))
                {
                    m_globalWritableBytes -= bytes;
                    m_globalQuarantinedBytes += bytes;
                    if (it != m_producers.end())
                    {
                        it->second.writableBytes -= bytes;
                        it->second.quarantinedBytes += bytes;
                    }
                    m_quiesceCv.notify_all();
                }
                else if (block->m_brokerFixedHeld)
                {
                    block->m_brokerFixedHeld = false;
                    m_globalWritableBytes -= bytes;
                    m_globalQuarantinedBytes += bytes;
                    if (it != m_producers.end())
                    {
                        it->second.writableBytes -= bytes;
                        it->second.quarantinedBytes += bytes;
                    }
                    block->m_brokerQuarantineHeld = true;
                }
                else if (block->m_inIdleList && it != m_producers.end())
                {
                    const std::size_t mapped = block->mappedBytesForArena();
                    unlinkIdleLocked(it->second, block);
                    it->second.idleBytes -= bytes;
                    m_globalIdleBytes -= bytes;
                    it->second.mappedIdleBytes -= mapped;
                    m_globalMappedIdleBytes -= mapped;
                    it->second.quarantinedBytes += bytes;
                    m_globalQuarantinedBytes += bytes;
                    block->m_brokerQuarantineHeld = true;
                }
                else
                {
                    m_globalPublishedBytes -= bytes;
                    m_globalQuarantinedBytes += bytes;
                    if (it != m_producers.end())
                    {
                        it->second.publishedBytes -= bytes;
                        it->second.quarantinedBytes += bytes;
                    }
                }
            }

            bool releasedHeld = false;
            if (!quarantined && block->m_brokerQuarantined)
            {
                if (block->m_brokerQuarantineHeld)
                {
                    releaseQuarantineHeldLocked(block);
                    releasedHeld = true;
                }
                else
                {
                    // Live holders remain: the bytes return to Published until the last reference drops.
                    block->m_brokerQuarantined = false;
                    m_globalQuarantinedBytes -= bytes;
                    m_globalPublishedBytes += bytes;
                    if (it != m_producers.end())
                    {
                        it->second.quarantinedBytes -= bytes;
                        it->second.publishedBytes += bytes;
                    }
                }
            }

            if (releasedHeld)
            {
                result.arenaSeq = block->m_brokerArenaSeq;
                result.outcome = BrokerPinOutcome::Freed;
                idleToFree = block;
            }
            else if (!block->m_brokerPinned && block->m_brokerFixedHeld
                && (block->m_brokerRetired || m_shuttingDown))
            {
                releaseFixedHeldLocked(block);
                result.arenaSeq = block->m_brokerArenaSeq;
                result.outcome = BrokerPinOutcome::Freed;
                idleToFree = block;
            }
            else if (!block->m_brokerPinned && block->m_inIdleList
                && (block->m_brokerQuarantined || block->m_brokerRetired || m_shuttingDown))
            {
                if (it != m_producers.end())
                {
                    unlinkIdleLocked(it->second, block);
                    deductIdleBlockLocked(it->second, block);
                }
                queueBrokerFreeLocked(block);
                if (it != m_producers.end())
                {
                    eraseRetiredProducerIfEmptyLocked(it);
                }
                result.arenaSeq = block->m_brokerArenaSeq;
                result.outcome = BrokerPinOutcome::Freed;
                idleToFree = block;
            }
            else
            {
                result.arenaSeq = ++block->m_brokerArenaSeq;
                result.outcome = BrokerPinOutcome::Retained;
            }
        }
    }

    if (idleToFree != nullptr)
    {
        idleToFree->m_prev = nullptr;
        idleToFree->m_next = nullptr;
        dispatchAndDestroyFreeChain(idleToFree);
    }
    refToRelease = {};

    result.events.forEach([&](const BrokerArenaEvent& ev) noexcept {
        if (ev.allocationId == allocationId && ev.arenaSeq > result.arenaSeq)
        {
            result.arenaSeq = ev.arenaSeq;
            if (ev.kind == BrokerArenaEventKind::BecameIdle)
            {
                result.outcome = BrokerPinOutcome::Idle;
            }
            else if (ev.kind == BrokerArenaEventKind::Freed)
            {
                result.outcome = BrokerPinOutcome::Freed;
            }
        }
    });
    return result;
}

GraphicsResult<Ipc::RegionDescriptor> ManagedArena::brokerExportReadOnlyDescriptor(
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint32_t expectedGeneration) const noexcept
{
    if (brokerId == 0U || allocationId == 0U || expectedGeneration == 0U)
    {
        return GraphicsFrameError::InvalidInput;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return GraphicsFrameError::Disconnected;
    auto* const block = dynamic_cast<GraphicsSharedAllocation*>(findBrokerBlockLocked(brokerId, allocationId));
    if (block == nullptr || !block->m_brokerManaged || block->m_inIdleList
        || block->m_brokerQuarantined || block->m_brokerRetired)
    {
        return GraphicsFrameError::InvalidInput;
    }
    if (block->generation() != expectedGeneration
        || block->state() != GraphicsAllocationState::Published
        || block->loadPublishedGeneration() != expectedGeneration)
    {
        return GraphicsFrameError::StaleGeneration;
    }
    auto desc = block->exportReadOnlyDescriptor();
    if (!desc.valid()) return GraphicsFrameError::Allocation;
    return desc;
}

GraphicsClassFeasibility ManagedArena::producerClassFeasibility(const std::uint64_t producerId, const std::size_t bytes) const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_producers.find(producerId);
    if (m_shuttingDown || it == m_producers.end() || !it->second.active)
        return GraphicsClassFeasibility::Disconnected;
    return bytes == 0U || (it->second.maxBytes && bytes > *it->second.maxBytes)
        ? GraphicsClassFeasibility::Unsupported : GraphicsClassFeasibility::Supported;
}

void ManagedArena::brokerAdjustGrantedCredits(const std::uint64_t producerId, const std::ptrdiff_t delta) noexcept
{
    if (delta == 0) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (delta > 0)
    {
        const auto udelta = static_cast<std::size_t>(delta);
        m_globalGrantedCredits += udelta;
        const auto it = m_producers.find(producerId);
        if (it != m_producers.end())
        {
            it->second.grantedCredits += udelta;
        }
    }
    else
    {
        const auto udelta = static_cast<std::size_t>(-delta);
        m_globalGrantedCredits = m_globalGrantedCredits >= udelta ? m_globalGrantedCredits - udelta : 0U;
        const auto it = m_producers.find(producerId);
        if (it != m_producers.end())
        {
            it->second.grantedCredits =
                it->second.grantedCredits >= udelta ? it->second.grantedCredits - udelta : 0U;
            eraseRetiredProducerIfEmptyLocked(it);
        }
    }
}

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
std::unique_ptr<GraphicsEngine> SharedArenaAccess::createSampledTestEngine(const std::size_t floorBytes)
{
    return std::unique_ptr<GraphicsEngine>(new GraphicsEngine(GraphicsEngine::Config::adaptive(floorBytes), false));
}

void SharedArenaAccess::sampleForTesting(
    const GraphicsEngine& engine, const MemoryBudgetSample& sample, const BudgetClock::time_point capturedAt,
    void (*duringRead)(void*) noexcept, void* const context)
{
    engine.m_arena->sampleMemory(&sample, capturedAt, duringRead, context);
}

std::optional<std::size_t> SharedArenaAccess::nativeBudgetForTesting(const GraphicsEngine& engine)
{
    return engine.m_arena->nativeBudgetForTesting();
}

#endif

void SharedArenaAccess::observeBudget(
    const std::shared_ptr<ManagedArena>& arena, std::weak_ptr<BrokerArenaObserver> observer)
{
    if (arena) arena->observeBudget(std::move(observer));
}

GraphicsResult<GraphicsAllocationRef> SharedArenaAccess::allocateShared(
    const GraphicsProducer& producer,
    const std::size_t bytes,
    const std::size_t alignment) noexcept
{
    auto arena = producer.m_arena.lock();
    if (!arena || producer.m_id == 0U) return GraphicsFrameError::Disconnected;
    return arena->allocateShared(producer.m_id, bytes, alignment);
}

GraphicsFrameContext SharedArenaAccess::createSharedContext(const GraphicsProducer& producer)
{
    auto arena = producer.m_arena.lock();
    if (!arena || producer.m_id == 0U) return GraphicsFrameContext(nullptr);
    auto allocator = std::make_shared<ManagedAllocator>(
        producer.m_arena, producer.m_id, arena->domainId(), ManagedBackingKind::Shared);
    return GraphicsFrameContext(std::move(allocator));
}

std::weak_ptr<ManagedArena> SharedArenaAccess::arenaOf(const GraphicsEngine& engine) noexcept
{
    return engine.m_arena;
}

std::weak_ptr<ManagedArena> SharedArenaAccess::arenaOf(const GraphicsProducer& producer) noexcept
{
    return producer.m_arena;
}

std::uint64_t SharedArenaAccess::producerIdOf(const GraphicsProducer& producer) noexcept
{
    return producer.m_id;
}

std::uint64_t SharedArenaAccess::domainIdOf(const std::shared_ptr<ManagedArena>& arena) noexcept
{
    return arena ? arena->domainId() : 0U;
}

std::uint64_t SharedArenaAccess::registerBroker(const std::shared_ptr<ManagedArena>& arena) noexcept
{
    return arena ? arena->registerBroker() : 0U;
}

GraphicsResult<BrokerAllocateResult> SharedArenaAccess::brokerAllocateShared(
    const std::shared_ptr<ManagedArena>& arena,
    const std::uint64_t brokerId,
    const std::uint64_t producerId,
    const std::size_t bytes,
    const std::size_t alignment,
    const std::uint64_t allocationId,
    const std::uint64_t pinEpoch,
    std::weak_ptr<BrokerArenaObserver> observer,
    Ipc::SharedRegion::CreateFailure* const commitmentFailure, GraphicsResourceEvidence* const evidence)
{
    auto ignored = Ipc::SharedRegion::CreateFailure::Platform;
    auto& failure = commitmentFailure ? *commitmentFailure : ignored;
    failure = Ipc::SharedRegion::CreateFailure::Platform;
    if (!arena) return GraphicsFrameError::Disconnected;
    return arena->brokerAllocateShared(
        brokerId, producerId, bytes, alignment, allocationId, pinEpoch, std::move(observer), failure, evidence);
}

GraphicsResult<BrokerAllocateBatchResult> SharedArenaAccess::brokerAllocateFixedBatch(
    const std::shared_ptr<ManagedArena>& arena,
    const std::uint64_t brokerId,
    const std::uint64_t producerId,
    const std::size_t bytes,
    const std::size_t alignment,
    const std::uint64_t firstAllocationId,
    const std::size_t count,
    const std::size_t managementBytes,
    const std::uint64_t pinEpoch,
    std::weak_ptr<BrokerArenaObserver> observer,
    Ipc::SharedRegion::CreateFailure* const commitmentFailure,
    GraphicsResourceEvidence* const evidence)
{
    if (!arena) return GraphicsFrameError::Disconnected;
    Ipc::SharedRegion::CreateFailure ignored = Ipc::SharedRegion::CreateFailure::Platform;
    return arena->brokerAllocateFixedBatch(
        brokerId, producerId, bytes, alignment, firstAllocationId, count, managementBytes, pinEpoch,
        std::move(observer), commitmentFailure ? *commitmentFailure : ignored, evidence);
}

BrokerRegrantResult SharedArenaAccess::brokerRegrantFixed(
    const std::shared_ptr<ManagedArena>& arena,
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint64_t pinEpoch) noexcept
{
    if (!arena) return {BrokerRegrantOutcome::Disconnected};
    return arena->brokerRegrantFixed(brokerId, allocationId, pinEpoch);
}

BrokerRegrantResult SharedArenaAccess::brokerRegrantIdle(
    const std::shared_ptr<ManagedArena>& arena,
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint64_t pinEpoch, GraphicsResourceEvidence* const evidence) noexcept
{
    if (!arena) return {BrokerRegrantOutcome::Disconnected};
    return arena->brokerRegrantIdle(brokerId, allocationId, pinEpoch, evidence);
}

BrokerPinRetainResult SharedArenaAccess::brokerPinAndRetain(
    const std::shared_ptr<ManagedArena>& arena,
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint32_t expectedGeneration,
    const std::uint64_t pinEpoch) noexcept
{
    if (!arena) return {};
    return arena->brokerPinAndRetain(brokerId, allocationId, expectedGeneration, pinEpoch);
}

BrokerPinResult SharedArenaAccess::brokerUpdatePin(
    const std::shared_ptr<ManagedArena>& arena,
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint64_t pinEpoch,
    const bool pinned,
    const bool quarantined,
    const bool retired,
    GraphicsAllocationRef refToRelease) noexcept
{
    if (!arena)
    {
        refToRelease = {};
        return {};
    }
    return arena->brokerUpdatePin(
        brokerId, allocationId, pinEpoch, pinned, quarantined, retired, std::move(refToRelease));
}

GraphicsResult<Ipc::RegionDescriptor> SharedArenaAccess::brokerExportReadOnlyDescriptor(
    const std::shared_ptr<ManagedArena>& arena,
    const std::uint64_t brokerId,
    const std::uint64_t allocationId,
    const std::uint32_t expectedGeneration) noexcept
{
    if (!arena) return GraphicsFrameError::Disconnected;
    return arena->brokerExportReadOnlyDescriptor(brokerId, allocationId, expectedGeneration);
}

void SharedArenaAccess::brokerAdjustGrantedCredits(
    const std::shared_ptr<ManagedArena>& arena,
    const std::uint64_t producerId,
    const std::ptrdiff_t delta) noexcept
{
    if (arena) arena->brokerAdjustGrantedCredits(producerId, delta);
}

GraphicsEngineStats SharedArenaAccess::globalStats(const std::shared_ptr<ManagedArena>& arena)
{
    return arena->stats(false);
}

std::optional<std::size_t> SharedArenaAccess::reclaimTargetBytes(
    const std::shared_ptr<ManagedArena>& arena) noexcept
{
    return arena ? arena->reclaimTargetBytes() : std::nullopt;
}

std::optional<std::size_t> SharedArenaAccess::reclaimExcessBytes(
    const std::shared_ptr<ManagedArena>& arena) noexcept
{
    return arena ? arena->reclaimExcessBytes() : std::nullopt;
}

std::size_t SharedArenaAccess::payloadChargeBytes(const std::shared_ptr<ManagedArena>& arena) noexcept
{
    return arena ? arena->payloadChargeBytes() : 0U;
}

GraphicsClassFeasibility SharedArenaAccess::producerClassFeasibility(
    const std::shared_ptr<ManagedArena>& arena,
    const std::uint64_t producerId,
    const std::size_t bytes) noexcept
{
    return arena ? arena->producerClassFeasibility(producerId, bytes)
                 : GraphicsClassFeasibility::Disconnected;
}

bool shouldForceAllocationFailure() noexcept
{
    return ::shouldForceAllocationFailure();
}

bool shouldForceRegistrationFailure() noexcept
{
    return ::shouldForceRegistrationFailure();
}

} // namespace graphics_backend_detail

GraphicsProducer::GraphicsProducer(
    const std::uint64_t id, std::string name,
    std::weak_ptr<graphics_backend_detail::ManagedArena> arena,
    GraphicsFrameContext context) noexcept
    : m_id(id)
    , m_name(std::move(name))
    , m_arena(std::move(arena))
    , m_context(std::move(context))
{
}

GraphicsProducer::GraphicsProducer(GraphicsProducer&& other) noexcept
    : m_id(std::exchange(other.m_id, 0U))
    , m_name(std::move(other.m_name))
    , m_arena(std::move(other.m_arena))
    , m_context(std::move(other.m_context))
{
    other.m_context = GraphicsFrameContext(nullptr);
}

GraphicsProducer& GraphicsProducer::operator=(GraphicsProducer&& other) noexcept
{
    if (this != &other)
    {
        unregister();
        m_id = std::exchange(other.m_id, 0U);
        m_name = std::move(other.m_name);
        m_arena = std::move(other.m_arena);
        m_context = std::move(other.m_context);
        other.m_context = GraphicsFrameContext(nullptr);
    }
    return *this;
}

GraphicsProducer::~GraphicsProducer()
{
    unregister();
}

bool GraphicsProducer::isActive() const noexcept
{
    if (m_id == 0U) return false;
    auto arena = m_arena.lock();
    return arena && arena->isProducerActive(m_id);
}

GraphicsResult<GraphicsFrame> GraphicsProducer::importFrame(
    const GraphicsFrame& frame, const GraphicsImportOptions& options, GraphicsImportReport* const report)
{
    GraphicsImportReport local;
    GraphicsImportReport& outcome = report != nullptr ? *report : local;
    auto result = importGraphicsFrame(m_context, frame, options, &outcome);
    if (result)
    {
        if (const auto arena = m_arena.lock()) arena->recordImport(m_id, outcome);
    }
    return result;
}

void GraphicsProducer::unregister() noexcept
{
    if (m_id != 0U)
    {
        if (auto arena = m_arena.lock())
        {
            arena->unregisterProducer(m_id);
        }
        m_id = 0U;
    }
    m_name.clear();
    m_arena.reset();
    m_context = GraphicsFrameContext(nullptr);
}

GraphicsViewerRegistration::GraphicsViewerRegistration(
    const std::uint64_t id, std::string name,
    std::weak_ptr<graphics_backend_detail::ManagedArena> arena) noexcept
    : m_id(id)
    , m_name(std::move(name))
    , m_arena(std::move(arena))
{
}

GraphicsViewerRegistration::GraphicsViewerRegistration(GraphicsViewerRegistration&& other) noexcept
    : m_id(std::exchange(other.m_id, 0U))
    , m_name(std::move(other.m_name))
    , m_arena(std::move(other.m_arena))
{
}

GraphicsViewerRegistration& GraphicsViewerRegistration::operator=(GraphicsViewerRegistration&& other) noexcept
{
    if (this != &other)
    {
        detach();
        m_id = std::exchange(other.m_id, 0U);
        m_name = std::move(other.m_name);
        m_arena = std::move(other.m_arena);
    }
    return *this;
}

GraphicsViewerRegistration::~GraphicsViewerRegistration()
{
    detach();
}

bool GraphicsViewerRegistration::isAttached() const noexcept
{
    if (m_id == 0U) return false;
    auto arena = m_arena.lock();
    return arena && arena->hasViewer(m_id);
}

void GraphicsViewerRegistration::detach() noexcept
{
    if (m_id != 0U)
    {
        if (auto arena = m_arena.lock())
        {
            arena->detachViewer(m_id);
        }
        m_id = 0U;
    }
    m_name.clear();
    m_arena.reset();
}

GraphicsEngine::AdaptiveSupport GraphicsEngine::adaptiveSupport() noexcept
{
#if defined(_WIN32)
    return AdaptiveSupport::Supported;
#elif defined(__APPLE__)
    return AdaptiveSupport::Unsupported;
#else
    return AdaptiveSupport::Unvalidated;
#endif
}

GraphicsEngine::GraphicsEngine(const Config config)
    : GraphicsEngine(config, true)
{
}

GraphicsEngine::GraphicsEngine(const Config config, const bool startNativeSampler)
    : m_arena(std::make_shared<graphics_backend_detail::ManagedArena>(config))
{
    if (config.budgetMode == Config::BudgetMode::Fixed)
    {
        if (config.globalBudgetBytes == 0U)
            throw std::invalid_argument("A fixed GraphicsEngine budget must be positive.");
        if (config.adaptiveFloorBytes != 0U)
            throw std::invalid_argument("An adaptive floor requires adaptive mode.");
    }
    else
    {
        if (config.adaptiveFloorBytes == 0U)
            throw std::invalid_argument("An adaptive GraphicsEngine floor must be positive.");
        if (config.globalBudgetBytes != 0U)
            throw std::invalid_argument("An adaptive GraphicsEngine floor replaces the fixed budget.");
    }
    if (startNativeSampler) m_arena->startSampler();
}

GraphicsEngine::~GraphicsEngine()
{
    if (m_arena)
    {
        m_arena->beginShutdown();
        m_arena->stopSampler();
        m_arena->shutdown();
        m_arena.reset();
    }
}

GraphicsResult<GraphicsProducer> GraphicsEngine::registerProducer(GraphicsProducerConfig config)
{
    std::shared_ptr<graphics_backend_detail::ManagedAllocator> allocator;
    std::shared_ptr<GraphicsFrameContentPool> contentPool;
    try
    {
        allocator = std::make_shared<graphics_backend_detail::ManagedAllocator>(m_arena, 0U, m_arena->domainId());
        contentPool = GraphicsFrameContentPool::create(GraphicsFrameContext::kLocalContentPoolCapacity);
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }

    auto registered = m_arena->registerProducer(std::move(config));
    if (!registered) return registered.error();
    auto [id, name] = std::move(registered).value();
    allocator->bindProducer(id);
    return GraphicsProducer(
        id, std::move(name), m_arena, GraphicsFrameContext(std::move(allocator), std::move(contentPool)));
}

GraphicsViewerRegistration GraphicsEngine::attachViewer(GraphicsViewerInfo info)
{
    std::string viewerName = info.name;
    const std::uint64_t id = m_arena->attachViewer(std::move(info.name));
    if (id == 0U) return {};
    return GraphicsViewerRegistration(id, std::move(viewerName), m_arena);
}

GraphicsEngineStats GraphicsEngine::stats() const
{
    return m_arena->stats();
}

void GraphicsEngine::beginShutdown() noexcept
{
    if (m_arena)
    {
        m_arena->beginShutdown();
    }
}
