#pragma once

#include "backend/GraphicsSharedBroker.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"

#include <QString>

#include <cstdint>

namespace GraphicsFramePlane {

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
    Shutdown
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
    OutboundStateViolation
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
    QString detail;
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
    /** Peer only: backings currently mapped. */
    std::size_t mappedBackings = 0;
    /** Host only: peak number of backings simultaneously awaiting Retire completion. */
    std::size_t retireHighWater = 0;
};

} // namespace GraphicsFramePlane
