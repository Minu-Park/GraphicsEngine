#pragma once

/**
 * @file GraphicsSharedBroker.h
 * @brief Backend-private broker and lease lifecycle for shared-memory backings.
 *
 * GraphicsSharedBroker is the sole grant authority for GraphicsSharedAllocation
 * backings owned through GraphicsEngine's ManagedArena. It manages size/alignment
 * credit classes, explicit Writer/Reader leases, per-backing state transitions
 * (Granted -> Published -> Shared -> Idle | Retiring -> Freed), generation
 * sealing/verification, and quarantine on uncertain disconnect. A published
 * writer lease stays alive as a retaining holder until releaseLease() ends it,
 * so a backing is never regranted while its writer may still read its own frame.
 */

#include "GraphicsEngineBackendExport.h"
#include "backend/GraphicsEngine.h"
#include "engine/GraphicsFrameInternals.h"
#include "ipc/RegionDescriptor.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class GraphicsFrame;
namespace graphics_backend_detail { struct BrokerBudgetEvent; }

using GraphicsPeerId = std::uint64_t;
using GraphicsConnectionEpoch = std::uint64_t;
using GraphicsAllocationId = std::uint64_t;
using GraphicsLeaseId = std::uint64_t;
using GraphicsBufferSetId = std::uint64_t;

/** Structural backing feasibility for a current writer epoch. */
enum class GraphicsClassFeasibility : std::uint8_t
{
    Supported,
    Unsupported,
    Disconnected
};

enum class GraphicsLeaseRole : std::uint8_t
{
    Writer = 1,
    Reader = 2
};

enum class GraphicsBackingState : std::uint8_t
{
    Granted = 1,
    Published = 2,
    Shared = 3,
    Idle = 4,
    Retiring = 5,
    Freed = 6
};

enum class GraphicsLeaseError : std::uint8_t
{
    None = 0,
    InvalidInput,
    Disconnected,
    Capacity,
    Allocation,
    UnknownBacking,
    UnknownLease,
    InvalidState,
    StaleGeneration,
    WrongEpoch,
    WrongPeer,
    AlreadyReleased,
    EpochReused,
    EpochExhausted,
    WriterEpochConflict,
    OutstandingHolders,
    CallbackAlreadySet,
    /** Transient exhaustion of the shared backing store, independent of the arena memory budget. */
    BackingStoreCapacity
};

template <typename T>
class GraphicsBrokerResult final
{
public:
    GraphicsBrokerResult(T value) : m_value(std::move(value)) {}
    GraphicsBrokerResult(const GraphicsLeaseError error) noexcept : m_error(error) {}

    [[nodiscard]] bool hasValue() const noexcept { return m_value.has_value(); }
    explicit operator bool() const noexcept { return hasValue(); }
    [[nodiscard]] GraphicsLeaseError error() const noexcept { return m_error; }
    [[nodiscard]] T& value() & { return *m_value; }
    [[nodiscard]] const T& value() const& { return *m_value; }
    [[nodiscard]] T&& value() && { return std::move(*m_value); }

private:
    std::optional<T> m_value;
    GraphicsLeaseError m_error = GraphicsLeaseError::None;
};

template <>
class GraphicsBrokerResult<void> final
{
public:
    GraphicsBrokerResult() noexcept : m_ok(true) {}
    GraphicsBrokerResult(const GraphicsLeaseError error) noexcept : m_ok(false), m_error(error) {}

    [[nodiscard]] bool hasValue() const noexcept { return m_ok; }
    explicit operator bool() const noexcept { return m_ok; }
    [[nodiscard]] GraphicsLeaseError error() const noexcept { return m_error; }

private:
    bool m_ok = false;
    GraphicsLeaseError m_error = GraphicsLeaseError::None;
};

struct GraphicsBackingClass
{
    std::size_t bytes = 0;
    std::size_t alignment = alignof(std::max_align_t);
    std::size_t slotCount = 0;
};

enum class GraphicsEpochDeathReason : std::uint8_t
{
    ProcessExited = 1,
    ProcessTerminated = 2,
    ExplicitPeerShutdownProof = 3
};

/**
 * Caller-asserted proof that a disconnected epoch's peer process has terminated.
 *
 * The frame-plane host (GraphicsEngine::FramePlane) is the supervisor that
 * constructs it: GraphicsPeerProcess pins the peer process and builds a proof
 * only after the pinned process has exited. The broker checks only the
 * structural shape via `isValid()`.
 */
struct GraphicsDeadEpochProof
{
    GraphicsEpochDeathReason reason = GraphicsEpochDeathReason::ProcessExited;
    std::uint64_t osProcessId = 0;
    std::int64_t exitCode = 0;
    bool verified = false;

    [[nodiscard]] bool isValid() const noexcept
    {
        return verified && osProcessId != 0U;
    }
};

struct GraphicsPeerEpochId
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
};

/**
 * Notification for a backing freed by the arena. Emitted once per installed peer/epoch
 * endpoint, or once with zero peerId and epoch when no installed endpoints remain.
 */
struct GraphicsFreedBacking
{
    GraphicsAllocationId allocationId = 0;
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
};

/** Result of retiring idle backings that exceed a writer class's lowered slotCount. */
struct GraphicsClassRetireResult
{
    /** Idle backings freed by this call; their bytes left the producer and global budget accounting. */
    std::size_t retiredBackings = 0;
    /** Sum of the class bytes of the freed backings. */
    std::size_t retiredBytes = 0;
    /**
     * Backings still above a lowered slotCount (every live backing with allIdle) that are in use; each is freed once
     * it goes Idle and the call is repeated.
     */
    std::size_t pendingExcess = 0;
};

/** Notification raised outside broker locks when budget exhaustion blocks a writer grant. */
struct GraphicsReclaimRequest
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t classBytes = 0;
    std::size_t alignment = 0;
};

struct GraphicsWriterGrant
{
    GraphicsAllocationId allocationId = 0;
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t classBytes = 0;
    std::size_t alignment = 0;
    std::size_t mappedBytes = 0;
    std::size_t payloadOffset = 0;
    bool needsInstall = false;
    /** The grant allocated a new backing rather than regranting an Idle one. */
    bool newBacking = false;
};

/** Fixed-address buffer set owned by one producer epoch beside its elastic backing classes. */
struct GraphicsBufferSetSpec
{
    std::size_t bytes = 0;
    std::size_t alignment = 4096U;
    std::size_t bufferCount = 0;
};

struct GraphicsBufferSetSlotGrant
{
    std::uint32_t slotIndex = 0;
    GraphicsWriterGrant grant;
};

struct GraphicsCreatedBufferSet
{
    GraphicsBufferSetId setId = 0;
    std::size_t bytes = 0;
    std::size_t alignment = 0;
    std::vector<GraphicsBufferSetSlotGrant> grants;
};

struct GraphicsBufferSetReturnedSlot
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    GraphicsBufferSetId setId = 0;
    std::uint32_t slotIndex = 0;
    GraphicsAllocationId allocationId = 0;
};

struct GraphicsBufferSetStats
{
    GraphicsBufferSetId setId = 0;
    std::size_t bytes = 0;
    std::size_t alignment = 0;
    std::size_t bufferCount = 0;
    std::size_t allocatedBackings = 0;
    std::size_t withProducer = 0;
    std::size_t withReaders = 0;
    bool released = false;
};

struct GraphicsReaderLease
{
    GraphicsLeaseId leaseId = 0;
    GraphicsAllocationId allocationId = 0;
    std::uint32_t generation = 0;
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t mappedBytes = 0;
    std::size_t payloadOffset = 0;
    std::size_t payloadCapacity = 0;
    std::size_t alignment = 0;
    bool needsInstall = false;
};

struct GraphicsSubmittedLease
{
    GraphicsAllocationId allocationId = 0;
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
};

/** Names one backing of a broker at one generation; see GraphicsSharedBroker::identifyLocalView(). */
struct GraphicsBrokerBackingIdentity
{
    GraphicsAllocationId allocationId = 0;
    std::uint32_t generation = 0;
};

struct GraphicsWritableView
{
    GraphicsAllocationRef backing;
    std::byte* data = nullptr;
    std::size_t size = 0;

    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(backing) && data != nullptr; }
};

/**
 * Decides whether an existing Published backing may be referenced as it is, without a copy, by a frame a wallet builds.
 * A peer session implements it from its live lease records: domain equality alone is never an authorization. Called from
 * the allocation-free import classification, so it must not block or allocate.
 */
class GraphicsBorrowAuthority
{
public:
    virtual ~GraphicsBorrowAuthority() = default;
    [[nodiscard]] virtual bool authorizes(const GraphicsAllocation& allocation) const noexcept = 0;
};

struct GraphicsWalletClassProbe
{
    bool prepared = false;
    bool everGranted = false;
    bool refused = false;
    std::size_t freeCredits = 0;
    /** Credits of this class a caller holds reserved (taken from the wallet, not yet submitted or dropped). */
    std::size_t reservedCredits = 0;
    /**
     * Monotonic count of this class's reserved credits that left the reservation (submitted or dropped). A change shows
     * that the holdings an earlier observation was made under have changed.
     */
    std::uint64_t reservationReleases = 0;
    /** The most credits the class can hold at once (its slot count). */
    std::size_t slotCount = 0;
    std::size_t classBytes = 0;
    std::size_t classAlignment = 0;
};

/**
 * Producer-side pre-granted credit wallet and GraphicsFrameContext source.
 * Holds no reference to GraphicsSharedBroker so reserve() and publish()/submit()
 * never perform a synchronous round trip to the broker.
 */
class GRAPHICSENGINEBACKEND_EXPORT GraphicsSharedCreditWallet final
{
public:
    using CreditRequestCallback = std::function<void(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t requestedBytes,
        std::size_t alignment)>;

    GraphicsSharedCreditWallet(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::uint64_t domainId,
        std::vector<GraphicsBackingClass> classes,
        CreditRequestCallback requestCallback = {});
    ~GraphicsSharedCreditWallet();

    GraphicsSharedCreditWallet(const GraphicsSharedCreditWallet&) = delete;
    GraphicsSharedCreditWallet& operator=(const GraphicsSharedCreditWallet&) = delete;
    GraphicsSharedCreditWallet(GraphicsSharedCreditWallet&&) = delete;
    GraphicsSharedCreditWallet& operator=(GraphicsSharedCreditWallet&&) = delete;

    [[nodiscard]] GraphicsPeerId peerId() const noexcept;
    [[nodiscard]] GraphicsConnectionEpoch epoch() const noexcept;
    [[nodiscard]] std::uint64_t domainId() const noexcept;
    [[nodiscard]] GraphicsFrameContext& context() noexcept { return m_context; }
    [[nodiscard]] const GraphicsFrameContext& context() const noexcept { return m_context; }

    /**
     * Inserts new backing classes or raises existing slotCounts on a live session (cold path). Metadata only: no credit
     * storage is reserved for the declared slots.
     */
    [[nodiscard]] bool prepareClasses(const GraphicsBackingClass* classes, std::size_t count);

    /**
     * Removes the exact prepared class when its bucket holds no free or reserved credits. An absent class succeeds.
     * Remaining free and reserved credits keep their bucket indexes.
     */
    [[nodiscard]] bool forgetClass(std::size_t bytes, std::size_t alignment);

    /**
     * Grows the credit storage so @p credits credits fit, without changing any class bound. Cold path: a session
     * calls it as backings are installed, before their credits are deposited, so deposits and reservations within the
     * high-water mark never allocate. depositCredit() grows the storage itself when it was not called.
     */
    [[nodiscard]] bool ensureCreditCapacity(std::size_t credits);

    /**
     * Installs the authority that classifies existing Published backings for import into frames built on context().
     * Set once, before the context is handed out. Without one a Published backing is accepted as it is (backend tests);
     * with one only an authorized backing is, and any other is copied into a credit by the builder (never admitted
     * merely because it shares the wallet's domain).
     */
    void setBorrowAuthority(std::weak_ptr<GraphicsBorrowAuthority> authority);

    /** Records a sticky host refusal for (@p bytes, @p alignment). */
    void markClassRefused(std::size_t bytes, std::size_t alignment);
    [[nodiscard]] bool isClassRefused(std::size_t bytes, std::size_t alignment) const noexcept;
    [[nodiscard]] GraphicsWalletClassProbe probeClass(std::size_t bytes, std::size_t alignment) const noexcept;

    /** Deposits one asynchronously granted credit and its writable allocation into the wallet. */
    [[nodiscard]] bool depositCredit(const GraphicsWriterGrant& grant, GraphicsAllocationRef writableBacking);

    /** Reserves one whole-frame credit from the smallest prepared class with bytes >= @p sampleBytes. */
    [[nodiscard]] GraphicsResult<GraphicsAllocationSlice> reserveFrameCredit(std::size_t sampleBytes) noexcept;

    /** Reserves a whole-frame credit with optional legacy credit-request notification on a miss. */
    [[nodiscard]] GraphicsResult<GraphicsAllocationSlice> reserveFrameCredit(
        std::size_t sampleBytes, bool requestOnMiss) noexcept;

    /** Returns available pre-granted credits across all classes or for the smallest fitting class. */
    [[nodiscard]] std::size_t availableCredits() const noexcept;
    [[nodiscard]] std::size_t availableCreditsFor(std::size_t bytes, std::size_t alignment) const noexcept;
    [[nodiscard]] std::size_t asyncRequestCount() const noexcept;

    /** Extracts lease metadata for every backing referenced by a locally published frame. */
    [[nodiscard]] std::vector<GraphicsSubmittedLease> takeSubmittedLeases(const GraphicsFrame& frame);

    /**
     * Extracts lease metadata for every backing referenced by @p frame into caller-owned storage
     * without allocating, returning the count written (up to @p maxLeases).
     */
    [[nodiscard]] std::size_t takeSubmittedLeases(
        const GraphicsFrame& frame,
        GraphicsSubmittedLease* outLeases,
        std::size_t maxLeases) noexcept;

    /**
     * Atomically verifies every frame in @p frames has at least one granted span in this wallet
     * and extracts their deduplicated lease metadata without allocating. When @p needsTransaction is given, a batch
     * that holds a span of storage this wallet did not grant, or a frame without any granted span, consumes nothing,
     * returns 0 and sets it: such a batch is a publication transaction, sealed by takeSubmittedLeasesExact().
     */
    [[nodiscard]] std::size_t takeSubmittedLeasesBatch(
        const GraphicsFrame* const* frames,
        std::size_t frameCount,
        GraphicsSubmittedLease* outLeases,
        std::size_t maxLeases,
        bool* needsTransaction = nullptr) noexcept;

    /**
     * Seals exactly the reserved credits whose allocation is in @p allocations: all of them or none. Every allocation
     * must be a credit this wallet still holds reserved (never one already submitted); otherwise nothing is consumed and 0
     * is returned. On success returns the allocation count and writes one lease per allocation, in order, into @p outLeases.
     * This is the submit-once seal of the new writer backings of a transaction; it never touches any other storage.
     */
    [[nodiscard]] std::size_t takeSubmittedLeasesExact(
        const GraphicsAllocation* const* allocations,
        std::size_t allocationCount,
        GraphicsSubmittedLease* outLeases,
        std::size_t maxLeases) noexcept;

    /** Removes up to @p maxCount unreserved credits matching (@p classBytes, @p alignment) outside any reservation. */
    [[nodiscard]] std::size_t reclaimCredits(
        std::size_t classBytes, std::size_t alignment, std::size_t maxCount) noexcept;

    void shutdown() noexcept;

private:
    friend class GraphicsSharedWalletAllocator;
    struct Impl;
    std::shared_ptr<Impl> m_impl;
    GraphicsFrameContext m_context{nullptr};
};

/**
 * Headless, transport-agnostic shared-backing broker over GraphicsEngine's ManagedArena.
 */
class GRAPHICSENGINEBACKEND_EXPORT GraphicsSharedBroker final
{
private:
    struct Impl;

public:
    explicit GraphicsSharedBroker(GraphicsEngine& engine);
    ~GraphicsSharedBroker();

    GraphicsSharedBroker(const GraphicsSharedBroker&) = delete;
    GraphicsSharedBroker& operator=(const GraphicsSharedBroker&) = delete;
    GraphicsSharedBroker(GraphicsSharedBroker&&) = delete;
    GraphicsSharedBroker& operator=(GraphicsSharedBroker&&) = delete;

    [[nodiscard]] GraphicsBrokerResult<void> registerPeer(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        const GraphicsProducer& producer,
        std::vector<GraphicsBackingClass> classes);

    /** Adds new classes or raises existing slotCount on an active writer peer (never shrinks). */
    [[nodiscard]] GraphicsBrokerResult<void> prepareClasses(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::vector<GraphicsBackingClass> classes);

    /**
     * Adds new classes or sets the slotCount of existing classes on an active writer peer exactly, raising or
     * lowering it (zero makes the exact class inactive). Lowering only refuses new grants above the target: a backing in use
     * is never touched. Call retireExcessBackings() afterwards to free the idle backings above the target.
     */
    [[nodiscard]] GraphicsBrokerResult<void> setClassTargets(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::vector<GraphicsBackingClass> classes);

    /**
     * Forgets one exact inactive writer class of an active epoch. Refuses with OutstandingHolders while the class
     * still has held credits, in-flight slots or an unfreed backing of this peer, epoch and shape. An absent class
     * succeeds.
     */
    [[nodiscard]] GraphicsBrokerResult<void> forgetClass(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t bytes,
        std::size_t alignment);

    /**
     * Frees idle backings of the peer's writer classes that exceed the class slotCount (live backings of the class
     * minus slotCount), never one that is granted, published, shared or being regranted. The freed backings leave the
     * producer and global budget accounting and are reported through the backing-freed callback on the calling
     * thread, outside every broker and arena lock. Idempotent: the excess is derived from the current state, so
     * repeated calls cannot free a backing below the target, and the claim taken before the arena frees a backing
     * keeps any call from freeing one twice. Calls for one epoch must be serialized (the host session's I/O thread
     * owns them): a backing claimed by one call still counts as live until the arena frees it, so a second call
     * running at the same time would free further backings and could go below the target. Not for a frame-release
     * thread.
     *
     * With @p allIdle the call ignores the slotCount and frees idle backings of the peer's classes only while the
     * arena reclaim excess (payload charge above the reclaim target T, never below the Adaptive floor) remains,
     * by bytes, without changing any slotCount; when that excess is zero it behaves exactly like the
     * slotCount path above. pendingExcess then counts the backings still in use that a later call can free once
     * the excess remains. A host uses it under memory pressure so credits returned through Reclaim release their
     * memory instead of staying cached for a regrant, bounded by the same target the arena trim uses.
     */
    [[nodiscard]] GraphicsBrokerResult<GraphicsClassRetireResult> retireExcessBackings(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        bool allIdle = false);

    /** Counts distinct live writer backings last assigned to this exact peer, epoch and class. */
    [[nodiscard]] std::size_t classBackingCount(
        GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, std::size_t bytes, std::size_t alignment) const;

    /**
     * Reports whether an active exact writer class has reached its slot limit, including published
     * backings that cannot yet be regranted. Idle backings do not occupy a slot.
     */
    [[nodiscard]] bool writerClassSlotsFull(
        GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, std::size_t bytes, std::size_t alignment) const;

    /**
     * Counts the slots the exact writer class currently occupies, including published backings
     * that cannot yet be regranted; idle backings do not occupy a slot. Zero when the epoch is
     * not an active writer or the class is not declared there.
     */
    [[nodiscard]] std::size_t writerClassInFlightSlots(
        GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, std::size_t bytes, std::size_t alignment) const;

    /** Copies authoritative global arena accounting when the arena still exists. */
    [[nodiscard]] std::optional<GraphicsEngineStats> globalArenaStats() const;

    /**
     * Payload charge above the arena reclaim target T (see retireExcessBackings): the live Adaptive
     * excess under the arena lock. In Fixed mode there is no sampled target, so a positive target
     * carried by the latest budget event bounds the excess and otherwise it is unbounded.
     */
    [[nodiscard]] std::size_t reclaimExcessBytes() const;
    /** The target bounding reclaimExcessBytes(), when this broker has one; no value means unbounded. */
    [[nodiscard]] std::optional<std::size_t> reclaimTargetBytes() const;

    /**
     * Checks mapping shape and the producer's optional independent cap. Arena budget and pressure
     * are checked at grant time. An inactive writer epoch reports Disconnected.
     */
    [[nodiscard]] GraphicsClassFeasibility classFeasibility(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t bytes,
        std::size_t alignment) const;

    [[nodiscard]] GraphicsBrokerResult<void> registerReaderPeer(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    /**
     * Grants one writer backing of the class fitting (@p requestedBytes, @p alignment), regranting an Idle backing of the
     * producer when one exists and otherwise allocating a new one. With @p reuseOnly it never allocates: when no Idle
     * backing is available, or the candidate is lost before it is pinned, the grant fails with Capacity and nothing
     * changes.
     */
    [[nodiscard]] GraphicsBrokerResult<GraphicsWriterGrant> grantWriter(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t requestedBytes,
        std::size_t alignment,
        bool reuseOnly = false);


    /** Same class grant with optional copied evidence from the owner of a refusal. */
    [[nodiscard]] GraphicsBrokerResult<GraphicsWriterGrant> grantWriter(
        GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, std::size_t requestedBytes,
        std::size_t alignment, bool reuseOnly, GraphicsResourceEvidence* evidence);

    [[nodiscard]] GraphicsBrokerResult<GraphicsWritableView> writableView(
        GraphicsLeaseId writerLeaseId,
        std::uint32_t expectedGeneration,
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    /**
     * Grants one writer backing of exactly @p bytes and @p alignment, outside every class: a host-owned producer registered
     * with registerPeer() (any class list, usually empty) materializes content into broker-visible storage this way. The
     * backing is charged to the peer's producer and the global budget by the arena like any grant and refused with
     * Capacity when either cannot hold it; an Idle backing of the same producer and exact size is regranted instead of
     * allocating. No class slot or granted-credit count is involved, so the bound is the budgets alone, and once every
     * holder released it the arena may evict it under budget pressure like any idle backing. The writer lease is used
     * exactly like a class grant: writableView(), publish(), releaseLease().
     */
    [[nodiscard]] GraphicsBrokerResult<GraphicsWriterGrant> grantWriterExact(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t bytes,
        std::size_t alignment);

    /** Same materializer grant with optional copied evidence from the owner of a refusal. */
    [[nodiscard]] GraphicsBrokerResult<GraphicsWriterGrant> grantWriterExact(
        GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, std::size_t bytes,
        std::size_t alignment, GraphicsResourceEvidence* evidence);

    /**
     * Allocates and pins a fixed set of @p spec.bufferCount shared backings all-or-nothing inside the global budget.
     * A count the 32-bit wire field and slot indexes cannot represent is refused with InvalidInput before allocation.
     * Admission first checks an overflow-safe estimate of the count-scaled management storage on its own against
     * the reclaim target, independent of payload size, so a huge count of tiny buffers refuses at once; the
     * estimate never consumes payload budget. Allocation IDs are reserved as one contiguous range and
     * materialized only after admission.
     * The backings belong to this set alone: class buckets, reclaim and arena idle trimming never see them.
     */
    [[nodiscard]] GraphicsBrokerResult<GraphicsCreatedBufferSet> createBufferSet(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        const GraphicsBufferSetSpec& spec,
        GraphicsResourceEvidence* evidence = nullptr);

    /**
     * Regrants @p slotIndex of active fixed set @p setId after its last reader released the backing.
     * Succeeds regardless of memory pressure because the backing stayed charged to the set.
     */
    [[nodiscard]] GraphicsBrokerResult<GraphicsWriterGrant> regrantBufferSetSlot(
        GraphicsBufferSetId setId,
        std::uint32_t slotIndex,
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    /**
     * Releases fixed set @p setId: free buffers are retired and freed at once; buffers still held by readers stay
     * readable until their last reader drops and are then freed without ever being regranted. Until then share() and
     * createLocalReaderView() can add readers.
     */
    [[nodiscard]] GraphicsBrokerResult<void> releaseBufferSet(
        GraphicsBufferSetId setId,
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    /** Live stats of every active (unreleased) fixed buffer set belonging to (@p peerId, @p epoch). */
    [[nodiscard]] std::vector<GraphicsBufferSetStats> bufferSetStats(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch) const;

    /** Total fixed buffer-set records currently tracked by this broker (released sets prune once all slots free). */
    [[nodiscard]] std::size_t trackedBufferSetCount() const;

    /**
     * Identifies @p allocation as a host-local read-only view this broker created (see createLocalReaderView()) of a
     * backing whose samples can still have further readers at the view's generation, so a retained frame's storage is recognized
     * as already broker-visible by the broker's own record and never by address. InvalidInput means the allocation is
     * not a view this broker created (another broker's, a peer's or plain storage): it has no identity here. Any other
     * error means it is this broker's view but the backing is no longer current (StaleGeneration, InvalidState,
     * UnknownBacking, or Disconnected after shutdown), which a caller must refuse and never copy.
     */
    [[nodiscard]] GraphicsBrokerResult<GraphicsBrokerBackingIdentity> identifyLocalView(
        const GraphicsAllocation& allocation) const;

    /**
     * Seals the writer's backing. The writer lease stays alive as a retaining holder (a pinned backing that is
     * never regranted) until releaseLease() with the same proof ends it.
     */
    [[nodiscard]] GraphicsBrokerResult<void> publish(
        GraphicsLeaseId writerLeaseId,
        std::uint32_t generation,
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    /**
     * Duplicates the writable descriptor of an active writer lease. Only the lease's own peer and epoch, with
     * the exact generation, can obtain it.
     */
    [[nodiscard]] GraphicsBrokerResult<Ipc::RegionDescriptor> exportWritableDescriptor(
        GraphicsLeaseId writerLeaseId,
        std::uint32_t expectedGeneration,
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    [[nodiscard]] GraphicsBrokerResult<Ipc::RegionDescriptor> exportReadOnlyDescriptor(
        GraphicsAllocationId allocationId,
        std::uint32_t expectedGeneration) const;

    [[nodiscard]] GraphicsBrokerResult<GraphicsReaderLease> share(
        GraphicsAllocationId allocationId,
        std::uint32_t expectedGeneration,
        GraphicsPeerId readerPeerId,
        GraphicsConnectionEpoch readerEpoch);

    /**
     * Rolls back an unsent reader share on recipient transaction failure before outbox commit,
     * clearing only install marks that this share created.
     */
    [[nodiscard]] GraphicsBrokerResult<void> rollbackUnsentShare(
        const GraphicsReaderLease& lease);

    /**
     * Creates a host-local read-only allocation view of a Published/Shared backing pinned at @p expectedGeneration.
     * The returned view carries the owning engine's admission domain ID so Managed GraphicsViewer instances and
     * same-engine GraphicsProducer::importFrame() calls recognize it as already admitted without copying, while
     * foreign engines treat it as foreign-domain storage.
     */
    [[nodiscard]] GraphicsBrokerResult<GraphicsAllocationRef> createLocalReaderView(
        GraphicsAllocationId allocationId,
        std::uint32_t expectedGeneration);

    [[nodiscard]] GraphicsBrokerResult<void> releaseLease(
        GraphicsLeaseId leaseId,
        std::uint32_t expectedGeneration,
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    /**
     * Ends a healthy epoch whose peer released everything. Fails with OutstandingHolders, without changing
     * state, while any writer or reader lease of the epoch is still held. Releases the epoch's open buffer sets.
     */
    [[nodiscard]] GraphicsBrokerResult<void> closeEpoch(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    [[nodiscard]] GraphicsBrokerResult<void> markEpochDisconnectedUncertain(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    [[nodiscard]] GraphicsBrokerResult<void> declareEpochDead(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        const GraphicsDeadEpochProof& proof);

    [[nodiscard]] GraphicsBrokerResult<GraphicsBackingState> backingState(
        GraphicsAllocationId allocationId) const;
    [[nodiscard]] GraphicsBrokerResult<std::uint32_t> backingGeneration(
        GraphicsAllocationId allocationId) const;
    [[nodiscard]] std::size_t activeLeaseCount(GraphicsAllocationId allocationId) const;
    [[nodiscard]] std::size_t leaseRecordCount() const;
    /** Allocates the next unused nonzero connection epoch under the broker lock, or refuses on shutdown/exhaustion. */
    [[nodiscard]] GraphicsBrokerResult<GraphicsConnectionEpoch> allocateEpoch();
    [[nodiscard]] std::size_t grantedCredits(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch) const;
    [[nodiscard]] std::size_t totalGrantedCredits() const;
    [[nodiscard]] std::size_t quarantinedBackingCount() const;

    struct BackingFreedCallback
    {
        std::shared_ptr<void> context;
        void (*notify)(void* context, GraphicsFreedBacking freed) noexcept = nullptr;

        [[nodiscard]] explicit operator bool() const noexcept
        {
            return context != nullptr && notify != nullptr;
        }
    };

    struct CapacityAvailableCallback
    {
        std::shared_ptr<void> context;
        void (*notify)(void* context) noexcept = nullptr;

        [[nodiscard]] explicit operator bool() const noexcept
        {
            return context != nullptr && notify != nullptr;
        }
    };

    struct ReclaimNeededCallback
    {
        std::shared_ptr<void> context;
        void (*notify)(void* context, GraphicsReclaimRequest request) noexcept = nullptr;

        [[nodiscard]] explicit operator bool() const noexcept
        {
            return context != nullptr && notify != nullptr;
        }
    };

    struct BudgetReclaimCallback
    {
        std::shared_ptr<void> context;
        void (*notify)(void*, const graphics_backend_detail::BrokerBudgetEvent&) noexcept = nullptr;
        [[nodiscard]] explicit operator bool() const noexcept { return context != nullptr && notify != nullptr; }
    };

    struct FixedSlotReturnedCallback
    {
        std::shared_ptr<void> context;
        void (*notify)(void* context, GraphicsBufferSetReturnedSlot returned) noexcept = nullptr;
        [[nodiscard]] explicit operator bool() const noexcept { return context != nullptr && notify != nullptr; }
    };

    class GRAPHICSENGINEBACKEND_EXPORT CallbackRegistration final
    {
    public:
        CallbackRegistration() noexcept = default;
        ~CallbackRegistration();
        CallbackRegistration(const CallbackRegistration&) = delete;
        CallbackRegistration& operator=(const CallbackRegistration&) = delete;
        CallbackRegistration(CallbackRegistration&& other) noexcept;
        CallbackRegistration& operator=(CallbackRegistration&& other) noexcept;

        [[nodiscard]] bool isRegistered() const noexcept;
        [[nodiscard]] explicit operator bool() const noexcept { return isRegistered(); }
        void unregister() noexcept;

    private:
        friend class GraphicsSharedBroker;
        CallbackRegistration(std::weak_ptr<Impl> broker, std::uint8_t slot, std::uint64_t registrationId) noexcept;

        std::weak_ptr<Impl> m_broker;
        std::uint8_t m_slot = 0;
        std::uint64_t m_registrationId = 0;
    };

    using BackingFreedRegistration = CallbackRegistration;
    using CapacityAvailableRegistration = CallbackRegistration;
    using ReclaimNeededRegistration = CallbackRegistration;

    /**
     * Observes backings freed by the arena, so peers can drop their mappings. The callback runs on the thread
     * that drove the arena event, outside every broker and arena lock, and may run concurrently with itself. No
     * new callback starts after shutdown() or after the returned registration is unregistered or destroyed; a
     * running one may finish later. Refuses an empty callback with InvalidInput and a second registration while
     * one is active with CallbackAlreadySet.
     */
    [[nodiscard]] GraphicsBrokerResult<BackingFreedRegistration> setBackingFreedCallback(
        BackingFreedCallback callback);

    /** Observes idle capacity or adaptive budget recovery outside arena and broker locks. */
    [[nodiscard]] GraphicsBrokerResult<CapacityAvailableRegistration> setCapacityAvailableCallback(
        CapacityAvailableCallback callback);

    /** Observes budget-full writer grant Capacity refusals outside every broker and arena lock. */
    [[nodiscard]] GraphicsBrokerResult<ReclaimNeededRegistration> setReclaimNeededCallback(
        ReclaimNeededCallback callback);

    /** Observes every revision-accepted budget event, including pressure and recovery, outside broker and arena locks. */
    [[nodiscard]] GraphicsBrokerResult<CallbackRegistration> setBudgetReclaimCallback(BudgetReclaimCallback callback);

    /** Observes fixed buffer-set slots whose last reader dropped, outside broker and arena locks. */
    [[nodiscard]] GraphicsBrokerResult<CallbackRegistration> setFixedSlotReturnedCallback(
        FixedSlotReturnedCallback callback);

    void shutdown() noexcept;

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
    void deliverBudgetEventForTesting(const graphics_backend_detail::BrokerBudgetEvent& event) noexcept;
#endif

private:
    [[nodiscard]] GraphicsBrokerResult<GraphicsWriterGrant> grantWriterImpl(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t requestedBytes,
        std::size_t alignment,
        bool exact,
        bool reuseOnly = false,
        GraphicsResourceEvidence* evidence = nullptr);

    [[nodiscard]] GraphicsBrokerResult<void> applyClassTargets(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::vector<GraphicsBackingClass> classes,
        bool allowLower);

    [[nodiscard]] GraphicsBrokerResult<void> releaseLeaseImpl(
        GraphicsLeaseId leaseId,
        std::uint32_t expectedGeneration,
        GraphicsAllocationId expectedAllocationId,
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        bool requireReader,
        bool clearReaderInstallMark);

    std::shared_ptr<Impl> m_impl;
};
