#pragma once

#include "GraphicsEngineFramePlaneExport.h"
#include "backend/GraphicsSharedBroker.h"

#include <QByteArray>
#include <QString>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace GraphicsFramePlane {

inline constexpr std::uint32_t kProtocolMagic = 0x47454650u; // "GEFP"
inline constexpr std::uint32_t kProtocolVersion = 2u;
inline constexpr std::size_t kNonceBytes = 16u;
inline constexpr std::size_t kMaxBackingClasses = 256u;

enum class GraphicsPeerRole : std::uint8_t
{
    Producer = 1,
    Reader = 2
};

enum class GraphicsPeerRejectReason : std::uint16_t
{
    None = 0,
    InvalidMessage = 1,
    VersionMismatch = 2,
    BadNonce = 3,
    RoleMismatch = 4,
    ProcessIdMismatch = 5,
    BrokerRejected = 6,
    Timeout = 7,
    ChannelError = 8,
    InvitationConsumed = 9,
    BadMagic = 10
};

inline constexpr GraphicsPeerRejectReason kLastRejectReason = GraphicsPeerRejectReason::BadMagic;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT const char* rejectReasonName(
    GraphicsPeerRejectReason reason) noexcept;

enum class MessageType : std::uint16_t
{
    Hello = 1,
    Welcome = 2,
    Reject = 3,
    Install = 4,
    Grant = 5,
    Retire = 6,
    CreditRequest = 7,
    Publish = 8,
    Release = 9,
    Goodbye = 10,
    Frame = 11,
    Reclaim = 12
};

struct HelloMessage
{
    std::uint32_t magic = kProtocolMagic;
    std::uint32_t protocolVersion = kProtocolVersion;
    GraphicsPeerRole role = GraphicsPeerRole::Producer;
    std::array<std::uint8_t, kNonceBytes> nonce{};
    std::uint64_t osProcessId = 0;
};

struct WelcomeMessage
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::uint64_t domainId = 0;
    std::vector<GraphicsBackingClass> classes;
};

struct RejectMessage
{
    GraphicsPeerRejectReason reason = GraphicsPeerRejectReason::None;
    std::string detail;
};

struct InstallMessage
{
    GraphicsAllocationId allocationId = 0;
    std::uint64_t mappedBytes = 0;
    std::uint64_t payloadOffset = 0;
    std::uint64_t payloadCapacity = 0;
    std::uint64_t alignment = 0;
};

struct GrantMessage
{
    GraphicsAllocationId allocationId = 0;
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
    std::uint64_t classBytes = 0;
    std::uint64_t alignment = 0;
    std::uint64_t mappedBytes = 0;
    std::uint64_t payloadOffset = 0;
};

struct RetireMessage
{
    GraphicsAllocationId allocationId = 0;
};

struct CreditRequestMessage
{
    std::uint64_t requestedBytes = 0;
    std::uint64_t alignment = 0;
};

struct PublishMessage
{
    std::vector<GraphicsSubmittedLease> leases;
    QByteArray frameBody;
};

struct FrameLeaseEntry
{
    GraphicsAllocationId allocationId = 0;
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
    std::uint64_t mappedBytes = 0;
    std::uint64_t payloadOffset = 0;
    std::uint64_t payloadCapacity = 0;
    std::uint64_t alignment = 0;
};

struct FrameMessage
{
    std::vector<FrameLeaseEntry> readerLeases;
    QByteArray frameBody;
};

struct ReleaseMessage
{
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
};

struct GoodbyeMessage
{
    std::uint64_t grantsReceived = 0;
};

struct ReclaimMessage
{
    std::uint64_t classBytes = 0;
    std::uint64_t alignment = 0;
    std::uint64_t count = 0;
};

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool generateNonce128(
    std::array<std::uint8_t, kNonceBytes>& out,
    QString* error = nullptr);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool constantTimeEqual16(
    const std::array<std::uint8_t, kNonceBytes>& a,
    const std::array<std::uint8_t, kNonceBytes>& b) noexcept;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QString encodeInvitationToken(
    const QString& endpoint,
    const std::array<std::uint8_t, kNonceBytes>& nonce);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeInvitationToken(
    const QString& token,
    QString* endpointOut,
    std::array<std::uint8_t, kNonceBytes>* nonceOut,
    QString* error = nullptr);

enum class MessageHeaderStatus : std::uint8_t
{
    Ok,
    /** Fewer bytes than a header. */
    Truncated,
    /** Reserved header flags are not zero. */
    BadFlags,
    /** The type code is not a known message. */
    UnknownType
};

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT MessageHeaderStatus peekMessageHeader(
    const QByteArray& payload,
    MessageType* typeOut) noexcept;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool peekMessageType(
    const QByteArray& payload,
    MessageType* typeOut) noexcept;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeHello(const HelloMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeHello(const QByteArray& payload, HelloMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeWelcome(const WelcomeMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeWelcome(const QByteArray& payload, WelcomeMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeReject(const RejectMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeReject(const QByteArray& payload, RejectMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeInstall(const InstallMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeInstall(const QByteArray& payload, InstallMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeGrant(const GrantMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeGrant(const QByteArray& payload, GrantMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeRetire(const RetireMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeRetire(const QByteArray& payload, RetireMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeCreditRequest(const CreditRequestMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeCreditRequest(const QByteArray& payload, CreditRequestMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodePublish(const PublishMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodePublish(const QByteArray& payload, PublishMessage* out);

/**
 * Writes the Publish header and lease table into @p out (preserving @p out's capacity) with a
 * placeholder body length to be patched by finishPublishMessage() after encoding the frame body.
 */
GRAPHICSENGINEFRAMEPLANE_EXPORT void beginPublishMessage(
    std::vector<std::uint8_t>& out,
    const GraphicsSubmittedLease* leases,
    std::size_t leaseCount);

GRAPHICSENGINEFRAMEPLANE_EXPORT void finishPublishMessage(
    std::vector<std::uint8_t>& out,
    std::size_t bodyBytes) noexcept;

/**
 * Decodes a Publish message into @p leasesOut (reusing capacity) and returns a non-owning view
 * of the FrameWire body inside [@p data, @p data + @p size).
 */
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodePublishView(
    const char* data,
    std::size_t size,
    std::vector<GraphicsSubmittedLease>& leasesOut,
    const char** bodyDataOut,
    std::size_t* bodySizeOut) noexcept;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeFrame(const FrameMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeFrame(const QByteArray& payload, FrameMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeRelease(const ReleaseMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeRelease(const QByteArray& payload, ReleaseMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeGoodbye(const GoodbyeMessage& msg = {});
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeGoodbye(const QByteArray& payload, GoodbyeMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT QByteArray encodeReclaim(const ReclaimMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeReclaim(const QByteArray& payload, ReclaimMessage* out);

} // namespace GraphicsFramePlane
