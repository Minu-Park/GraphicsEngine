#pragma once

#include "GraphicsEngineFramePlaneExport.h"
#include "backend/GraphicsSharedBroker.h"
#include "engine/GraphicsFrameInternals.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"

#include "frameplane/FramePlaneValues.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <type_traits>

namespace GraphicsFramePlane {

/** Lightweight C++17 non-owning span view compatible with contiguous ranges and initializer lists. */
template <typename T>
class Span final
{
public:
    using element_type = T;
    using value_type = std::remove_cv_t<T>;
    using size_type = std::size_t;
    using iterator = T*;
    using const_iterator = const T*;

    constexpr Span() noexcept = default;
    constexpr Span(T* const data, const std::size_t size) noexcept
        : m_data(size == 0U ? nullptr : data)
        , m_size(size)
    {
    }
    template <std::size_t N>
    constexpr Span(T (&arr)[N]) noexcept
        : m_data(arr)
        , m_size(N)
    {
    }
    template <typename U, std::size_t N, std::enable_if_t<std::is_convertible_v<U (*)[], T (*)[]>, int> = 0>
    constexpr Span(std::array<U, N>& arr) noexcept
        : m_data(arr.data())
        , m_size(N)
    {
    }
    template <typename U, std::size_t N, std::enable_if_t<std::is_convertible_v<const U (*)[], T (*)[]>, int> = 0>
    constexpr Span(const std::array<U, N>& arr) noexcept
        : m_data(arr.data())
        , m_size(N)
    {
    }
    template <typename Container,
              std::enable_if_t<
                  !std::is_same_v<std::decay_t<Container>, Span>
                  && std::is_convertible_v<decltype(std::declval<Container&>().data()), T*>
                  && std::is_convertible_v<decltype(std::declval<Container&>().size()), std::size_t>,
                  int> = 0>
    constexpr Span(Container& c) noexcept
        : m_data(c.size() == 0U ? nullptr : c.data())
        , m_size(c.size())
    {
    }
    template <typename Container,
              std::enable_if_t<
                  !std::is_same_v<std::decay_t<Container>, Span>
                  && std::is_convertible_v<decltype(std::declval<const Container&>().data()), T*>
                  && std::is_convertible_v<decltype(std::declval<const Container&>().size()), std::size_t>,
                  int> = 0>
    constexpr Span(const Container& c) noexcept
        : m_data(c.size() == 0U ? nullptr : c.data())
        , m_size(c.size())
    {
    }
    template <typename U = T, std::enable_if_t<std::is_const_v<U>, int> = 0>
    constexpr Span(std::initializer_list<value_type> il) noexcept
        : m_data(il.size() == 0U ? nullptr : il.begin())
        , m_size(il.size())
    {
    }

    [[nodiscard]] constexpr T* data() const noexcept { return m_data; }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] constexpr std::size_t size_bytes() const noexcept { return m_size * sizeof(T); }
    [[nodiscard]] constexpr bool empty() const noexcept { return m_size == 0U; }
    [[nodiscard]] constexpr T& operator[](const std::size_t index) const noexcept { return m_data[index]; }
    [[nodiscard]] constexpr T& front() const noexcept { return m_data[0]; }
    [[nodiscard]] constexpr T& back() const noexcept { return m_data[m_size - 1U]; }
    [[nodiscard]] constexpr iterator begin() const noexcept { return m_data; }
    [[nodiscard]] constexpr iterator end() const noexcept { return m_data + m_size; }
    [[nodiscard]] constexpr Span subspan(const std::size_t offset, const std::size_t count) const noexcept
    {
        if (offset > m_size || count > m_size - offset) return {};
        return Span(m_data + offset, count);
    }

private:
    T* m_data = nullptr;
    std::size_t m_size = 0;
};

/** Callback view of an atomic P3 batch transfer; frames may be moved or shared, routeBytes is valid during the callback. */
class GraphicsFrameBatchView final
{
public:
    constexpr GraphicsFrameBatchView() noexcept = default;
    constexpr GraphicsFrameBatchView(
        GraphicsFrame* const frames,
        const std::size_t frameCount,
        const std::uint8_t* const routeData,
        const std::size_t routeSize) noexcept
        : m_frames(frameCount == 0U ? nullptr : frames)
        , m_frameCount(frameCount)
        , m_routeData(routeSize == 0U ? nullptr : routeData)
        , m_routeSize(routeSize)
    {
    }

    [[nodiscard]] constexpr std::size_t size() const noexcept { return m_frameCount; }
    [[nodiscard]] constexpr bool empty() const noexcept { return m_frameCount == 0U; }
    [[nodiscard]] constexpr GraphicsFrame& operator[](const std::size_t index) const noexcept { return m_frames[index]; }
    [[nodiscard]] constexpr GraphicsFrame& frame(const std::size_t index) const noexcept { return m_frames[index]; }
    [[nodiscard]] constexpr Span<GraphicsFrame> frames() const noexcept { return {m_frames, m_frameCount}; }
    [[nodiscard]] constexpr GraphicsFrame* begin() const noexcept { return m_frames; }
    [[nodiscard]] constexpr GraphicsFrame* end() const noexcept { return m_frames + m_frameCount; }
    [[nodiscard]] constexpr Span<const std::uint8_t> routeBytes() const noexcept { return {m_routeData, m_routeSize}; }

private:
    GraphicsFrame* m_frames = nullptr;
    std::size_t m_frameCount = 0;
    const std::uint8_t* m_routeData = nullptr;
    std::size_t m_routeSize = 0;
};

/** Readiness state of a requested backing class shape on a producer peer session. */
enum class GraphicsClassState : std::uint8_t
{
    NotPrepared = 0,
    Demanded,
    Cold,
    Ready,
    Pinned,
    Refused
};

/** Outcome of waiting for a credit on a producer peer session. */
enum class GraphicsCreditWaitStatus : std::uint8_t
{
    Ready = 0,
    Refused,
    Cancelled,
    Closed,
    Timeout,
    InvalidInput,
    /**
     * Every credit the class can hold is held by the caller's own unsubmitted outputs and the Host reported no growth for
     * this attempt: waiting could never end.
     */
    SelfDependent
};

/**
 * Whether a credit for one shape can still arrive without the caller finishing its own work. The caller passes how many
 * credits of the shape it holds provisionally (reserved, not yet submitted or dropped); the session reports what the
 * class itself can prove.
 */
enum class GraphicsCreditProgress : std::uint8_t
{
    /** A fitting credit is in the wallet: reserving it does not wait. */
    Ready = 0,
    /** None is free, but a credit of the class is held by something other than the caller's provisional outputs, or is in flight. */
    WaitIndependent,
    /**
     * None is free, every credit the class can hold is a provisional output of the caller, and a demand made under this
     * reservation got a no-growth result: refuse instead of waiting.
     */
    SelfDependent,
    /** The class has no prepared credits yet; only a first grant from the broker's unused budget can make progress. */
    ColdClass,
    Refused,
    Closed,
    InvalidInput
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
    Deactivated,
    Retired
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
    MaterializationFailed,
    /** Peer only: one installed backing could not be mapped; the class outcome is a provisioning failure. */
    InstallFailed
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

/** Why a session's channel ended; the host maps it to a clean close or an uncertain disconnect. */
enum class GraphicsSessionEndReason : std::uint8_t
{
    /** The peer released everything and said Goodbye; the epoch closed cleanly. */
    CleanGoodbye = 1,
    /** Goodbye arrived while leases were still held; the epoch is handled as an uncertain disconnect. */
    LeftoverLeases,
    /** The channel ended without Goodbye: EOF alone proves nothing, so the epoch is uncertain. */
    PeerClosed,
    /** A receive or send failed. */
    ChannelError,
    /** The peer broke the protocol; see GraphicsProtocolError. */
    ProtocolError,
    /** This side called close(). */
    LocalClose,
    /** The host or peer object shut down. */
    Shutdown,
    /** Peer failed to map an installed region descriptor. */
    MappingFailed
};

/** Named reason a checked message closed the session. */
enum class GraphicsProtocolError : std::uint8_t
{
    None = 0,
    /** A valid message type that this role may not send in this state, including a replayed Hello. */
    UnexpectedMessage,
    UnknownMessageType,
    /** A count, offset or length failed validation, the message was truncated, or bytes trailed it. */
    MalformedMessage,
    /** A message carried a region descriptor it must not carry. */
    UnsolicitedDescriptor,
    /** A message that needs a region descriptor arrived without one. */
    MissingDescriptor,
    /** A lease id that was never granted to this session (another peer's or epoch's lease, or a stale id). */
    UnknownLease,
    /** A lease's allocation or generation differs from what was granted. */
    LeaseMismatch,
    /** The same lease appears twice in one message. */
    DuplicateLease,
    /** The broker refused to publish a lease. */
    PublishRejected,
    /** The frame body names a storage index outside the message's lease list. */
    StorageIndexOutOfRange,
    /** The frame body failed validation or import. */
    FrameDecodeFailed,
    /** The broker refused a release. */
    ReleaseRejected,
    /** Grant or Frame names a backing that was never installed. */
    UnknownBacking,
    /** A region descriptor could not be mapped or does not match its layout, or a backing is installed twice. */
    InstallRejected,
    /** A Grant does not match the installed backing or the wallet refused the credit. */
    GrantRejected,
    /** An intrusive outbox batch violated link ownership or state invariants. */
    OutboundStateViolation,
    /** Route bytes exceeded kMaxRouteBytes. */
    RouteTooLarge,
    /** Batch count or frame payload structure was invalid. */
    InvalidBatch,
    /** A Publish storage entry claims a role the host's own records contradict (for example a Writer that is already published). */
    StorageRoleMismatch,
    /** A Reader reference names a lease this session does not hold live, or one whose backing or generation differs. */
    ReaderReferenceRejected,
    /** A Reader reference reaches bytes outside the extents the host offered under that lease. */
    ReferenceOutsideOffer,
    /** A Published reference names a writer lease that is not published, not held, or whose backing or generation differs. */
    PublishedReferenceRejected
};

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT const char* endReasonName(GraphicsSessionEndReason reason) noexcept;
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT const char* protocolErrorName(GraphicsProtocolError error) noexcept;

/** Reported on the session's I/O thread. */
struct GraphicsSessionEvent
{
    enum class Kind : std::uint8_t
    {
        /** The channel ended; the epoch is closed (CleanGoodbye) or uncertain (everything else). */
        Ended = 1,
        /** Host only: the pinned process exited and the epoch was declared dead with a verified proof. */
        EpochDead = 2
    };

    Kind kind = Kind::Ended;
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    GraphicsPeerRole role = GraphicsPeerRole::Producer;
    GraphicsSessionEndReason reason = GraphicsSessionEndReason::PeerClosed;
    GraphicsProtocolError protocolError = GraphicsProtocolError::None;
    /** EpochDead only; false when the platform does not report the exit code. */
    bool exitCodeKnown = false;
    std::int64_t exitCode = 0;
    PlaneText detail;
};

/** Monotonic counters of one session, for diagnostics and tests. */
struct GraphicsFramePlaneStats
{
    /** Host: descriptors sent. Peer: backings mapped. Exactly once per backing per peer. */
    std::uint64_t installs = 0;
    /** Host: Retire sent. Peer: Retire received. */
    std::uint64_t retires = 0;
    /** Host: Grant sent. Peer: credits deposited. */
    std::uint64_t grants = 0;
    /** Host: CreditRequest received. Peer: CreditRequest sent. */
    std::uint64_t creditRequests = 0;
    /** Host: Reclaim sent. Peer: Reclaim received. */
    std::uint64_t reclaims = 0;
    /** Host producer: Publish received. Host reader: Frame sent. Peer producer: Publish sent. Peer reader: Frame received. */
    std::uint64_t frames = 0;
    /** Host: Release received. Peer: Release sent. */
    std::uint64_t releases = 0;
    /** Host only: targeted offers accepted for sending, and how many of them the peer has fully released. */
    std::uint64_t offers = 0;
    std::uint64_t offersReleased = 0;
    /** Peer only: backings currently mapped. */
    std::size_t mappedBackings = 0;
    /** Peer only: installs that could not be mapped; each became a per-class provisioning failure, never a session end. */
    std::uint64_t installFailures = 0;
    /** Host only: peak number of backings simultaneously awaiting Retire completion. */
    std::size_t retireHighWater = 0;
    /** Host producer only: publication transactions that reached the product callback, and the Reader and Published references they held. */
    /** Host producer only: writer backings the host sealed (broker publish) on a Publish. A rejected transaction seals none. */
    std::uint64_t writersSealed = 0;
    std::uint64_t transactions = 0;
    std::uint64_t transactionReaderRefs = 0;
    std::uint64_t transactionPublishedRefs = 0;
    /** Peer only: transactions sent, and transactions refused before anything was sealed or sent. */
    std::uint64_t transactionsSent = 0;
    std::uint64_t transactionsAborted = 0;
    /** Peer only: the most transaction outbox records in flight at once, and the records the session has ever created. */
    std::size_t transactionRecordsPeak = 0;
    std::size_t transactionRecordsCreated = 0;
    /** Host producer only: credits whose backing was freed because their class target was lowered (never re-granted). */
    std::uint64_t retiredCredits = 0;
    /** Host producer only: class bytes of the retired credits; the producer and global budgets got them back. */
    std::uint64_t retiredBytes = 0;
    /** Host producer only: credits still above a lowered target that are in use; each retires when its last lease releases. */
    std::size_t retirePending = 0;
    /**
     * Frames whose content took the counted heap fallback because the session's bounded GraphicsFrameContentPool was
     * exhausted. Host: decoded publishes. Peer producer: frames built on context() or frameSource(). Peer reader:
     * decoded frames. A fallback still delivers the frame.
     */
    std::uint64_t contentPoolFallbacks = 0;
};

} // namespace GraphicsFramePlane
