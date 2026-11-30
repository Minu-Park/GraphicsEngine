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
#include <vector>

namespace GraphicsFramePlane {

class GraphicsFramePlaneHost;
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
    /** True for a Reader that every published batch is broadcast to; false when it only receives offerBatch() offers. */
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

/**
 * One published batch exactly as the host received it, in wire form. The views are valid only during the callback that
 * hands them out; a consumer that wants to offer the batch later copies them. Only each lease's allocationId and
 * generation identify storage for an offer; the lease id names the producer's writer lease, not an offer.
 */
struct GraphicsPublishedBatchView
{
    Span<const GraphicsSubmittedLease> leases;
    Span<const std::uint8_t> routeBytes;
    std::size_t frameCount = 0;
    /** The frame bodies as received: for each frame a little-endian u32 byte size followed by the body. */
    Span<const char> framesTail;
};

/** Outcome of offering a published batch to one session; an Enqueued offer is accepted for sending, not received. */
enum class GraphicsOfferResult : std::uint8_t
{
    Enqueued = 0,
    /** The session has no Read capability. */
    NotReader,
    SessionEnded,
    /** A backing is unknown, no longer Published/Shared, or the offered generation is stale. */
    StaleBacking,
    /** An earlier offer of the same backing to this session is still live; one live offer per backing for now. */
    Overlapping,
    /** The batch is malformed or the broker or channel refused it. */
    Refused
};

/** Consumer callbacks; all run on the reporting session's I/O thread. */
struct GraphicsFramePlaneHostCallbacks
{
    /** A producer published a frame batch. The frames keep their read-only backings alive after shutdown. */
    std::function<void(GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, GraphicsFrameBatchView batch)> onFrame;
    /**
     * A producer published a batch; runs right after onFrame with the wire-level storage references. Unset costs
     * nothing. The seam a consumer uses to offer a retained batch to one Read-capable session with offerBatch().
     */
    std::function<void(GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, const GraphicsPublishedBatchView& batch)> onPublishedBatch;
    /** A producer demanded backing capacity for (bytes, alignment); coalesced to at most one in-flight per shape. */
    std::function<void(GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, std::size_t bytes, std::size_t alignment)> onClassDemand;
    std::function<void(const GraphicsSessionEvent& event)> onSessionEvent;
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
     * Adds new classes or raises slotCount on existing classes for a live producer session. Never shrinks
     * existing slot counts (use setClassTargets() for that). Notifies the peer via ClassUpdate and runs grant top-up
     * for new/grown capacity.
     */
    [[nodiscard]] bool prepareClasses(Span<const GraphicsBackingClass> classes);

    /**
     * Sets the slotCount of each class exactly for a live producer session: new classes are added, a higher slotCount
     * grows like prepareClasses(), and a lower one (at least 1; dropping a class is not supported) shrinks the class to
     * that target. Credits the producer holds idle above the target are returned through Reclaim and their backing is
     * freed; a credit in use is retired when its last lease releases instead of being re-granted, and a live allocation
     * or a credit being written is never revoked. All retirement runs on the session's I/O thread, never on a
     * frame-release thread. Raising the target later regrows through the normal path, also while retirements are
     * pending. The peer keeps its larger wallet capacity; it simply receives no grants above the target. Calls for one
     * session must be serialized by the consumer, as the last call wins. See GraphicsFramePlaneStats::retiredCredits.
     */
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
     * Offers a published batch to this one session, which must hold Read capability: shares every backing with it under a
     * Reader lease, installs a read-only mapping when it has none yet and sends the Frame. A session that also holds
     * Write capability gets a mapping of the backing separate from its writable one, never the writable one. Safe from
     * any thread.
     */
    [[nodiscard]] GraphicsOfferResult offerBatch(const GraphicsPublishedBatchView& batch);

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

    /** A Reader that is excluded from the automatic broadcast of published batches and receives only offerBatch() offers. */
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
        GraphicsSharedBroker::ReclaimNeededRegistration reclaimRegistration) noexcept;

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
};

} // namespace GraphicsFramePlane
