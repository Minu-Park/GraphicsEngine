#pragma once

/**
 * @file GraphicsFramePlaneHost.h
 * @brief Host side of the frame-plane session protocol over GraphicsSharedBroker and LocalIpc.
 *
 * The host authenticates each peer process, binds it to a never-reused connection epoch and the broker, grants a
 * producer its credits ahead of time, publishes and shares frames over checked messages, and ends an epoch either
 * cleanly (the peer released everything) or as an uncertain disconnect that only a verified process exit retires.
 *
 * Threads: every session owns one I/O thread that owns receiving, plus one process watcher. All consumer callbacks
 * run on a session's I/O thread, never concurrently for one session and never after shutdown() returns. A callback
 * must not call shutdown(); marshalling to a GUI thread is the consumer's job. Sends from any thread are safe.
 */

#include "GraphicsEngineFramePlaneExport.h"
#include "backend/GraphicsSharedBroker.h"
#include "engine/GraphicsFrame.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"
#include "frameplane/GraphicsFramePlaneTypes.h"
#include "frameplane/GraphicsPeerProcess.h"
#include "ipc/IpcChannel.h"

#include <QString>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace GraphicsFramePlane {

class GraphicsFramePlaneHost;
class GraphicsHostMaterializer;
struct HostShared;

/**
 * Host-side single-use invitation binding a peer id, role, IPC channel, and 128-bit CSPRNG nonce.
 * The producer passed to createProducerInvitation() must outlive the accept() call that consumes it.
 */
class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsPeerInvitation final
{
public:
    ~GraphicsPeerInvitation();
    GraphicsPeerInvitation(const GraphicsPeerInvitation&) = delete;
    GraphicsPeerInvitation& operator=(const GraphicsPeerInvitation&) = delete;
    GraphicsPeerInvitation(GraphicsPeerInvitation&&) noexcept;
    GraphicsPeerInvitation& operator=(GraphicsPeerInvitation&&) noexcept;

    [[nodiscard]] GraphicsPeerId peerId() const noexcept { return m_peerId; }
    [[nodiscard]] GraphicsPeerRole role() const noexcept { return m_role; }
    [[nodiscard]] const std::vector<GraphicsBackingClass>& classes() const noexcept { return m_classes; }
    [[nodiscard]] bool isConsumed() const noexcept { return m_consumed; }
    /** True for a Reader that every published batch is broadcast to; false when it only receives targeted offers. */
    [[nodiscard]] bool receivesBroadcast() const noexcept { return m_broadcast; }

    /** Opaque text passed to the child process (endpoint + 128-bit nonce). */
    [[nodiscard]] QString childToken() const;

    /** Host IPC channel (for childProcessSetup before spawn). Null once accepted or rejected. */
    [[nodiscard]] Ipc::IpcChannel* channel() noexcept { return m_channel.get(); }
    [[nodiscard]] const Ipc::IpcChannel* channel() const noexcept { return m_channel.get(); }

private:
    friend class GraphicsFramePlaneHost;

    GraphicsPeerInvitation(
        std::unique_ptr<Ipc::IpcChannel> channel,
        GraphicsPeerId peerId,
        GraphicsPeerRole role,
        const GraphicsProducer* producer,
        std::vector<GraphicsBackingClass> classes,
        std::array<std::uint8_t, kNonceBytes> nonce,
        bool broadcast) noexcept;

    void consume() noexcept;

    std::unique_ptr<Ipc::IpcChannel> m_channel;
    GraphicsPeerId m_peerId = 0;
    GraphicsPeerRole m_role = GraphicsPeerRole::Producer;
    const GraphicsProducer* m_producer = nullptr;
    std::vector<GraphicsBackingClass> m_classes;
    std::array<std::uint8_t, kNonceBytes> m_nonce{};
    bool m_broadcast = true;
    bool m_consumed = false;
};

/** Names one targeted offer of a session; ids are never reused within the session. */
using GraphicsOfferId = std::uint64_t;

/** Typed outcome of a targeted offer; an Enqueued offer is accepted for sending, not received. */
enum class GraphicsOfferStatus : std::uint8_t
{
    Enqueued = 0,
    /** The session has no Read capability. */
    NotReader,
    SessionEnded,
    /** No frames, more frames than a message carries, an empty or malformed frame, a span outside its backing, no storage at all, or more distinct backings than one import handles. */
    InvalidFrame,
    /** The correlation bytes exceed kMaxRouteBytes. */
    CorrelationTooLarge,
    /** A backing of a frame is still Writable. */
    NotPublished,
    /** A broker-visible backing is no longer Published or Shared at the frame's generation. */
    StaleBacking,
    /** A backing is not broker-visible and the caller gave no materializer. */
    NeedsMaterialization,
    /** Materialization needs more than the producer or global budget can give. */
    MaterializationCapacity,
    /** The materializer's host peer is not registered, active or is the wrong epoch. */
    MaterializationRegistration,
    /** The destination storage could not be allocated or mapped. */
    MaterializationAllocation,
    /** The destination could not be written or sealed. */
    MaterializationCopy,
    /** The broker or channel refused the offer. */
    Refused
};

struct GraphicsOfferResult
{
    GraphicsOfferStatus status = GraphicsOfferStatus::Refused;
    /** Nonzero only for an Enqueued offer. */
    GraphicsOfferId offerId = 0;

    [[nodiscard]] bool enqueued() const noexcept { return status == GraphicsOfferStatus::Enqueued; }
};

/**
 * Counters of one host materializer. Every number is cumulative except the live* ones, which describe what the
 * materializer holds right now.
 */
struct GraphicsMaterializeStats
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::uint64_t producerId = 0;
    /** Unique extents copied into broker-visible storage, one copy each, and the source bytes they copied. */
    std::uint64_t materializedBackings = 0;
    std::uint64_t copiedBytes = 0;
    /** Offers that found a valid representation of their source extent and copied nothing. */
    std::uint64_t reuseHits = 0;
    /** Cached representations dropped because their destination was no longer valid; the next offer copies again. */
    std::uint64_t rematerialized = 0;
    /** Representations released: source no longer used by anyone else, trim(), evictAll(), capacity retry or rollback. */
    std::uint64_t evictions = 0;
    std::uint64_t capacityRefusals = 0;
    std::uint64_t registrationRefusals = 0;
    std::uint64_t allocationRefusals = 0;
    std::uint64_t copyRefusals = 0;
    /** Representations the cache currently holds and the bytes charged to the host producer for them. */
    std::size_t liveRepresentations = 0;
    std::size_t liveChargedBytes = 0;
};

/** One representation a materializer holds: the broker backing that carries a copy of one source extent. */
struct GraphicsMaterializedBacking
{
    GraphicsAllocationId allocationId = 0;
    std::uint32_t generation = 0;
    /** Bytes of the backing charged to the host producer and the global budget. */
    std::size_t chargedBytes = 0;
    /** Source bytes the copy holds (the charged bytes minus the alignment pad). */
    std::size_t copiedBytes = 0;
};

/** An operation on one exact backing class, serialized with demand and grant processing. */
struct GraphicsClassControlOp
{
    enum class Kind : std::uint8_t { SetTarget, Raise, Deactivate };
    std::size_t bytes = 0;
    std::size_t alignment = 0;
    Kind kind = Kind::SetTarget;
    /** Positive baseline for SetTarget/Raise, zero for Deactivate. */
    std::size_t slotCount = 0;
    /** Inclusive Peer admission fence. Reactivation must cover sequences the host had received by deactivation. */
    std::uint64_t demandCutoff = 0;
};

/** Terminal I/O-side disposition of one control operation. */
enum class GraphicsClassControlOutcome : std::uint8_t
{
    Applied,
    Partial,
    Unsupported,
    TransientFailure,
    Invalid,
    Stale,
    Closed,
    Deactivated
};

/** Machine-readable detail for a control outcome. */
enum class GraphicsClassControlReason : std::uint8_t
{
    None,
    MetadataLimit,
    StructuralLimit,
    BrokerFailure,
    InvalidOperation,
    Refused,
    Inactive,
    EpochClosed
};

/** One operation's result, delivered in submission and batch order. */
struct GraphicsClassControlResult
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t bytes = 0;
    std::size_t alignment = 0;
    std::uint64_t controlRevision = 0;
    std::size_t requestedSlots = 0;
    std::size_t previousAppliedSlots = 0;
    std::size_t appliedSlots = 0;
    GraphicsClassControlOutcome outcome = GraphicsClassControlOutcome::Closed;
    GraphicsClassControlReason reason = GraphicsClassControlReason::EpochClosed;
};

/** Copied observation of one exact writer class. Counts include live retained and quarantined backings. */
struct GraphicsClassControlSnapshot
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t bytes = 0;
    std::size_t alignment = 0;
    std::size_t requestedSlots = 0;
    std::size_t appliedSlots = 0;
    std::size_t effectiveSlots = 0;
    bool active = false;
    std::size_t allocatedBackings = 0;
    /** Remote wallet readiness is unavailable to the host. */
    std::optional<std::size_t> availableBackings;
    std::uint64_t controlRevision = 0;
    std::uint64_t observationRevision = 0;
    std::optional<std::size_t> globalMemoryBudgetBytes;
    std::optional<std::size_t> globalManagedBytes;
};

/** The decision reported by a frame resource observation. */
enum class GraphicsResourceTransition : std::uint8_t
{
    DemandResult,
    ClassControl,
    PressureEntered,
    PressureExited,
    RefillSuppressed,
    RefillFailed,
    MaterializationFailed
};

/** Copied resource decision. A sequence or control revision is meaningful in the specified peer and epoch. */
struct GraphicsFrameResourceObservation
{
    GraphicsResourceTransition transition = GraphicsResourceTransition::DemandResult;
    GraphicsResourceEvidence evidence;
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    /** Exact class shape, absent for materialization outside writer classes. */
    std::optional<std::size_t> bytes;
    std::optional<std::size_t> alignment;
    std::optional<std::uint64_t> demandSequence;
    std::optional<std::uint64_t> controlRevision;
    std::optional<ClassDemandOutcome> demandOutcome;
    std::optional<GraphicsClassControlOutcome> controlOutcome;
    std::optional<GraphicsOfferStatus> materializationOutcome;
    std::optional<std::size_t> appliedSlots;
    std::optional<std::size_t> effectiveSlots;
};

/** Consumer callbacks; all run on the reporting session's I/O thread. */
struct GraphicsFramePlaneHostCallbacks
{
    /** A producer published a frame batch. The frames keep their read-only backings alive after shutdown. */
    std::function<void(GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, GraphicsFrameBatchView batch)> onFrame;
    /**
     * The peer released the last lease of a targeted offer, so it no longer holds any storage of it. Never runs for a
     * broadcast frame. Unset costs nothing.
     */
    std::function<void(GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, GraphicsOfferId offerId)> onOfferReleased;
    /** A producer demanded backing capacity for (bytes, alignment); coalesced to at most one in-flight per shape. */
    std::function<void(GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, std::size_t bytes, std::size_t alignment)> onClassDemand;
    std::function<void(const GraphicsSessionEvent& event)> onSessionEvent;
    /** Reports the terminal result of each accepted control op after I/O-side application. */
    std::function<void(const GraphicsClassControlResult& result)> onClassControl;
    /** Optional sink for class resource decisions, delivered on the session I/O thread outside owner locks. */
    std::function<void(const GraphicsFrameResourceObservation& observation)> onResourceObservation;
};

/** One accepted peer. The host keeps it registered until the session has ended and a later accept() or shutdown(). */
class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsFramePlaneHostSession final
{
public:
    ~GraphicsFramePlaneHostSession();
    GraphicsFramePlaneHostSession(const GraphicsFramePlaneHostSession&) = delete;
    GraphicsFramePlaneHostSession& operator=(const GraphicsFramePlaneHostSession&) = delete;

    [[nodiscard]] GraphicsPeerId peerId() const noexcept;
    [[nodiscard]] GraphicsConnectionEpoch epoch() const noexcept;
    [[nodiscard]] GraphicsPeerRole role() const noexcept;
    [[nodiscard]] const GraphicsPeerProcess& peerProcess() const noexcept;
    [[nodiscard]] GraphicsFramePlaneStats stats() const;

    /** True once the channel has ended and the epoch was closed or marked uncertain. */
    [[nodiscard]] bool hasEnded() const noexcept;
    /** True once the pinned process exited and the epoch was declared dead. */
    [[nodiscard]] bool isEpochDead() const noexcept;

    /**
     * Queues a batch on the producer I/O thread and returns its nonzero session-local revision.
     * Zero means the batch was not accepted. Each accepted operation completes via onClassControl,
     * including pending operations when the session closes. A positive SetTarget can reactivate a class.
     */
    [[nodiscard]] std::uint64_t submitClassControl(Span<const GraphicsClassControlOp> ops);

    /** Copies the latest control and allocation observation for an exact class, or returns empty if the class has no control or declaration record. */
    [[nodiscard]] std::optional<GraphicsClassControlSnapshot> classSnapshot(
        std::size_t bytes, std::size_t alignment) const;

    /** Queues a growth-only batch. True means accepted for processing. Use submitClassControl for outcomes. */
    [[nodiscard]] bool prepareClasses(Span<const GraphicsBackingClass> classes);

    /** Queues a positive baseline batch. True means accepted for processing. Use submitClassControl for outcomes. */
    [[nodiscard]] bool setClassTargets(Span<const GraphicsBackingClass> classes);

    /**
     * Refuses future capacity requests for `(bytes, alignment)` on this producer session and notifies the peer
     * via ClassRefused (sticky for that shape on this session).
     */
    [[nodiscard]] bool refuseClass(
        std::size_t bytes,
        std::size_t alignment,
        const QString& reason = {});

    /**
     * Offers retained, Published frames to exactly this one session, which must hold Read capability, with opaque
     * correlation bytes (at most kMaxRouteBytes) that arrive with the frames. Everything is validated before anything
     * is sent: the session is live, every backing is Published, a broker-visible backing is still current at its
     * generation, and every span lies inside its backing. A backing that is already broker-visible Shared is offered
     * directly under a Reader lease, with no copy. Any other backing (heap, Local, external, or a Host-owned Shared
     * block the broker does not know) is materialized once per unique extent into broker-visible Shared storage by
     * @p materializer, which charges it to its registered host producer and the global budget, never to a peer's writer
     * wallet; without a materializer such a frame is refused with NeedsMaterialization. The caller keeps its frames
     * alive for the call. Aliases, offsets and metadata survive: the frame body that arrives is the same frame.
     *
     * Each call is its own offer with its own Reader lease per backing, so offers of the same backing and generation
     * may overlap, release in any order and be repeated; the peer's read-only mapping of a backing is installed once
     * and shared by every offer. A backing is regranted only after every holder of its generation ended. An Enqueued
     * offer is not a receipt; onOfferReleased reports when the peer let go of it. A session that also holds Write
     * capability gets a mapping separate from its writable one. Targeted sessions are never broadcast to. Safe from any
     * thread; serialized per session.
     */
    [[nodiscard]] GraphicsOfferResult offerFrames(
        Span<const GraphicsFrame> frames,
        Span<const std::uint8_t> correlation,
        GraphicsHostMaterializer* materializer = nullptr);

    [[nodiscard]] GraphicsOfferResult offerFrame(
        const GraphicsFrame& frame,
        Span<const std::uint8_t> correlation,
        GraphicsHostMaterializer* materializer = nullptr);

    /** Offers sent and not yet fully released by the peer. */
    [[nodiscard]] std::size_t liveOffers() const noexcept;

    /**
     * Closes the channel. The epoch then ends as uncertain unless the peer already said Goodbye: only the pinned
     * process's exit retires its backings, so the consumer must stop the process.
     */
    void close() noexcept;

private:
    friend class GraphicsFramePlaneHost;
    friend struct HostShared;
    struct Impl;
    explicit GraphicsFramePlaneHostSession(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> m_impl;
};

/**
 * The Host's route from a retained frame to broker-visible Shared storage. It owns one in-process writer peer registered
 * with the common broker for an explicit host producer, so a materialized backing is a real broker backing (state,
 * generation, leases, quarantine and eviction all by the broker), charged to that producer and the global budget through
 * the arena. A Host-owned Shared context alone would not be.
 *
 * Per unique extent of a source backing it allocates one exactly-sized backing (grantWriterExact), copies the extent with
 * its source retained for the whole copy, seals it and keeps the writer lease as the representation's retaining
 * holder. A later offer of the same source backing (identity, generation, extent and layout; the representation holds a
 * reference to the source so the identity cannot be reused) finds that representation and copies nothing. A
 * representation is released, and then evicted by the arena under budget pressure like any idle backing, when its
 * source is no longer used by anyone else (checked at every offer, by trim() and on a capacity refusal), by evictAll()
 * and on destruction. Its bytes stay charged until every remote holder released the backing as well. Calls are
 * serialized by one mutex; the copy runs under it but under no arena or broker lock.
 */
class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsHostMaterializer final
{
public:
    /**
     * Registers @p hostProducer (which must belong to the broker's engine) as a writer peer @p peerId on a fresh epoch of
     * the host's broker. Fails with the broker's error when the producer is not active, belongs to another engine or the
     * epoch cannot be registered.
     */
    [[nodiscard]] static GraphicsBrokerResult<std::unique_ptr<GraphicsHostMaterializer>> create(
        GraphicsFramePlaneHost& host,
        const GraphicsProducer& hostProducer,
        GraphicsPeerId peerId);

    ~GraphicsHostMaterializer();
    GraphicsHostMaterializer(const GraphicsHostMaterializer&) = delete;
    GraphicsHostMaterializer& operator=(const GraphicsHostMaterializer&) = delete;

    [[nodiscard]] GraphicsPeerId peerId() const noexcept;
    [[nodiscard]] GraphicsConnectionEpoch epoch() const noexcept;
    [[nodiscard]] std::uint64_t producerId() const noexcept;
    [[nodiscard]] GraphicsMaterializeStats stats() const;
    /** The representations held right now, most recently used last: backing id, generation and the bytes charged for each. */
    [[nodiscard]] std::vector<GraphicsMaterializedBacking> representations() const;

    /** Releases every representation whose source nobody else uses any more; returns how many. */
    std::size_t trim();
    /** Releases every representation; remote holders keep the backings alive until they release them. */
    void evictAll();

private:
    friend class GraphicsFramePlaneHostSession;
    friend struct HostShared;
    struct Impl;
    explicit GraphicsHostMaterializer(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> m_impl;
};

struct GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsPeerAcceptResult
{
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsPeerRejectReason rejectReason = GraphicsPeerRejectReason::None;
    QString errorMessage;

    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(session); }
};

/** One host per broker: it owns the broker's backing-freed callback. */
class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsFramePlaneHost final
{
public:
    /** Creates the host and registers its backing-freed callback on @p broker, failing if one is already set. */
    [[nodiscard]] static GraphicsBrokerResult<std::unique_ptr<GraphicsFramePlaneHost>> create(
        GraphicsSharedBroker& broker,
        GraphicsFramePlaneHostCallbacks callbacks = {},
        QString* error = nullptr);

    ~GraphicsFramePlaneHost();

    GraphicsFramePlaneHost(const GraphicsFramePlaneHost&) = delete;
    GraphicsFramePlaneHost& operator=(const GraphicsFramePlaneHost&) = delete;

    [[nodiscard]] GraphicsSharedBroker& broker() noexcept { return m_broker; }

    /**
     * Returns nullptr when @p classes exceed the per-epoch metadata bounds (more than kMaxBackingClasses classes or a
     * slotCount sum above kMaxWriterSlots); the same applies to createReadWriteInvitation().
     */
    [[nodiscard]] std::unique_ptr<GraphicsPeerInvitation> createProducerInvitation(
        GraphicsPeerId peerId,
        const GraphicsProducer& producer,
        std::vector<GraphicsBackingClass> classes,
        QString* error = nullptr);

    /**
     * One authenticated peer that holds Write and Read capability together: it is granted writer credits like a
     * producer and receives offered frames like a reader, all on one peer id, epoch and pinned process.
     */
    [[nodiscard]] std::unique_ptr<GraphicsPeerInvitation> createReadWriteInvitation(
        GraphicsPeerId peerId,
        const GraphicsProducer& producer,
        std::vector<GraphicsBackingClass> classes,
        QString* error = nullptr);

    [[nodiscard]] std::unique_ptr<GraphicsPeerInvitation> createReaderInvitation(
        GraphicsPeerId peerId,
        QString* error = nullptr);

    /** A Reader that is excluded from the automatic broadcast of published batches and receives only targeted offers. */
    [[nodiscard]] std::unique_ptr<GraphicsPeerInvitation> createOfferedReaderInvitation(
        GraphicsPeerId peerId,
        QString* error = nullptr);

    /**
     * Waits for the invited peer, pins its process, and runs the handshake. The pinned pid is taken after the
     * connection, so a consumer that owns the process object should pin right after spawn and use the overload below.
     */
    [[nodiscard]] GraphicsPeerAcceptResult accept(
        GraphicsPeerInvitation& invitation,
        std::uint64_t expectedPid,
        int timeoutMs = 10000);

    [[nodiscard]] GraphicsPeerAcceptResult accept(
        GraphicsPeerInvitation& invitation,
        std::unique_ptr<GraphicsPeerProcess> pinnedProcess,
        int timeoutMs = 10000);

    /** Sessions currently registered, including ended ones not yet pruned. */
    [[nodiscard]] std::size_t sessionCount() const;

    /**
     * Closes every session and joins every thread. When it returns no callback is running or will run. Peer
     * processes that are still alive keep their epochs uncertain, so the consumer should stop them first when it
     * wants their backings retired. Frames already delivered stay valid. Not callable from a callback.
     */
    void shutdown() noexcept;

private:
    GraphicsFramePlaneHost(
        GraphicsSharedBroker& broker,
        std::shared_ptr<HostShared> shared,
        GraphicsSharedBroker::BackingFreedRegistration freedRegistration,
        GraphicsSharedBroker::CapacityAvailableRegistration capacityRegistration,
        GraphicsSharedBroker::ReclaimNeededRegistration reclaimRegistration,
        GraphicsSharedBroker::CallbackRegistration budgetRegistration) noexcept;

    [[nodiscard]] std::unique_ptr<GraphicsPeerInvitation> createReaderInvitationImpl(
        GraphicsPeerId peerId,
        bool broadcast,
        QString* error);

    [[nodiscard]] GraphicsPeerAcceptResult handshake(
        GraphicsPeerInvitation& invitation,
        std::unique_ptr<GraphicsPeerProcess> pinnedProcess,
        int timeoutMs);

    GraphicsSharedBroker& m_broker;
    std::shared_ptr<HostShared> m_shared;
    GraphicsSharedBroker::BackingFreedRegistration m_freedRegistration;
    GraphicsSharedBroker::CapacityAvailableRegistration m_capacityRegistration;
    GraphicsSharedBroker::ReclaimNeededRegistration m_reclaimRegistration;
    GraphicsSharedBroker::CallbackRegistration m_budgetRegistration;
};

} // namespace GraphicsFramePlane
