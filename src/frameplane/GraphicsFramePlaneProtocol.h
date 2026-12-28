#pragma once

#include "GraphicsEngineFramePlaneExport.h"
#include "backend/GraphicsSharedBroker.h"

#include "frameplane/FramePlaneValues.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace GraphicsFramePlane {

inline constexpr std::uint32_t kProtocolMagic = 0x47454650u; // "GEFP"
/** Both ends need the same version; others are rejected at Hello. Version 10 carries explicit raster coverage metadata. */
inline constexpr std::uint32_t kProtocolVersion = 10u;
inline constexpr std::size_t kNonceBytes = 16u;
inline constexpr std::size_t kMaxBackingClasses = 256u;
/** Highest aggregate effective writer-slot target one producer epoch may reach across all of its classes. */
inline constexpr std::size_t kMaxWriterSlots = 4096u;
inline constexpr std::size_t kMaxRouteBytes = 4096u;

/**
 * The immutable capability set a session negotiates at its invitation and Hello: a bit set, never changed for the life
 * of the session. Write (Producer) receives writer grants and publishes; Read (Reader) receives offered frames.
 * ReadWrite holds both on one authenticated peer id, epoch and pinned process. Device peers stay Producer-only and
 * remote consumers stay Reader-only; a capability never decides how a given backing is mapped, the access right of the
 * Install that delivers it does.
 */
enum class GraphicsPeerRole : std::uint8_t
{
    Producer = 1,
    Reader = 2,
    ReadWrite = 3
};

[[nodiscard]] constexpr bool roleCanWrite(const GraphicsPeerRole role) noexcept
{
    return (static_cast<std::uint8_t>(role) & static_cast<std::uint8_t>(GraphicsPeerRole::Producer)) != 0U;
}

[[nodiscard]] constexpr bool roleCanRead(const GraphicsPeerRole role) noexcept
{
    return (static_cast<std::uint8_t>(role) & static_cast<std::uint8_t>(GraphicsPeerRole::Reader)) != 0U;
}

/** The access right one Install grants to one mapping of one backing; the OS descriptor and mapping carry exactly it. */
enum class GraphicsBackingAccess : std::uint32_t
{
    ReadOnly = 1,
    Writable = 2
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
    Reclaim = 12,
    ClassUpdate = 13,
    ClassDemand = 14,
    ClassRefused = 15,
    ClassDemandResult = 16,
    CreateBufferSet = 17,
    BufferSetCreated = 18,
    BufferSetGrant = 19,
    ReleaseBufferSet = 20,
    ClassRetire = 21,
    ClassRetired = 22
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
    /** Writable for a backing that a writer Grant names, ReadOnly for one that a Frame names. */
    GraphicsBackingAccess access = GraphicsBackingAccess::ReadOnly;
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
    /** Which installed mapping of the backing to drop; a backing mapped both ways is retired once per access right. */
    GraphicsBackingAccess access = GraphicsBackingAccess::Writable;
};

struct CreditRequestMessage
{
    std::uint64_t requestedBytes = 0;
    std::uint64_t alignment = 0;
};

struct FrameBodySlice
{
    const char* data = nullptr;
    std::size_t size = 0;
};

enum class DecodePayloadStatus : std::uint8_t
{
    Ok = 0,
    Malformed,
    RouteTooLarge,
    InvalidBatch
};

/**
 * What one entry of a Publish storage table names. The role decides how the host checks the entry before anything is
 * visible: a Writer is a granted, unpublished lease that the batch seals; a Reader is a live Reader lease of this session
 * (the entry names the lease the host offered, and only its offered extents may be referenced); a Published is a writer
 * lease this session already published, still held by it, that the batch references again without a second seal.
 */
enum class StorageRole : std::uint32_t
{
    Writer = 1,
    Reader = 2,
    Published = 3
};

[[nodiscard]] constexpr bool isValidStorageRole(const std::uint32_t code) noexcept
{
    return code >= static_cast<std::uint32_t>(StorageRole::Writer) && code <= static_cast<std::uint32_t>(StorageRole::Published);
}

/** One storage table entry of a Publish: a lease identity plus the role the sender claims for it. */
struct PublishStorageRef : GraphicsSubmittedLease
{
    StorageRole role = StorageRole::Writer;

    PublishStorageRef() noexcept = default;
    PublishStorageRef(const GraphicsSubmittedLease& lease, const StorageRole roleIn = StorageRole::Writer) noexcept
        : GraphicsSubmittedLease(lease)
        , role(roleIn)
    {
    }
};

struct PublishMessage
{
    std::vector<PublishStorageRef> leases;
    PlaneBytes routeBytes;
    std::vector<PlaneBytes> frameBodies;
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
    PlaneBytes routeBytes;
    std::vector<PlaneBytes> frameBodies;
};

struct ClassUpdateMessage
{
    std::vector<GraphicsBackingClass> classes;
};

/** One epoch-local sequenced demand for an exact shape. */
struct ClassDemandMessage
{
    std::uint64_t bytes = 0;
    std::uint64_t alignment = 0;
    std::uint64_t sequence = 0;
};

/** Terminal outcome of one class demand. */
enum class ClassDemandOutcome : std::uint8_t
{
    GrantScheduled = 1, Capacity, PlatformAllocation, MetadataLimit, Unsupported, Closed
};

/** Returns a stable name for a demand outcome. */
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT const char* classDemandOutcomeName(ClassDemandOutcome outcome) noexcept;

/** Result for the exact shape and sequence supplied by the peer. */
struct ClassDemandResultMessage
{
    std::uint64_t bytes = 0;
    std::uint64_t alignment = 0;
    std::uint64_t sequence = 0;
    ClassDemandOutcome outcome = ClassDemandOutcome::Capacity;
};

struct ClassRefusedMessage
{
    std::uint64_t bytes = 0;
    std::uint64_t alignment = 0;
    std::string reason;
};

/** Host to producer: ask the peer to forget one exact inactive class unless it still has local admission state. */
struct ClassRetireMessage
{
    std::uint64_t bytes = 0;
    std::uint64_t alignment = 0;
    std::uint64_t revision = 0;
};

/** Producer to host: the class was forgotten, or kept because it still has local state. */
struct ClassRetiredMessage
{
    std::uint64_t bytes = 0;
    std::uint64_t alignment = 0;
    std::uint64_t revision = 0;
    bool forgotten = false;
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

struct CreateBufferSetMessage
{
    std::uint64_t requestId = 0;
    std::uint64_t bytes = 0;
    std::uint64_t alignment = 0;
    std::uint32_t bufferCount = 0;
};

struct BufferSetCreatedMessage
{
    std::uint64_t requestId = 0;
    GraphicsBufferSetId setId = 0;
    /** GraphicsFrameError value (0 on success). */
    std::uint32_t error = 0;
    std::string reason;
};

struct BufferSetGrantMessage
{
    GraphicsBufferSetId setId = 0;
    std::uint32_t slotIndex = 0;
    GraphicsAllocationId allocationId = 0;
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
    std::uint64_t mappedBytes = 0;
    std::uint64_t payloadOffset = 0;
    std::uint64_t payloadCapacity = 0;
    std::uint64_t alignment = 0;
};

struct ReleaseBufferSetMessage
{
    GraphicsBufferSetId setId = 0;
};

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool generateNonce128(
    std::array<std::uint8_t, kNonceBytes>& out,
    PlaneText* error = nullptr);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool constantTimeEqual16(
    const std::array<std::uint8_t, kNonceBytes>& a,
    const std::array<std::uint8_t, kNonceBytes>& b) noexcept;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneText encodeInvitationToken(
    const PlaneText& endpoint,
    const std::array<std::uint8_t, kNonceBytes>& nonce);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeInvitationToken(
    const PlaneText& token,
    PlaneText* endpointOut,
    std::array<std::uint8_t, kNonceBytes>* nonceOut,
    PlaneText* error = nullptr);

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
    PlaneBytesView payload,
    MessageType* typeOut) noexcept;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool peekMessageType(
    PlaneBytesView payload,
    MessageType* typeOut) noexcept;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeHello(const HelloMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeHello(PlaneBytesView payload, HelloMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeWelcome(const WelcomeMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeWelcome(PlaneBytesView payload, WelcomeMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeReject(const RejectMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeReject(PlaneBytesView payload, RejectMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeInstall(const InstallMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeInstall(PlaneBytesView payload, InstallMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeGrant(const GrantMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeGrant(PlaneBytesView payload, GrantMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeRetire(const RetireMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeRetire(PlaneBytesView payload, RetireMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeCreditRequest(const CreditRequestMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeCreditRequest(PlaneBytesView payload, CreditRequestMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodePublish(const PublishMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodePublish(PlaneBytesView payload, PublishMessage* out);

/**
 * Writes the Publish v3 header, lease table, route bytes, and frame count into @p out
 * (preserving @p out's capacity), then appends each frame body between beginPublishFrame() and
 * finishPublishFrame().
 */
GRAPHICSENGINEFRAMEPLANE_EXPORT void beginPublishMessage(
    std::vector<std::uint8_t>& out,
    const GraphicsSubmittedLease* leases,
    std::size_t leaseCount,
    const std::uint8_t* routeBytes,
    std::size_t routeSize,
    std::size_t frameCount);

/** As above for a role-tagged storage table (a transaction that holds reader or already published references). */
GRAPHICSENGINEFRAMEPLANE_EXPORT void beginPublishMessage(
    std::vector<std::uint8_t>& out,
    const PublishStorageRef* refs,
    std::size_t refCount,
    const std::uint8_t* routeBytes,
    std::size_t routeSize,
    std::size_t frameCount);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT std::size_t beginPublishFrame(std::vector<std::uint8_t>& out);

GRAPHICSENGINEFRAMEPLANE_EXPORT void finishPublishFrame(
    std::vector<std::uint8_t>& out,
    std::size_t sizeOffset,
    std::size_t bodyBytes) noexcept;

/**
 * Decodes a Publish v3 message into @p leasesOut and @p framesOut (reusing capacity) and returns
 * non-owning views of route bytes and each frame record inside [@p data, @p data + @p size).
 */
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT DecodePayloadStatus decodePublishView(
    const char* data,
    std::size_t size,
    std::vector<PublishStorageRef>& leasesOut,
    const std::uint8_t** routeDataOut,
    std::size_t* routeSizeOut,
    std::vector<FrameBodySlice>& framesOut) noexcept;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeFrame(const FrameMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeFrame(PlaneBytesView payload, FrameMessage* out);

/** Encodes a Frame v3 message reusing @p out's capacity, copying the pre-encoded route+batch tail from Publish. */
GRAPHICSENGINEFRAMEPLANE_EXPORT void encodeFrameFromTail(
    std::vector<std::uint8_t>& out,
    const FrameLeaseEntry* leases,
    std::size_t leaseCount,
    const std::uint8_t* routeData,
    std::size_t routeSize,
    std::size_t frameCount,
    const char* encodedFramesTail,
    std::size_t encodedFramesTailBytes);

/** Decodes a Frame v3 message into @p leasesOut and @p framesOut without allocating in steady state. */
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT DecodePayloadStatus decodeFrameView(
    const char* data,
    std::size_t size,
    std::vector<FrameLeaseEntry>& leasesOut,
    const std::uint8_t** routeDataOut,
    std::size_t* routeSizeOut,
    std::vector<FrameBodySlice>& framesOut) noexcept;

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeRelease(const ReleaseMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeRelease(PlaneBytesView payload, ReleaseMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeGoodbye(const GoodbyeMessage& msg = {});
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeGoodbye(PlaneBytesView payload, GoodbyeMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeReclaim(const ReclaimMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeReclaim(PlaneBytesView payload, ReclaimMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeClassUpdate(const ClassUpdateMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeClassUpdate(PlaneBytesView payload, ClassUpdateMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeClassDemand(const ClassDemandMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeClassDemand(PlaneBytesView payload, ClassDemandMessage* out);

/** Encode or decode a terminal demand result. */
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeClassDemandResult(const ClassDemandResultMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeClassDemandResult(PlaneBytesView payload, ClassDemandResultMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeClassRefused(const ClassRefusedMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeClassRefused(PlaneBytesView payload, ClassRefusedMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeClassRetire(const ClassRetireMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeClassRetire(PlaneBytesView payload, ClassRetireMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeClassRetired(const ClassRetiredMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeClassRetired(PlaneBytesView payload, ClassRetiredMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeCreateBufferSet(const CreateBufferSetMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeCreateBufferSet(PlaneBytesView payload, CreateBufferSetMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeBufferSetCreated(const BufferSetCreatedMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeBufferSetCreated(PlaneBytesView payload, BufferSetCreatedMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeBufferSetGrant(const BufferSetGrantMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeBufferSetGrant(PlaneBytesView payload, BufferSetGrantMessage* out);

[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT PlaneBytes encodeReleaseBufferSet(const ReleaseBufferSetMessage& msg);
[[nodiscard]] GRAPHICSENGINEFRAMEPLANE_EXPORT bool decodeReleaseBufferSet(PlaneBytesView payload, ReleaseBufferSetMessage* out);

} // namespace GraphicsFramePlane
