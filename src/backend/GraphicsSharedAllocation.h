#pragma once

/**
 * @file GraphicsSharedAllocation.h
 * @brief Mapping-backed GraphicsAllocation living in a shared region.
 *
 * Each allocation places a lock-free release/acquire generation word at the start
 * of its SharedRegion before the aligned sample payload. Publication seals the
 * active generation with memory_order_release without per-frame mprotect or
 * VirtualProtect calls; readers open OS-enforced read-only views (PROT_READ /
 * FILE_MAP_READ) and validate the expected generation with memory_order_acquire.
 */

#include "GraphicsEngineBackendExport.h"
#include "backend/ManagedArenaBlock.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsBackingAccountingIdentity.h"
#include "backend/GraphicsRegionBinding.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <thread>

class GraphicsEngine;
class GraphicsProducer;
class GraphicsSharedBroker;
class GraphicsSharedAllocationPool;
enum class GraphicsClassFeasibility : std::uint8_t;

struct GraphicsEngineStats;

namespace graphics_backend_detail {

class ManagedArena;
class BrokerArenaObserver;

enum class BrokerPinOutcome : std::uint8_t
{
    Retained = 0,
    Idle = 1,
    Freed = 2
};

struct BrokerAllocateResult final
{
    GraphicsAllocationRef allocationRef;
    std::uint64_t arenaSeq = 0;
    BrokerArenaEventBatch events;
};

struct BrokerAllocateBatchResult final
{
    std::vector<GraphicsAllocationRef> allocations;
    std::vector<std::uint64_t> arenaSeqs;
    BrokerArenaEventBatch events;
};

/** Whether a failed idle regrant may proceed to normal fresh allocation admission. */
enum class BrokerRegrantOutcome : std::uint8_t
{
    Granted,
    CandidateUnavailable,
    CommitmentDenied,
    Disconnected
};

struct BrokerRegrantResult final
{
    BrokerRegrantOutcome outcome;
    BrokerAllocateResult grant{};
};

struct BrokerPinRetainResult final
{
    bool retained = false;
    GraphicsAllocationRef allocationRef;
    std::uint64_t arenaSeq = 0;
};

struct BrokerPinResult final
{
    BrokerPinOutcome outcome = BrokerPinOutcome::Retained;
    std::uint64_t arenaSeq = 0;
    BrokerArenaEventBatch events;
};

/** Backend-private seam for broker and internal tests; not part of the installed Engine SDK. */
struct GRAPHICSENGINEBACKEND_EXPORT SharedArenaAccess final
{
    // These private controls are built only for tests.
#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
    /** Drives the same sample/reconciliation path without a native sampler thread. */
    [[nodiscard]] static std::unique_ptr<GraphicsEngine> createSampledTestEngine(std::size_t floorBytes = 4096U);
    static void sampleForTesting(
        const GraphicsEngine& engine, const MemoryBudgetSample& sample, BudgetClock::time_point capturedAt,
        void (*duringRead)(void*) noexcept = nullptr, void* context = nullptr);
    /** Returns no value until the native sampler has reconciled a fresh reading; then the effective budget. */
    [[nodiscard]] static std::optional<std::size_t> nativeBudgetForTesting(const GraphicsEngine& engine);
#endif
    static void observeBudget(
        const std::shared_ptr<ManagedArena>& arena, std::weak_ptr<BrokerArenaObserver> observer);

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> allocateShared(
        const GraphicsProducer& producer,
        std::size_t bytes,
        std::size_t alignment = alignof(std::max_align_t)) noexcept;

    [[nodiscard]] static GraphicsFrameContext createSharedContext(
        const GraphicsProducer& producer);

    [[nodiscard]] static std::weak_ptr<ManagedArena> arenaOf(const GraphicsEngine& engine) noexcept;
    [[nodiscard]] static std::weak_ptr<ManagedArena> arenaOf(const GraphicsProducer& producer) noexcept;
    [[nodiscard]] static std::uint64_t producerIdOf(const GraphicsProducer& producer) noexcept;
    [[nodiscard]] static std::uint64_t domainIdOf(const std::shared_ptr<ManagedArena>& arena) noexcept;
    [[nodiscard]] static std::uint64_t registerBroker(const std::shared_ptr<ManagedArena>& arena) noexcept;

    [[nodiscard]] static GraphicsResult<BrokerAllocateResult> brokerAllocateShared(
        const std::shared_ptr<ManagedArena>& arena,
        std::uint64_t brokerId,
        std::uint64_t producerId,
        std::size_t bytes,
        std::size_t alignment,
        std::uint64_t allocationId,
        std::uint64_t pinEpoch,
        std::weak_ptr<BrokerArenaObserver> observer,
        Ipc::SharedRegion::CreateFailure* commitmentFailure = nullptr,
        GraphicsResourceEvidence* evidence = nullptr);

    [[nodiscard]] static GraphicsResult<BrokerAllocateBatchResult> brokerAllocateFixedBatch(
        const std::shared_ptr<ManagedArena>& arena,
        std::uint64_t brokerId,
        std::uint64_t producerId,
        std::size_t bytes,
        std::size_t alignment,
        std::uint64_t firstAllocationId,
        std::size_t count,
        std::size_t managementBytes,
        std::uint64_t pinEpoch,
        std::weak_ptr<BrokerArenaObserver> observer,
        Ipc::SharedRegion::CreateFailure* commitmentFailure = nullptr,
        GraphicsResourceEvidence* evidence = nullptr);

    [[nodiscard]] static BrokerRegrantResult brokerRegrantFixed(
        const std::shared_ptr<ManagedArena>& arena,
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint64_t pinEpoch) noexcept;

    [[nodiscard]] static BrokerRegrantResult brokerRegrantIdle(
        const std::shared_ptr<ManagedArena>& arena,
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint64_t pinEpoch,
        GraphicsResourceEvidence* evidence = nullptr) noexcept;

    [[nodiscard]] static BrokerPinRetainResult brokerPinAndRetain(
        const std::shared_ptr<ManagedArena>& arena,
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint32_t expectedGeneration,
        std::uint64_t pinEpoch) noexcept;

    [[nodiscard]] static BrokerPinResult brokerUpdatePin(
        const std::shared_ptr<ManagedArena>& arena,
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint64_t pinEpoch,
        bool pinned,
        bool quarantined,
        bool retired,
        GraphicsAllocationRef refToRelease) noexcept;

    [[nodiscard]] static GraphicsResult<Ipc::RegionDescriptor> brokerExportReadOnlyDescriptor(
        const std::shared_ptr<ManagedArena>& arena,
        std::uint64_t brokerId,
        std::uint64_t allocationId,
        std::uint32_t expectedGeneration) noexcept;

    static void brokerAdjustGrantedCredits(
        const std::shared_ptr<ManagedArena>& arena,
        std::uint64_t producerId,
        std::ptrdiff_t delta) noexcept;

    /** Copies the arena's current accounting under its stats lock. */
    [[nodiscard]] static GraphicsEngineStats globalStats(const std::shared_ptr<ManagedArena>& arena);

    /** Adaptive reclaim target T under the arena lock; no value in Fixed mode. */
    [[nodiscard]] static std::optional<std::size_t> reclaimTargetBytes(
        const std::shared_ptr<ManagedArena>& arena) noexcept;
    /** Payload charge above T under the arena lock; no value in Fixed mode. */
    [[nodiscard]] static std::optional<std::size_t> reclaimExcessBytes(
        const std::shared_ptr<ManagedArena>& arena) noexcept;
    /** Total payload charge under the arena lock. */
    [[nodiscard]] static std::size_t payloadChargeBytes(const std::shared_ptr<ManagedArena>& arena) noexcept;

    [[nodiscard]] static GraphicsClassFeasibility producerClassFeasibility(
        const std::shared_ptr<ManagedArena>& arena,
        std::uint64_t producerId,
        std::size_t bytes) noexcept;
};

[[nodiscard]] GRAPHICSENGINEBACKEND_EXPORT bool shouldForceAllocationFailure() noexcept;
/** True once when a ScopedRegistrationFailure countdown reaches a fixed buffer set registration point. */
[[nodiscard]] GRAPHICSENGINEBACKEND_EXPORT bool shouldForceRegistrationFailure() noexcept;
/**
 * Test builds only: true when the scoped shared class failure for @p payloadBytes reports backing-store exhaustion, so
 * the arena reports it as a commitment failure in every budget mode. Always false without the backend test hooks.
 */
[[nodiscard]] GRAPHICSENGINEBACKEND_EXPORT bool forcedBackingStoreFailure(std::size_t payloadBytes) noexcept;

} // namespace graphics_backend_detail

/**
 * Allocation-free callback descriptor invoked at most once when the last reference drops.
 * Declared at namespace scope so its default member initializers are complete where
 * GraphicsSharedAllocation uses it as a default argument (GCC and Clang reject the nested form).
 */
struct GraphicsSharedAllocationFinalReleaseAction final
{
    std::weak_ptr<void> owner;
    std::uint64_t leaseId = 0;
    std::uint32_t generation = 0;
    void (*invoke)(
        const std::weak_ptr<void>& owner,
        std::uint64_t leaseId,
        std::uint32_t generation) noexcept = nullptr;

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return invoke != nullptr;
    }
};

/**
 * Where a read-only shared allocation came from and what authorizes it, set once at bind time and never changed.
 * `issuerId` is a never-reused identity: the broker id of the broker that created a local view, or the connection
 * epoch of the peer session that mapped a remote one. A view with no provenance (kind None) carries no authority.
 */
struct GraphicsSharedProvenance final
{
    enum class Kind : std::uint8_t
    {
        None = 0,
        /** A host-local read-only view of a broker backing; allocationId and generation name that backing. */
        BrokerLocalView = 1,
        /** A peer-side read-only view bound to one authenticated Reader lease of one offer. */
        PeerReadLease = 2
    };

    Kind kind = Kind::None;
    std::uint64_t issuerId = 0;
    std::uint64_t allocationId = 0;
    std::uint64_t leaseId = 0;
    std::uint32_t generation = 0;
    bool fixedBufferSet = false;
};

class GRAPHICSENGINEBACKEND_EXPORT GraphicsSharedAllocation final
    : public graphics_backend_detail::ManagedArenaBlock,
      public graphics::storage::BackingAccountingIdentityProvider
{
public:
    static constexpr std::size_t kHeaderAlignment = 64U;

    struct SharedHeader
    {
        std::atomic<std::uint32_t> generation{0U};
    };
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    [[nodiscard]] static bool canAllocateSize(std::size_t bytes, std::size_t alignment) noexcept;

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> createWritable(
        std::size_t bytes,
        std::size_t alignment = alignof(std::max_align_t),
        std::uint32_t generation = 1U,
        std::uint64_t domainId = 0U);

    /** Byte layout of one shared backing: the mapped size and where the aligned payload sits inside it. */
    struct SharedLayout
    {
        std::size_t mappedBytes = 0;
        std::size_t payloadOffset = 0;
        std::size_t payloadCapacity = 0;
        std::size_t alignment = 0;
    };

    /**
     * Maps a received backing once. A peer keeps the returned mapping for the life of the installed backing and
     * binds lightweight allocation objects to it per grant (writable) or per frame (read-only), so no map, unmap
     * or protection call happens on the frame path.
     */
    [[nodiscard]] static GraphicsResult<std::shared_ptr<Ipc::SharedRegion>> mapBacking(
        Ipc::RegionDescriptor descriptor,
        const SharedLayout& layout,
        bool writable);

    using FinalReleaseAction = GraphicsSharedAllocationFinalReleaseAction;

    /**
     * Binds a Published read-only allocation to @p mapping after verifying the sealed generation word.
     * @p onFinalRelease runs once when the last reference drops; it must not throw.
     */
    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> bindReadOnly(
        const std::shared_ptr<Ipc::SharedRegion>& mapping,
        const SharedLayout& layout,
        std::uint32_t expectedGeneration,
        FinalReleaseAction onFinalRelease = {},
        std::uint64_t domainId = 0U,
        const GraphicsSharedProvenance& provenance = {});

    /**
     * Binds a Writable allocation of @p generation to a writable @p mapping granted to this peer.
     * @p onFinalRelease runs once when the last reference drops, including the references held by writable aliases.
     */
    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> bindWritable(
        const std::shared_ptr<Ipc::SharedRegion>& mapping,
        const SharedLayout& layout,
        std::uint32_t generation,
        std::uint64_t domainId,
        FinalReleaseAction onFinalRelease = {});

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> openReadOnly(
        Ipc::RegionDescriptor descriptor,
        std::size_t mappedBytes,
        std::size_t payloadOffset,
        std::size_t payloadCapacity,
        std::size_t alignment,
        std::uint32_t expectedGeneration);

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> createReadOnlyView(
        const GraphicsAllocationRef& source);

    /**
     * Returns a Writable allocation over @p source's mapping that keeps @p source alive.
     * The alias has its own reference count, so its holders are distinguishable from the
     * source's. Precondition: the caller owns @p source's write authority and hands it to the alias.
     */
    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> createWritableAlias(
        const GraphicsAllocationRef& source);

    [[nodiscard]] static GraphicsResult<GraphicsSpan<std::uint8_t>> importReadOnlyBytes(
        const GraphicsAllocationRef& allocation,
        std::size_t byteOffset = 0U,
        std::size_t bytes = (std::numeric_limits<std::size_t>::max)(),
        std::size_t alignment = 1U) noexcept;

    using GraphicsAllocation::hasSoleReference;

    [[nodiscard]] bool isReadOnlyView() const noexcept { return m_readOnlyView; }
    /** True when this read-only view references a buffer owned by a fixed buffer set. */
    [[nodiscard]] bool isFixedBufferSet() const noexcept override { return m_provenance.fixedBufferSet; }
    /**
     * The writer lease a peer-side writable allocation, or a writable alias of one, was granted under. False for a
     * read-only view and for any block that carries no peer lease. Identity only: it confers no authority.
     */
    [[nodiscard]] bool peerWriterLease(std::uint64_t* leaseId, std::uint32_t* generation) const noexcept;
    /**
     * True when this allocation (or the underlying block of a writable alias) was bound with @p expectedOwner as its
     * final-release owner. Compares control blocks without locking or allocating.
     */
    [[nodiscard]] bool belongsToReleaseOwner(const std::weak_ptr<const void>& expectedOwner) const noexcept;
    [[nodiscard]] const GraphicsSharedProvenance& provenance() const noexcept { return m_provenance; }
    [[nodiscard]] bool brokerBackingIdentity(graphics::storage::BrokerBackingIdentity&) const noexcept override;
    [[nodiscard]] std::size_t payloadOffset() const noexcept { return m_payloadOffset; }
    [[nodiscard]] std::size_t payloadAlignment() const noexcept { return m_alignment; }
    [[nodiscard]] std::size_t mappedBytes() const noexcept;
    [[nodiscard]] std::uint32_t loadPublishedGeneration() const noexcept;

    [[nodiscard]] const Ipc::RegionDescriptor& readOnlyDescriptor() const noexcept;
    [[nodiscard]] Ipc::RegionDescriptor exportReadOnlyDescriptor(graphics_backend_detail::RegionError* error = nullptr) const;
    /** Duplicates the writable descriptor; only the broker hands it to a lease's own peer and epoch. */
    [[nodiscard]] Ipc::RegionDescriptor exportWritableDescriptor(graphics_backend_detail::RegionError* error = nullptr) const;
    /** Borrow the region while this backing is retained. */
    [[nodiscard]] Ipc::SharedRegion* sharedRegion() const noexcept { return m_region.get(); }

private:
    friend class graphics_backend_detail::ManagedArena;
    friend struct graphics_backend_detail::SharedArenaAccess;
    friend class GraphicsSharedBroker;
    friend class GraphicsSharedAllocationPool;

    struct PoolState;

    /** Size of the validated mapping, including its generation header and alignment padding. */
    [[nodiscard]] static std::size_t mappingSize(std::size_t bytes, std::size_t alignment) noexcept;

    [[nodiscard]] static GraphicsSharedAllocation* createForArena(
        std::weak_ptr<graphics_backend_detail::ManagedArena> arena,
        std::uint64_t domainId,
        std::uint64_t producerId,
        std::size_t bytes,
        std::size_t alignment,
        std::uint32_t generation,
        std::thread::id reserveThread,
        Ipc::SharedRegion::CreateFailure* commitmentFailure = nullptr,
        bool* platformFailure = nullptr);

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> bindReadOnlyImpl(
        const std::shared_ptr<PoolState>& pool,
        const std::shared_ptr<Ipc::SharedRegion>& mapping,
        const SharedLayout& layout,
        std::uint32_t expectedGeneration,
        FinalReleaseAction onFinalRelease,
        FinalReleaseAction onAfterRegionRelease,
        std::uint64_t domainId,
        const GraphicsSharedProvenance& provenance);

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> bindWritableImpl(
        const std::shared_ptr<PoolState>& pool,
        const std::shared_ptr<Ipc::SharedRegion>& mapping,
        const SharedLayout& layout,
        std::uint32_t generation,
        std::uint64_t domainId,
        FinalReleaseAction onFinalRelease);

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> createWritableAliasImpl(
        const std::shared_ptr<PoolState>& pool,
        const GraphicsAllocationRef& source);

    GraphicsSharedAllocation(
        std::weak_ptr<graphics_backend_detail::ManagedArena> arena,
        std::uint64_t domainId,
        std::uint64_t producerId,
        std::shared_ptr<Ipc::SharedRegion> region,
        std::byte* payloadBase,
        std::size_t payloadCapacity,
        std::size_t payloadOffset,
        std::size_t alignment,
        std::uint32_t generation,
        GraphicsAllocationOrigin origin,
        GraphicsAllocationState state,
        std::thread::id reserveThread,
        GraphicsAllocationRef retainedSource,
        bool readOnlyView,
        FinalReleaseAction onFinalRelease = {},
        FinalReleaseAction onAfterRegionRelease = {},
        std::shared_ptr<PoolState> pool = {}) noexcept;

    ~GraphicsSharedAllocation() override;

    [[nodiscard]] std::size_t mappedBytesForArena() const noexcept override { return mappedBytes(); }
    void regrant(std::thread::id reserveThread) noexcept override;
    void destroySelf() noexcept override;

    void onPublish() noexcept override;
    void destroy() noexcept override;

    [[nodiscard]] SharedHeader* mutableHeader() noexcept;
    [[nodiscard]] const SharedHeader* constHeader() const noexcept;
    void publishFromBroker() noexcept { publishWritable(); }
    [[nodiscard]] GraphicsAllocationRef tryRetainFromBroker() noexcept
    {
        return tryRetain() ? GraphicsAllocationRef::adoptNew(this) : GraphicsAllocationRef{};
    }
    void setAfterRegionRelease(FinalReleaseAction onAfterRegionRelease) noexcept
    {
        m_afterRegionRelease = std::move(onAfterRegionRelease);
    }

    std::size_t m_payloadOffset = 0;
    std::size_t m_alignment = 0;
    // Destroy m_region before m_retainedSource and m_afterRegionRelease so a reader unmaps before regrant/retire.
    FinalReleaseAction m_afterRegionRelease;
    GraphicsAllocationRef m_retainedSource;
    std::shared_ptr<Ipc::SharedRegion> m_region;
    bool m_readOnlyView = false;
    GraphicsSharedProvenance m_provenance;
    // Runs once from destroy(); set only on peer-side allocations, which have no arena.
    FinalReleaseAction m_finalRelease;
    std::shared_ptr<PoolState> m_pool;
};

/**
 * Ref-counted fixed-block pool of GraphicsSharedAllocation wrappers so peer grants,
 * wallet aliases, and local/remote reader views perform zero heap allocations after warmup.
 */
class GRAPHICSENGINEBACKEND_EXPORT GraphicsSharedAllocationPool final
{
public:
    explicit GraphicsSharedAllocationPool(std::size_t initialCapacity = 0U);
    ~GraphicsSharedAllocationPool();
    GraphicsSharedAllocationPool(const GraphicsSharedAllocationPool&) = delete;
    GraphicsSharedAllocationPool& operator=(const GraphicsSharedAllocationPool&) = delete;

    bool warmup(std::size_t targetCount) noexcept;

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> bindReadOnly(
        const std::shared_ptr<Ipc::SharedRegion>& mapping,
        const GraphicsSharedAllocation::SharedLayout& layout,
        std::uint32_t expectedGeneration,
        GraphicsSharedAllocation::FinalReleaseAction onFinalRelease = {},
        GraphicsSharedAllocation::FinalReleaseAction onAfterRegionRelease = {},
        std::uint64_t domainId = 0U,
        const GraphicsSharedProvenance& provenance = {});

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> bindWritable(
        const std::shared_ptr<Ipc::SharedRegion>& mapping,
        const GraphicsSharedAllocation::SharedLayout& layout,
        std::uint32_t generation,
        std::uint64_t domainId,
        GraphicsSharedAllocation::FinalReleaseAction onFinalRelease = {});

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> createWritableAlias(
        const GraphicsAllocationRef& source);

    /**
     * A new Writable alias over the same writable source as @p alias, which a builder already published as part of a frame
     * that has since been dropped. The one-way Published state belongs to the old alias; the credit's bytes were never handed
     * to anyone, so the credit is whole again behind a fresh alias.
     */
    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> renewWritableAlias(const GraphicsAllocationRef& alias);

private:
    std::shared_ptr<GraphicsSharedAllocation::PoolState> m_state;
};
