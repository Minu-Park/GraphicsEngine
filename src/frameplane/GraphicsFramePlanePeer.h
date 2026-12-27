#pragma once

/**
 * @file GraphicsFramePlanePeer.h
 * @brief Peer side (worker producer or remote reader) of the frame-plane session protocol.
 *
 * A producer peer maps each installed backing once, when the host installs it, and serves reserve() and submit()
 * from credits the host granted ahead of time, so neither waits on the host. publish() sends one message per frame.
 * A reader peer maps each installed backing read-only once and receives one message per frame. Each backing's
 * lease is released when the last local holder of the backing drops, detected by the allocation's final release.
 *
 * Threads: each session owns one I/O thread that owns both reading and asynchronous outbox draining. Callbacks run on
 * it and never after the session is destroyed. Enqueues (publish, goodbye, the Release queued when a frame is dropped)
 * may come from any thread, so a frame may be dropped on any thread. A callback must not destroy its own session.
 */

#include "GraphicsEngineFramePlaneExport.h"
#include "backend/GraphicsSharedBroker.h"
#include "engine/GraphicsFrameInternals.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"
#include "frameplane/GraphicsFramePlaneTypes.h"

#include "frameplane/FramePlaneValues.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace GraphicsFramePlane {

/**
 * A copyable admission token for one exact class and generation of a peer session.
 * Capture it on the control or cold path before checking the caller's cancellation flag.
 */
class GraphicsClassDemandToken final
{
public:
    [[nodiscard]] explicit operator bool() const noexcept { return m_generation != 0U; }

private:
    friend class GraphicsFramePlanePeerSession;
    template <class T>
    [[nodiscard]] bool belongsTo(const std::shared_ptr<T>& session) const noexcept
    {
        return !m_session.owner_before(session) && !session.owner_before(m_session);
    }

    std::weak_ptr<const void> m_session;
    void* m_entry = nullptr;
    std::uint64_t m_generation = 0;
};

/** Local disposition of a cold demand. Queued includes coalescing with an existing demand. */
enum class GraphicsClassDemandStatus : std::uint8_t { Queued, Cancelled, Closed, Refused, Invalid };

/** Copied demand state for one exact peer class. Zero sequence means absent. */
struct GraphicsClassDemandObservation
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t bytes = 0;
    std::size_t alignment = 0;
    std::uint64_t pendingSequence = 0;
    std::uint64_t resolvedSequence = 0;
    std::optional<ClassDemandOutcome> resolvedOutcome;
    /**
     * Peer-local provisioning evidence: present while this class carries a current provisioning-failure
     * claim for installed backings that could not be mapped on this peer. `resolvedOutcome` then reports
     * PlatformAllocation for the class instead of the host's demand outcome. Independently of that claim,
     * `provisioningFailedBackings` always counts the affected writable backings currently held failed by
     * this peer for this class, including backings whose failure a fence removed from the claim; the count
     * drops only when such a backing is retired. The claim itself ends at a fence or when all of its own
     * failed backings have been retired, whichever comes first, even if older fenced-out failures remain.
     */
    std::optional<GraphicsResourceEvidence> provisioningEvidence;
    std::size_t provisioningFailedBackings = 0;
};

/**
 * The exact class demand one `waitForCredit()` call based its outcome on.
 *
 * A wait sends at most one demand of its own, but it may instead coalesce onto a demand another thread already
 * queued or sent, or find an already resolved no-growth result still current for its reservation. Until the
 * wait queues a demand of its own, it relies on the class's current stand-in for its demand -- the current
 * pending or queued demand, or the current no-growth result -- re-evaluated each time it wakes, under the
 * class-state lock and identified by that demand's per-class queue ticket, carried through assignment and
 * resolution. A later demand queued by another thread before this wait queues its own therefore becomes the
 * relied-on demand: it is the demand whose pending state kept this wait from queueing, and whose outcome
 * explains a failed wait. Once the wait queues its own demand, only that ticket counts: no later demand and
 * no token fence can change which sequence the wait relied on, a later demand carries a different ticket,
 * and a wait whose own ticketed demand was assigned and superseded before it could be observed reports
 * sequence zero instead of adopting the later demand. `demandSequence` zero means the wait based its outcome
 * on no demand (for example it returned Ready at entry, was cancelled first, or the class was refused) or
 * that its demand went unobserved.
 * `demandOutcome` is present only when that sequence had already resolved when the wait returned; a still pending
 * sequence reports no outcome. Joining this reference to the host observation with the same peer, epoch, exact
 * class, sequence and outcome therefore proves the deciding owner recorded that decision for this wait, and
 * proves nothing otherwise.
 */
struct GraphicsCreditWaitDemand final
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t bytes = 0;
    std::size_t alignment = 0;
    std::uint64_t demandSequence = 0;
    std::optional<ClassDemandOutcome> demandOutcome;

    [[nodiscard]] explicit operator bool() const noexcept { return demandSequence != 0U; }
};

/**
 * PROPOSAL (D3, not a decided value): the most transaction outbox records a session keeps. A record lives from the moment a
 * publication transaction is accepted until its message has been written to the channel. Evidence for this value is in the
 * S4a-3 report; the bound is a typed refusal (GraphicsPublishResult::OutboxFull), never a growing queue.
 */
inline constexpr std::size_t kProposedMaxTransactionRecords = 16U;

struct GraphicsPeerOptions
{
    int handshakeTimeoutMs = 10000;
    /** Producer capability: the bound of the reusable transaction outbox records (see kProposedMaxTransactionRecords). */
    std::size_t maxTransactionRecords = kProposedMaxTransactionRecords;
    /** Reader only: a frame batch arrived. Runs on the I/O thread; frames keep their read-only backings alive. */
    std::function<void(GraphicsFrameBatchView batch)> onFrame;
    /** The session ended. Runs on the I/O thread. */
    std::function<void(const GraphicsSessionEvent& event)> onSessionEvent;
    /**
     * Optional sink for peer-local resource decisions, delivered on the I/O thread outside owner
     * locks. Currently reported for `GraphicsResourceTransition::InstallFailed`: one installed
     * backing could not be mapped, so its class carries a typed provisioning failure while the
     * session and every other class keep working. Unset costs nothing.
     */
    std::function<void(const GraphicsFrameResourceObservation& observation)> onResourceObservation;
};

enum class GraphicsPublishResult : std::uint8_t
{
    /** Accepted for asynchronous delivery; completion is observed via peer stats() or host receipt. */
    Sent = 0,
    /** Reader sessions do not publish. */
    NotProducer,
    /** The session has ended. */
    Closed,
    /** The frame references no storage this session was granted (or it was already published). */
    NoGrantedStorage,
    /** The frame could not be encoded against the granted storage. */
    EncodeFailed,
    /** The channel refused the message; the session is closed. */
    SendFailed,
    /** routeBytes exceeded kMaxRouteBytes. */
    RouteTooLarge,
    /** Batch is empty, exceeded kMaxFrames, or could not be published atomically. */
    InvalidBatch,
    /** Transaction: a frame references storage this session may not name (heap, Local, external, or a view without a Reader lease). */
    NotShareable,
    /** Transaction: a reader reference is not an authorized borrow of a live Reader lease (stale, released, or outside the offered extents). */
    ReferenceNotAuthorized,
    /** Transaction: every bounded outbox record is in flight; nothing was sealed or sent. */
    OutboxFull,
    /** Transaction: refused before any credit was sealed or anything was sent; the frames and credits are untouched. */
    Aborted,
    /** Transaction: the writer credits were sealed but the message was never committed; dropping the frames releases them canonically. */
    SealedNotSent
};

/** Outcome of asking a peer session whether a span of an allocation it received may be reused as it is. */
enum class GraphicsBorrowCheck : std::uint8_t
{
    /** A live authenticated Reader lease of this peer and epoch covers exactly the offered bytes the span lies in. */
    Authorized = 0,
    /** Not a read-only view this peer bound for an offer: it carries no peer provenance. */
    NotOffered,
    /** The provenance names another peer, epoch or admission domain. */
    ForeignPeer,
    /** The lease is not live: the session closed, or the lease was never held or has been released. */
    LeaseNotLive,
    /** The allocation's backing or generation differs from what the lease was granted for. */
    LeaseMismatch,
    /** The span is not inside the byte ranges the offer carried for that backing. */
    OutsideOfferedExtents
};

class GraphicsFramePlanePeerSession;

/**
 * Move-only handle to a fixed-address shared buffer set created on a producer peer session.
 * Every buffer keeps the same virtual address for the lifetime of the set.
 */
class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsFixedBufferSet final
{
public:
    /** Called on the peer session I/O thread with no GraphicsEngine lock held when the last reader drops slot @p slotIndex. */
    using SlotReturnedCallback = std::function<void(std::size_t slotIndex)>;

    ~GraphicsFixedBufferSet();
    GraphicsFixedBufferSet(const GraphicsFixedBufferSet&) = delete;
    GraphicsFixedBufferSet& operator=(const GraphicsFixedBufferSet&) = delete;
    GraphicsFixedBufferSet(GraphicsFixedBufferSet&& other) noexcept;
    GraphicsFixedBufferSet& operator=(GraphicsFixedBufferSet&& other) noexcept;

    [[nodiscard]] GraphicsBufferSetId id() const noexcept;
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::size_t bytes() const noexcept;
    [[nodiscard]] std::size_t alignment() const noexcept;
    /** Fixed writable address of buffer @p index; null when out of range or after release(). */
    [[nodiscard]] void* data(std::size_t index) const noexcept;

    /**
     * Returns a single-frame context backed by buffer @p index without allocating.
     * Fails when @p index is out of range, currently in flight, or after release().
     */
    [[nodiscard]] GraphicsResult<GraphicsFrameContext> beginSlot(std::size_t index) noexcept;

    /**
     * Renews buffer @p index for another local frame build when a frame built on it was never
     * published on the frame plane (for example an incomplete grab, refused delivery, or fallback copy).
     */
    [[nodiscard]] bool resetSlot(std::size_t index) noexcept;

    /**
     * Ends producer use of this set. Waits for any running SlotReturnedCallback to return, guarantees
     * no further callbacks run, releases unused writer leases, and tells the host to retire the set
     * (frames still held by readers stay readable until their last reader drops). Must not be called
     * from inside SlotReturnedCallback.
     */
    void release() noexcept;

private:
    friend class GraphicsFramePlanePeerSession;
    struct State;
    explicit GraphicsFixedBufferSet(std::shared_ptr<State> state) noexcept;
    std::shared_ptr<State> m_state;
};

class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsFramePlanePeerSession final
{
public:
    ~GraphicsFramePlanePeerSession();
    GraphicsFramePlanePeerSession(const GraphicsFramePlanePeerSession&) = delete;
    GraphicsFramePlanePeerSession& operator=(const GraphicsFramePlanePeerSession&) = delete;

    [[nodiscard]] GraphicsPeerId peerId() const noexcept;
    [[nodiscard]] GraphicsConnectionEpoch epoch() const noexcept;
    [[nodiscard]] GraphicsPeerRole role() const noexcept;
    [[nodiscard]] std::uint64_t domainId() const noexcept;
    [[nodiscard]] std::vector<GraphicsBackingClass> classes() const;

    /** Producer only (null for a reader): reserve() and publication serve from pre-granted credits and never block. */
    [[nodiscard]] GraphicsFrameContext* context() noexcept;
    /** Producer only: whole-frame single-credit context source. */
    [[nodiscard]] GraphicsFrameContextSource& frameSource() noexcept;

    /**
     * Reserves a whole-frame context from available credits with automatic credit requests disabled.
     * A warm caller can use signalWarmMiss() for the prepared class when this returns NoReadyCredit.
     */
    [[nodiscard]] GraphicsResult<GraphicsFrameContext> tryBeginFrame(std::size_t sampleBytes) noexcept;
    /** Producer only: credits currently in the wallet, summed over classes. */
    [[nodiscard]] std::size_t availableCredits() const noexcept;
    /** Producer only: ready credits currently fitting (bytes, alignment). */
    [[nodiscard]] std::size_t availableCreditsFor(std::size_t bytes, std::size_t alignment) const noexcept;

    /** Producer only: current live preparation/refusal/readiness state for (bytes, alignment). */
    [[nodiscard]] GraphicsClassState classState(std::size_t bytes, std::size_t alignment) const noexcept;
    /** Producer only: refusal reason string if (bytes, alignment) was refused by the host. */
    [[nodiscard]] PlaneText classRefusalReason(std::size_t bytes, std::size_t alignment) const;

    /** Copies the latest known demand state for the exact class without allocating. Diagnostic path only. */
    [[nodiscard]] std::optional<GraphicsClassDemandObservation> classDemandObservation(
        std::size_t bytes, std::size_t alignment) const noexcept;

    /** Gets the current admission token for an exact class, or an empty token if unavailable. Cold path only. */
    [[nodiscard]] GraphicsClassDemandToken captureClassDemand(std::size_t bytes, std::size_t alignment);

    /**
     * Invalidates old admission tokens and clears the warm signal for an exact class. Returns the last demand
     * sequence assigned on this session, including queued wire sends, or empty if the fence could not be installed.
     * Fence before acknowledging a stop and pass the cutoff to the host before resuming admission.
     */
    [[nodiscard]] std::optional<std::uint64_t> fenceClassDemand(std::size_t bytes, std::size_t alignment);

    /**
     * Signals a warm miss for a prepared class. A token captured for the current run may be reused.
     * Performs bounded atomic operations and wakes I/O on the transition to pending.
     */
    void signalWarmMiss(const GraphicsClassDemandToken& token) noexcept;

    /** Queues a cold demand for I/O assignment, conditional on the token still being current. */
    [[nodiscard]] GraphicsClassDemandStatus demandClass(const GraphicsClassDemandToken& token);

    /** Producer only: asks the host to prepare or grow a class for (bytes, alignment); coalesced to <=1 in flight per shape. */
    bool demandClass(std::size_t bytes, std::size_t alignment);

    /**
     * Producer only: blocks until a credit is available for (bytes, alignment), refused, cancelled, closed, timed out, or
     * self-dependent. With no free credit it sends one class demand unless one is pending or a no-growth result still
     * applies to the current reservation; it never re-asks inside one wait.
     *
     * When @p waitedDemand is given it always receives the exact demand this wait based its outcome on (see
     * GraphicsCreditWaitDemand): a zero sequence when the wait relied on no demand. Until this wait queues a
     * demand of its own, that is the class's current pending or queued demand or its current no-growth
     * result, re-evaluated each time the wait wakes; once the wait queues its own demand, only that demand
     * counts. The reference is captured inside the wait, so reading classDemandObservation() after the wait
     * returns is never a substitute: another thread can queue or resolve a later demand for the same class
     * in between, and a queued demand may not have been assigned a sequence yet. Passing no pointer keeps
     * the wait exactly as before.
     */
    [[nodiscard]] GraphicsCreditWaitStatus waitForCredit(
        std::size_t bytes,
        std::size_t alignment,
        std::chrono::steady_clock::time_point deadline,
        const std::atomic<bool>* cancel = nullptr,
        std::size_t provisionalHeld = 0,
        GraphicsCreditWaitDemand* waitedDemand = nullptr);

    /** Same wait using a token captured before the caller checked its run cancellation flag. */
    [[nodiscard]] GraphicsCreditWaitStatus waitForCredit(
        const GraphicsClassDemandToken& token,
        std::chrono::steady_clock::time_point deadline,
        const std::atomic<bool>* cancel = nullptr,
        std::size_t provisionalHeld = 0,
        GraphicsCreditWaitDemand* waitedDemand = nullptr);

    /**
     * What the class of (bytes, alignment) can prove about future credits given @p provisionalHeld credits of that shape the
     * caller holds unsubmitted. Never waits. SelfDependent means a wait could not end before the caller finishes: refuse.
     * It needs a no-growth demand result (any outcome but GrantScheduled) observed under the current reservation; once a
     * reserved credit of the class is submitted or dropped, a later attempt demands again instead.
     */
    [[nodiscard]] GraphicsCreditProgress creditProgress(
        std::size_t bytes, std::size_t alignment, std::size_t provisionalHeld = 0) const noexcept;

    /** Wakes any threads currently waiting in waitForCredit(). */
    void notifyCreditWaiters() noexcept;

    /**
     * Producer only: allocates a fixed-address set of @p bufferCount shared buffers of (@p bytes, @p alignment)
     * all-or-nothing inside the global budget. Refused at once when the budget does not allow it; a count whose
     * management list alone exceeds the budget refuses as BufferListCapacity instead of Capacity.
     * Waits for the host's answer or the end of the session; refused with InvalidInput on the session I/O thread.
     * @p onSlotReturned runs on the session I/O thread with no GraphicsEngine lock held whenever the last reader
     * releases a published buffer of this set, and never after the returned handle is released or destroyed.
     */
    [[nodiscard]] GraphicsResult<std::unique_ptr<GraphicsFixedBufferSet>> createBufferSet(
        std::size_t bytes,
        std::size_t alignment,
        std::size_t bufferCount,
        GraphicsFixedBufferSet::SlotReturnedCallback onSlotReturned);

    /** Sends one Publish for a frame built from context() or frameSource(). The frame stays valid until its holders drop. */
    [[nodiscard]] GraphicsPublishResult publish(
        const GraphicsFrame& frame,
        Span<const std::uint8_t> routeBytes = {});

    /** Sends one atomic Publish batch for multiple frames with shared route metadata. */
    [[nodiscard]] GraphicsPublishResult publishBatch(
        Span<const GraphicsFrame* const> frames,
        Span<const std::uint8_t> routeBytes = {});

    /**
     * Publication transaction: one atomic batch of frames whose storage may be new writer backings sealed by this call,
     * authorized immutable reader references (storage the host offered, validated against its live Reader lease and
     * offered extents) and writer backings this session already published and still holds. Every frame is valid with or
     * without a new writer; a reference-only batch consumes no credit. The batch is classified, checked and encoded in full
     * before any credit is sealed; the seal is all-or-nothing and submit-once. The message rides a bounded reusable outbox
     * record of its own, not the first writer lease. A typed refusal before Sent leaves every frame, credit and lease as it
     * was; SealedNotSent is the one case where credits are sealed but nothing was sent (they release canonically when the
     * frames drop). After Sent, an uncertain delivery is the host's quarantine of the epoch, never a rollback.
     */
    [[nodiscard]] GraphicsPublishResult publishTransaction(
        Span<const GraphicsFrame* const> frames,
        Span<const std::uint8_t> routeBytes = {});

    /**
     * Graceful shutdown. Closes publish and credit-request admission, drops unused credits so their Releases queue
     * ahead of Goodbye, appends Goodbye, and waits asynchronously for drain and host close up to a bounded deadline.
     * Call after dropping owned frames; any retained lease makes the host treat the epoch as uncertain. Wait for the
     * Ended event before destroying the session, because explicit close() and destruction are abortive.
     */
    void goodbye() noexcept;
    /** Abortively closes the channel without waiting for queued writes or sending Goodbye. */
    void close() noexcept;

    [[nodiscard]] bool isClosed() const noexcept;
    [[nodiscard]] GraphicsFramePlaneStats stats() const;
    /** Number of released fixed buffer sets still awaiting HostRetire cleanup (0 once all retired). */
    [[nodiscard]] std::size_t releasedBufferSetCount() const;

    /**
     * Reader capability: decides whether bytes [@p data, @p data + @p bytes) of @p allocation, a read-only view this peer
     * bound for an offered frame, may be used as they are, without a copy, by something that builds a new frame on this
     * peer. Domain equality is never enough. Only a view bound to a live Reader lease of this peer and epoch is
     * Authorized, and only for bytes inside the extents the offer's frames actually referenced: the lease names the whole
     * backing, the offer names which parts of it the host meant to share. Nothing here maps, copies or retains anything.
     */
    [[nodiscard]] GraphicsBorrowCheck checkBorrowedSpan(
        const GraphicsAllocationRef& allocation, const void* data, std::size_t bytes) const noexcept;

private:
    friend class GraphicsFramePlanePeer;
    friend class GraphicsFixedBufferSet;
    struct Core;
    explicit GraphicsFramePlanePeerSession(std::shared_ptr<Core> core) noexcept;
    std::shared_ptr<Core> m_core;
};

struct GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsPeerConnectResult
{
    std::unique_ptr<GraphicsFramePlanePeerSession> session;
    GraphicsPeerRejectReason rejectReason = GraphicsPeerRejectReason::None;
    PlaneText errorMessage;

    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(session); }
};

class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsFramePlanePeer final
{
public:
    /** Connects with the invitation text the host gave the process and runs the handshake. */
    [[nodiscard]] static GraphicsPeerConnectResult connect(
        const PlaneText& invitationToken,
        GraphicsPeerRole role,
        GraphicsPeerOptions options = {});
};

} // namespace GraphicsFramePlane
