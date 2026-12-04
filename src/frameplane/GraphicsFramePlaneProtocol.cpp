#include "frameplane/GraphicsFramePlaneProtocol.h"
#include "frameplane/GraphicsFrameWire.h"

#include <cstring>
#include <type_traits>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <cerrno>
#include <cstdlib>
#if defined(Q_OS_LINUX)
#include <sys/random.h>
#endif
#endif

namespace GraphicsFramePlane {

namespace {

QByteArray toQByteArray(const std::vector<std::uint8_t>& buf)
{
    return QByteArray(reinterpret_cast<const char*>(buf.data()), static_cast<qsizetype>(buf.size()));
}

void writeHeader(GraphicsFrameWire::WireWriter& w, MessageType type)
{
    w.u16(static_cast<std::uint16_t>(type));
    w.u16(0U);
}

bool readHeader(GraphicsFrameWire::WireReader& r, MessageType expectedType) noexcept
{
    std::uint16_t typeCode = 0;
    std::uint16_t flags = 0;
    if (r.u16(typeCode) != GraphicsFrameWire::WireError::None) return false;
    if (r.u16(flags) != GraphicsFrameWire::WireError::None) return false;
    return flags == 0U && typeCode == static_cast<std::uint16_t>(expectedType);
}

bool isPowerOfTwo64(std::uint64_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

bool decodeBackingAccess(const std::uint32_t code, GraphicsBackingAccess* const out) noexcept
{
    if (code != static_cast<std::uint32_t>(GraphicsBackingAccess::ReadOnly)
        && code != static_cast<std::uint32_t>(GraphicsBackingAccess::Writable)) {
        return false;
    }
    *out = static_cast<GraphicsBackingAccess>(code);
    return true;
}

} // namespace

const char* rejectReasonName(const GraphicsPeerRejectReason reason) noexcept
{
    switch (reason) {
    case GraphicsPeerRejectReason::None: return "None";
    case GraphicsPeerRejectReason::InvalidMessage: return "InvalidMessage";
    case GraphicsPeerRejectReason::VersionMismatch: return "VersionMismatch";
    case GraphicsPeerRejectReason::BadNonce: return "BadNonce";
    case GraphicsPeerRejectReason::RoleMismatch: return "RoleMismatch";
    case GraphicsPeerRejectReason::ProcessIdMismatch: return "ProcessIdMismatch";
    case GraphicsPeerRejectReason::BrokerRejected: return "BrokerRejected";
    case GraphicsPeerRejectReason::Timeout: return "Timeout";
    case GraphicsPeerRejectReason::ChannelError: return "ChannelError";
    case GraphicsPeerRejectReason::InvitationConsumed: return "InvitationConsumed";
    case GraphicsPeerRejectReason::BadMagic: return "BadMagic";
    }
    return "Unknown";
}

bool generateNonce128(std::array<std::uint8_t, kNonceBytes>& out, QString* error)
{
#ifdef Q_OS_WIN
    const NTSTATUS st = BCryptGenRandom(
        nullptr,
        out.data(),
        static_cast<ULONG>(out.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (st != 0) {
        if (error) *error = QStringLiteral("BCryptGenRandom failed (0x%1).").arg(quint32(st), 8, 16, QLatin1Char('0'));
        return false;
    }
    return true;
#elif defined(Q_OS_LINUX)
    std::size_t filled = 0;
    while (filled < out.size()) {
        const ssize_t n = ::getrandom(out.data() + filled, out.size() - filled, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (error) *error = QStringLiteral("getrandom failed: %1.").arg(QString::fromLocal8Bit(std::strerror(errno)));
            return false;
        }
        if (n == 0) {
            if (error) *error = QStringLiteral("getrandom returned zero bytes.");
            return false;
        }
        filled += static_cast<std::size_t>(n);
    }
    return true;
#elif defined(Q_OS_MACOS)
    ::arc4random_buf(out.data(), out.size());
    return true;
#else
    if (error) *error = QStringLiteral("CSPRNG unsupported on this platform.");
    return false;
#endif
}

bool constantTimeEqual16(
    const std::array<std::uint8_t, kNonceBytes>& a,
    const std::array<std::uint8_t, kNonceBytes>& b) noexcept
{
    volatile std::uint8_t diff = 0;
    for (std::size_t i = 0; i < kNonceBytes; ++i) {
        diff = static_cast<std::uint8_t>(diff | (a[i] ^ b[i]));
    }
    return diff == 0U;
}

QString encodeInvitationToken(
    const QString& endpoint,
    const std::array<std::uint8_t, kNonceBytes>& nonce)
{
    const QByteArray hex = QByteArray(reinterpret_cast<const char*>(nonce.data()), int(nonce.size())).toHex();
    return QStringLiteral("gefp1:%1:%2").arg(QString::fromLatin1(hex), endpoint);
}

bool decodeInvitationToken(
    const QString& token,
    QString* endpointOut,
    std::array<std::uint8_t, kNonceBytes>* nonceOut,
    QString* error)
{
    if (!endpointOut || !nonceOut) {
        if (error) *error = QStringLiteral("Invalid decode token output target.");
        return false;
    }
    const QString prefix = QStringLiteral("gefp1:");
    if (!token.startsWith(prefix)) {
        if (error) *error = QStringLiteral("Invalid invitation token prefix.");
        return false;
    }
    const qsizetype hexStart = prefix.size();
    const qsizetype hexLen = qsizetype(kNonceBytes * 2U);
    if (token.size() <= hexStart + hexLen + 1 || token.at(hexStart + hexLen) != QLatin1Char(':')) {
        if (error) *error = QStringLiteral("Malformed invitation token format.");
        return false;
    }
    const QString hexPart = token.mid(hexStart, hexLen);
    for (const QChar ch : hexPart) {
        const ushort u = ch.unicode();
        const bool isHex = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F');
        if (!isHex) {
            if (error) *error = QStringLiteral("Invalid nonce hex in invitation token.");
            return false;
        }
    }
    const QByteArray rawNonce = QByteArray::fromHex(hexPart.toLatin1());
    if (rawNonce.size() != qsizetype(kNonceBytes)) {
        if (error) *error = QStringLiteral("Decoded nonce length mismatch.");
        return false;
    }
    const QString endpoint = token.mid(hexStart + hexLen + 1);
    if (endpoint.isEmpty()) {
        if (error) *error = QStringLiteral("Invitation token endpoint is empty.");
        return false;
    }
    std::memcpy(nonceOut->data(), rawNonce.constData(), kNonceBytes);
    *endpointOut = endpoint;
    return true;
}

MessageHeaderStatus peekMessageHeader(const QByteArray& payload, MessageType* typeOut) noexcept
{
    if (!typeOut || payload.size() < 4) return MessageHeaderStatus::Truncated;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    std::uint16_t typeCode = 0;
    std::uint16_t flags = 0;
    if (r.u16(typeCode) != GraphicsFrameWire::WireError::None) return MessageHeaderStatus::Truncated;
    if (r.u16(flags) != GraphicsFrameWire::WireError::None) return MessageHeaderStatus::Truncated;
    if (flags != 0U) return MessageHeaderStatus::BadFlags;
    if (typeCode < static_cast<std::uint16_t>(MessageType::Hello)
        || typeCode > static_cast<std::uint16_t>(MessageType::ClassDemandResult)) {
        return MessageHeaderStatus::UnknownType;
    }
    *typeOut = static_cast<MessageType>(typeCode);
    return MessageHeaderStatus::Ok;
}

bool peekMessageType(const QByteArray& payload, MessageType* typeOut) noexcept
{
    return peekMessageHeader(payload, typeOut) == MessageHeaderStatus::Ok;
}

QByteArray encodeHello(const HelloMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(40U);
    writeHeader(w, MessageType::Hello);
    w.u32(msg.magic);
    w.u32(msg.protocolVersion);
    w.u8(static_cast<std::uint8_t>(msg.role));
    w.u8(0U);
    w.u8(0U);
    w.u8(0U);
    w.bytes(msg.nonce.data(), msg.nonce.size());
    w.u64(msg.osProcessId);
    return toQByteArray(buf);
}

bool decodeHello(const QByteArray& payload, HelloMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::Hello)) return false;
    std::uint8_t roleByte = 0, r0 = 0, r1 = 0, r2 = 0;
    if (r.u32(out->magic) != GraphicsFrameWire::WireError::None) return false;
    if (r.u32(out->protocolVersion) != GraphicsFrameWire::WireError::None) return false;
    if (r.u8(roleByte) != GraphicsFrameWire::WireError::None) return false;
    if (r.u8(r0) != GraphicsFrameWire::WireError::None) return false;
    if (r.u8(r1) != GraphicsFrameWire::WireError::None) return false;
    if (r.u8(r2) != GraphicsFrameWire::WireError::None) return false;
    if (r.bytes(out->nonce.data(), out->nonce.size()) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->osProcessId) != GraphicsFrameWire::WireError::None) return false;
    if (r.remaining() != 0U || r0 != 0U || r1 != 0U || r2 != 0U) return false;
    if (roleByte != static_cast<std::uint8_t>(GraphicsPeerRole::Producer)
        && roleByte != static_cast<std::uint8_t>(GraphicsPeerRole::Reader)
        && roleByte != static_cast<std::uint8_t>(GraphicsPeerRole::ReadWrite)) {
        return false;
    }
    out->role = static_cast<GraphicsPeerRole>(roleByte);
    return true;
}

QByteArray encodeWelcome(const WelcomeMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(32U + msg.classes.size() * 24U);
    writeHeader(w, MessageType::Welcome);
    w.u64(msg.peerId);
    w.u64(msg.epoch);
    w.u64(msg.domainId);
    w.u32(static_cast<std::uint32_t>(msg.classes.size()));
    for (const auto& cls : msg.classes) {
        w.u64(static_cast<std::uint64_t>(cls.bytes));
        w.u64(static_cast<std::uint64_t>(cls.alignment));
        w.u64(static_cast<std::uint64_t>(cls.slotCount));
    }
    return toQByteArray(buf);
}

bool decodeWelcome(const QByteArray& payload, WelcomeMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::Welcome)) return false;
    std::uint32_t count = 0;
    if (r.u64(out->peerId) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->epoch) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->domainId) != GraphicsFrameWire::WireError::None) return false;
    if (r.u32(count) != GraphicsFrameWire::WireError::None) return false;
    if (r.checkCount(count, 24U, kMaxBackingClasses) != GraphicsFrameWire::WireError::None) return false;
    if (r.remaining() != static_cast<std::size_t>(count) * 24U) return false;
    if (out->peerId == 0U || out->epoch == 0U) return false;
    out->classes.clear();
    out->classes.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint64_t b = 0, a = 0, s = 0;
        if (r.u64(b) != GraphicsFrameWire::WireError::None) return false;
        if (r.u64(a) != GraphicsFrameWire::WireError::None) return false;
        if (r.u64(s) != GraphicsFrameWire::WireError::None) return false;
        if (b == 0U || !isPowerOfTwo64(a) || s == 0U
            || b > (std::numeric_limits<std::size_t>::max)()
            || a > (std::numeric_limits<std::size_t>::max)()
            || s > (std::numeric_limits<std::size_t>::max)()) {
            return false;
        }
        out->classes.push_back(GraphicsBackingClass{
            static_cast<std::size_t>(b),
            static_cast<std::size_t>(a),
            static_cast<std::size_t>(s)});
    }
    return r.remaining() == 0U;
}

QByteArray encodeReject(const RejectMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(16U + msg.detail.size());
    writeHeader(w, MessageType::Reject);
    w.u16(static_cast<std::uint16_t>(msg.reason));
    w.u16(0U);
    if (w.string(msg.detail) != GraphicsFrameWire::WireError::None) {
        std::vector<std::uint8_t> fallback;
        GraphicsFrameWire::WireWriter wf(fallback);
        writeHeader(wf, MessageType::Reject);
        wf.u16(static_cast<std::uint16_t>(msg.reason));
        wf.u16(0U);
        (void)wf.string(rejectReasonName(msg.reason));
        return toQByteArray(fallback);
    }
    return toQByteArray(buf);
}

bool decodeReject(const QByteArray& payload, RejectMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::Reject)) return false;
    std::uint16_t reasonCode = 0;
    std::uint16_t reserved = 0;
    if (r.u16(reasonCode) != GraphicsFrameWire::WireError::None) return false;
    if (r.u16(reserved) != GraphicsFrameWire::WireError::None) return false;
    if (r.string(out->detail) != GraphicsFrameWire::WireError::None) return false;
    if (r.remaining() != 0U || reserved != 0U) return false;
    if (reasonCode < static_cast<std::uint16_t>(GraphicsPeerRejectReason::InvalidMessage)
        || reasonCode > static_cast<std::uint16_t>(kLastRejectReason)) {
        return false;
    }
    out->reason = static_cast<GraphicsPeerRejectReason>(reasonCode);
    return true;
}

QByteArray encodeInstall(const InstallMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(48U);
    writeHeader(w, MessageType::Install);
    w.u64(msg.allocationId);
    w.u64(msg.mappedBytes);
    w.u64(msg.payloadOffset);
    w.u64(msg.payloadCapacity);
    w.u64(msg.alignment);
    w.u32(static_cast<std::uint32_t>(msg.access));
    return toQByteArray(buf);
}

bool decodeInstall(const QByteArray& payload, InstallMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::Install)) return false;
    if (r.u64(out->allocationId) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->mappedBytes) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->payloadOffset) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->payloadCapacity) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->alignment) != GraphicsFrameWire::WireError::None) return false;
    std::uint32_t accessCode = 0;
    if (r.u32(accessCode) != GraphicsFrameWire::WireError::None) return false;
    if (!decodeBackingAccess(accessCode, &out->access)) return false;
    if (r.remaining() != 0U) return false;
    if (out->allocationId == 0U || out->mappedBytes == 0U || out->payloadCapacity == 0U
        || !isPowerOfTwo64(out->alignment)
        || out->payloadOffset > out->mappedBytes
        || out->payloadCapacity > out->mappedBytes - out->payloadOffset) {
        return false;
    }
    return true;
}

QByteArray encodeGrant(const GrantMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(60U);
    writeHeader(w, MessageType::Grant);
    w.u64(msg.allocationId);
    w.u64(msg.leaseId);
    w.u32(msg.generation);
    w.u32(0U);
    w.u64(msg.classBytes);
    w.u64(msg.alignment);
    w.u64(msg.mappedBytes);
    w.u64(msg.payloadOffset);
    return toQByteArray(buf);
}

bool decodeGrant(const QByteArray& payload, GrantMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::Grant)) return false;
    std::uint32_t reserved = 0;
    if (r.u64(out->allocationId) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->leaseId) != GraphicsFrameWire::WireError::None) return false;
    if (r.u32(out->generation) != GraphicsFrameWire::WireError::None) return false;
    if (r.u32(reserved) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->classBytes) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->alignment) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->mappedBytes) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->payloadOffset) != GraphicsFrameWire::WireError::None) return false;
    if (r.remaining() != 0U || reserved != 0U) return false;
    if (out->allocationId == 0U || out->leaseId == 0U || out->generation == 0U
        || out->classBytes == 0U || !isPowerOfTwo64(out->alignment)
        || out->mappedBytes == 0U || out->payloadOffset > out->mappedBytes
        || out->classBytes > out->mappedBytes - out->payloadOffset) {
        return false;
    }
    return true;
}

QByteArray encodeRetire(const RetireMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(16U);
    writeHeader(w, MessageType::Retire);
    w.u64(msg.allocationId);
    w.u32(static_cast<std::uint32_t>(msg.access));
    return toQByteArray(buf);
}

bool decodeRetire(const QByteArray& payload, RetireMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::Retire)) return false;
    if (r.u64(out->allocationId) != GraphicsFrameWire::WireError::None) return false;
    std::uint32_t accessCode = 0;
    if (r.u32(accessCode) != GraphicsFrameWire::WireError::None) return false;
    if (!decodeBackingAccess(accessCode, &out->access)) return false;
    return r.remaining() == 0U && out->allocationId != 0U;
}

QByteArray encodeCreditRequest(const CreditRequestMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(20U);
    writeHeader(w, MessageType::CreditRequest);
    w.u64(msg.requestedBytes);
    w.u64(msg.alignment);
    return toQByteArray(buf);
}

bool decodeCreditRequest(const QByteArray& payload, CreditRequestMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::CreditRequest)) return false;
    if (r.u64(out->requestedBytes) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->alignment) != GraphicsFrameWire::WireError::None) return false;
    if (r.remaining() != 0U || out->requestedBytes == 0U || !isPowerOfTwo64(out->alignment)) return false;
    return true;
}

namespace {

template <typename Ref>
void writePublishHeader(
    std::vector<std::uint8_t>& out,
    const Ref* const refs,
    const std::size_t refCount,
    const std::uint8_t* const routeBytes,
    const std::size_t routeSize,
    const std::size_t frameCount)
{
    out.clear();
    GraphicsFrameWire::WireWriter w(out);
    const std::size_t headerBytes = 16U + refCount * 24U + routeSize;
    if (out.capacity() < headerBytes) {
        w.reserve(headerBytes);
    }
    writeHeader(w, MessageType::Publish);
    w.u32(static_cast<std::uint32_t>(refCount));
    w.u32(static_cast<std::uint32_t>(routeSize));
    w.u32(static_cast<std::uint32_t>(frameCount));
    for (std::size_t i = 0; i < refCount; ++i) {
        const auto& ref = refs[i];
        w.u64(ref.allocationId);
        w.u64(ref.leaseId);
        w.u32(ref.generation);
        if constexpr (std::is_same_v<Ref, PublishStorageRef>) {
            w.u32(static_cast<std::uint32_t>(ref.role));
        } else {
            w.u32(static_cast<std::uint32_t>(StorageRole::Writer));
        }
    }
    if (routeSize > 0U && routeBytes != nullptr) {
        w.bytes(routeBytes, routeSize);
    }
}

} // namespace

void beginPublishMessage(
    std::vector<std::uint8_t>& out,
    const GraphicsSubmittedLease* const leases,
    const std::size_t leaseCount,
    const std::uint8_t* const routeBytes,
    const std::size_t routeSize,
    const std::size_t frameCount)
{
    writePublishHeader(out, leases, leaseCount, routeBytes, routeSize, frameCount);
}

void beginPublishMessage(
    std::vector<std::uint8_t>& out,
    const PublishStorageRef* const refs,
    const std::size_t refCount,
    const std::uint8_t* const routeBytes,
    const std::size_t routeSize,
    const std::size_t frameCount)
{
    writePublishHeader(out, refs, refCount, routeBytes, routeSize, frameCount);
}

std::size_t beginPublishFrame(std::vector<std::uint8_t>& out)
{
    const std::size_t offset = out.size();
    GraphicsFrameWire::WireWriter w(out);
    w.u32(0U);
    return offset;
}

void finishPublishFrame(
    std::vector<std::uint8_t>& out,
    const std::size_t sizeOffset,
    const std::size_t bodyBytes) noexcept
{
    if (sizeOffset + 4U > out.size()) return;
    const auto v = static_cast<std::uint32_t>(bodyBytes);
    out[sizeOffset + 0U] = static_cast<std::uint8_t>(v & 0xFFU);
    out[sizeOffset + 1U] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    out[sizeOffset + 2U] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    out[sizeOffset + 3U] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
}

DecodePayloadStatus decodePublishView(
    const char* const data,
    const std::size_t size,
    std::vector<PublishStorageRef>& leasesOut,
    const std::uint8_t** const routeDataOut,
    std::size_t* const routeSizeOut,
    std::vector<FrameBodySlice>& framesOut) noexcept
{
    if (!data || !routeDataOut || !routeSizeOut) return DecodePayloadStatus::Malformed;
    GraphicsFrameWire::WireReader r(data, size);
    if (!readHeader(r, MessageType::Publish)) return DecodePayloadStatus::Malformed;
    std::uint32_t leaseCount = 0;
    std::uint32_t routeSize = 0;
    std::uint32_t frameCount = 0;
    if (r.u32(leaseCount) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
    if (r.u32(routeSize) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
    if (r.u32(frameCount) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
    if (routeSize > kMaxRouteBytes) return DecodePayloadStatus::RouteTooLarge;
    if (frameCount == 0U || frameCount > GraphicsFrameWire::kMaxFrames) return DecodePayloadStatus::InvalidBatch;
    if (leaseCount == 0U) return DecodePayloadStatus::Malformed;
    if (r.checkCount(leaseCount, 24U, GraphicsFrameWire::kMaxStorageRefs) != GraphicsFrameWire::WireError::None) {
        return DecodePayloadStatus::Malformed;
    }
    leasesOut.clear();
    if (leasesOut.capacity() < leaseCount) {
        try {
            leasesOut.reserve(leaseCount);
        } catch (...) {
            return DecodePayloadStatus::Malformed;
        }
    }
    for (std::uint32_t i = 0; i < leaseCount; ++i) {
        PublishStorageRef lease;
        std::uint32_t roleCode = 0;
        if (r.u64(lease.allocationId) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u64(lease.leaseId) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u32(lease.generation) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u32(roleCode) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (!isValidStorageRole(roleCode) || lease.allocationId == 0U || lease.leaseId == 0U || lease.generation == 0U) {
            return DecodePayloadStatus::Malformed;
        }
        lease.role = static_cast<StorageRole>(roleCode);
        leasesOut.push_back(lease);
    }

    const std::size_t routeOffset = size - r.remaining();
    GraphicsFrameWire::WireReader routeSub(nullptr, 0U);
    if (r.subreader(routeSize, routeSub) != GraphicsFrameWire::WireError::None) {
        return DecodePayloadStatus::Malformed;
    }
    *routeDataOut = (routeSize == 0U) ? nullptr : reinterpret_cast<const std::uint8_t*>(data + routeOffset);
    *routeSizeOut = routeSize;

    framesOut.clear();
    if (framesOut.capacity() < frameCount) {
        try {
            framesOut.reserve(frameCount);
        } catch (...) {
            return DecodePayloadStatus::Malformed;
        }
    }
    for (std::uint32_t i = 0; i < frameCount; ++i) {
        std::uint32_t bodyBytes = 0;
        if (r.u32(bodyBytes) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (bodyBytes == 0U) return DecodePayloadStatus::InvalidBatch;
        const std::size_t bodyOffset = size - r.remaining();
        GraphicsFrameWire::WireReader bodySub(nullptr, 0U);
        if (r.subreader(bodyBytes, bodySub) != GraphicsFrameWire::WireError::None) {
            return DecodePayloadStatus::Malformed;
        }
        framesOut.push_back(FrameBodySlice{data + bodyOffset, bodyBytes});
    }
    if (r.remaining() != 0U) return DecodePayloadStatus::Malformed;
    return DecodePayloadStatus::Ok;
}

QByteArray encodePublish(const PublishMessage& msg)
{
    if (msg.leases.empty() || msg.frameBodies.empty()
        || msg.frameBodies.size() > GraphicsFrameWire::kMaxFrames
        || static_cast<std::size_t>(msg.routeBytes.size()) > kMaxRouteBytes) {
        return {};
    }
    std::size_t totalBodies = 0U;
    for (const auto& body : msg.frameBodies) {
        if (body.isEmpty()) return {};
        totalBodies += 4U + static_cast<std::size_t>(body.size());
    }
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(16U + msg.leases.size() * 24U + static_cast<std::size_t>(msg.routeBytes.size()) + totalBodies);
    beginPublishMessage(
        buf,
        msg.leases.data(),
        msg.leases.size(),
        reinterpret_cast<const std::uint8_t*>(msg.routeBytes.constData()),
        static_cast<std::size_t>(msg.routeBytes.size()),
        msg.frameBodies.size());
    for (const auto& body : msg.frameBodies) {
        const std::size_t sizeOffset = beginPublishFrame(buf);
        w.bytes(body.constData(), static_cast<std::size_t>(body.size()));
        finishPublishFrame(buf, sizeOffset, static_cast<std::size_t>(body.size()));
    }
    return toQByteArray(buf);
}

bool decodePublish(const QByteArray& payload, PublishMessage* out)
{
    if (!out) return false;
    const std::uint8_t* routeData = nullptr;
    std::size_t routeSize = 0U;
    std::vector<FrameBodySlice> frames;
    if (decodePublishView(
            payload.constData(), static_cast<std::size_t>(payload.size()),
            out->leases, &routeData, &routeSize, frames) != DecodePayloadStatus::Ok) {
        return false;
    }
    out->routeBytes = (routeSize == 0U)
        ? QByteArray()
        : QByteArray(reinterpret_cast<const char*>(routeData), static_cast<qsizetype>(routeSize));
    out->frameBodies.clear();
    out->frameBodies.reserve(frames.size());
    for (const FrameBodySlice& s : frames) {
        out->frameBodies.emplace_back(s.data, static_cast<qsizetype>(s.size));
    }
    return true;
}

void encodeFrameFromTail(
    std::vector<std::uint8_t>& out,
    const FrameLeaseEntry* const leases,
    const std::size_t leaseCount,
    const std::uint8_t* const routeData,
    const std::size_t routeSize,
    const std::size_t frameCount,
    const char* const encodedFramesTail,
    const std::size_t encodedFramesTailBytes)
{
    out.clear();
    GraphicsFrameWire::WireWriter w(out);
    const std::size_t needed = 16U + leaseCount * 56U + routeSize + encodedFramesTailBytes;
    if (out.capacity() < needed) {
        w.reserve(needed);
    }
    writeHeader(w, MessageType::Frame);
    w.u32(static_cast<std::uint32_t>(leaseCount));
    w.u32(static_cast<std::uint32_t>(routeSize));
    w.u32(static_cast<std::uint32_t>(frameCount));
    for (std::size_t i = 0; i < leaseCount; ++i) {
        const auto& entry = leases[i];
        w.u64(entry.allocationId);
        w.u64(entry.leaseId);
        w.u32(entry.generation);
        w.u32(0U);
        w.u64(entry.mappedBytes);
        w.u64(entry.payloadOffset);
        w.u64(entry.payloadCapacity);
        w.u64(entry.alignment);
    }
    if (routeSize > 0U && routeData != nullptr) {
        w.bytes(routeData, routeSize);
    }
    if (encodedFramesTailBytes > 0U && encodedFramesTail != nullptr) {
        w.bytes(encodedFramesTail, encodedFramesTailBytes);
    }
}

DecodePayloadStatus decodeFrameView(
    const char* const data,
    const std::size_t size,
    std::vector<FrameLeaseEntry>& leasesOut,
    const std::uint8_t** const routeDataOut,
    std::size_t* const routeSizeOut,
    std::vector<FrameBodySlice>& framesOut) noexcept
{
    if (!data || !routeDataOut || !routeSizeOut) return DecodePayloadStatus::Malformed;
    GraphicsFrameWire::WireReader r(data, size);
    if (!readHeader(r, MessageType::Frame)) return DecodePayloadStatus::Malformed;
    std::uint32_t leaseCount = 0;
    std::uint32_t routeSize = 0;
    std::uint32_t frameCount = 0;
    if (r.u32(leaseCount) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
    if (r.u32(routeSize) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
    if (r.u32(frameCount) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
    if (routeSize > kMaxRouteBytes) return DecodePayloadStatus::RouteTooLarge;
    if (frameCount == 0U || frameCount > GraphicsFrameWire::kMaxFrames) return DecodePayloadStatus::InvalidBatch;
    if (leaseCount == 0U) return DecodePayloadStatus::Malformed;
    if (r.checkCount(leaseCount, 56U, GraphicsFrameWire::kMaxStorageRefs) != GraphicsFrameWire::WireError::None) {
        return DecodePayloadStatus::Malformed;
    }
    leasesOut.clear();
    if (leasesOut.capacity() < leaseCount) {
        try {
            leasesOut.reserve(leaseCount);
        } catch (...) {
            return DecodePayloadStatus::Malformed;
        }
    }
    for (std::uint32_t i = 0; i < leaseCount; ++i) {
        FrameLeaseEntry entry;
        std::uint32_t reserved = 0;
        if (r.u64(entry.allocationId) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u64(entry.leaseId) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u32(entry.generation) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u32(reserved) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u64(entry.mappedBytes) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u64(entry.payloadOffset) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u64(entry.payloadCapacity) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (r.u64(entry.alignment) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (reserved != 0U || entry.allocationId == 0U || entry.leaseId == 0U || entry.generation == 0U
            || entry.mappedBytes == 0U || entry.payloadCapacity == 0U || !isPowerOfTwo64(entry.alignment)
            || entry.payloadOffset > entry.mappedBytes
            || entry.payloadCapacity > entry.mappedBytes - entry.payloadOffset) {
            return DecodePayloadStatus::Malformed;
        }
        leasesOut.push_back(entry);
    }

    const std::size_t routeOffset = size - r.remaining();
    GraphicsFrameWire::WireReader routeSub(nullptr, 0U);
    if (r.subreader(routeSize, routeSub) != GraphicsFrameWire::WireError::None) {
        return DecodePayloadStatus::Malformed;
    }
    *routeDataOut = (routeSize == 0U) ? nullptr : reinterpret_cast<const std::uint8_t*>(data + routeOffset);
    *routeSizeOut = routeSize;

    framesOut.clear();
    if (framesOut.capacity() < frameCount) {
        try {
            framesOut.reserve(frameCount);
        } catch (...) {
            return DecodePayloadStatus::Malformed;
        }
    }
    for (std::uint32_t i = 0; i < frameCount; ++i) {
        std::uint32_t bodyBytes = 0;
        if (r.u32(bodyBytes) != GraphicsFrameWire::WireError::None) return DecodePayloadStatus::Malformed;
        if (bodyBytes == 0U) return DecodePayloadStatus::InvalidBatch;
        const std::size_t bodyOffset = size - r.remaining();
        GraphicsFrameWire::WireReader bodySub(nullptr, 0U);
        if (r.subreader(bodyBytes, bodySub) != GraphicsFrameWire::WireError::None) {
            return DecodePayloadStatus::Malformed;
        }
        framesOut.push_back(FrameBodySlice{data + bodyOffset, bodyBytes});
    }
    if (r.remaining() != 0U) return DecodePayloadStatus::Malformed;
    return DecodePayloadStatus::Ok;
}

QByteArray encodeFrame(const FrameMessage& msg)
{
    if (msg.readerLeases.empty() || msg.frameBodies.empty()
        || msg.frameBodies.size() > GraphicsFrameWire::kMaxFrames
        || static_cast<std::size_t>(msg.routeBytes.size()) > kMaxRouteBytes) {
        return {};
    }
    std::size_t totalBodies = 0U;
    for (const auto& body : msg.frameBodies) {
        if (body.isEmpty()) return {};
        totalBodies += 4U + static_cast<std::size_t>(body.size());
    }
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(16U + msg.readerLeases.size() * 56U + static_cast<std::size_t>(msg.routeBytes.size()) + totalBodies);
    writeHeader(w, MessageType::Frame);
    w.u32(static_cast<std::uint32_t>(msg.readerLeases.size()));
    w.u32(static_cast<std::uint32_t>(msg.routeBytes.size()));
    w.u32(static_cast<std::uint32_t>(msg.frameBodies.size()));
    for (const auto& entry : msg.readerLeases) {
        w.u64(entry.allocationId);
        w.u64(entry.leaseId);
        w.u32(entry.generation);
        w.u32(0U);
        w.u64(entry.mappedBytes);
        w.u64(entry.payloadOffset);
        w.u64(entry.payloadCapacity);
        w.u64(entry.alignment);
    }
    if (!msg.routeBytes.isEmpty()) {
        w.bytes(msg.routeBytes.constData(), static_cast<std::size_t>(msg.routeBytes.size()));
    }
    for (const auto& body : msg.frameBodies) {
        w.u32(static_cast<std::uint32_t>(body.size()));
        w.bytes(body.constData(), static_cast<std::size_t>(body.size()));
    }
    return toQByteArray(buf);
}

bool decodeFrame(const QByteArray& payload, FrameMessage* out)
{
    if (!out) return false;
    const std::uint8_t* routeData = nullptr;
    std::size_t routeSize = 0U;
    std::vector<FrameBodySlice> frames;
    if (decodeFrameView(
            payload.constData(), static_cast<std::size_t>(payload.size()),
            out->readerLeases, &routeData, &routeSize, frames) != DecodePayloadStatus::Ok) {
        return false;
    }
    out->routeBytes = (routeSize == 0U)
        ? QByteArray()
        : QByteArray(reinterpret_cast<const char*>(routeData), static_cast<qsizetype>(routeSize));
    out->frameBodies.clear();
    out->frameBodies.reserve(frames.size());
    for (const FrameBodySlice& s : frames) {
        out->frameBodies.emplace_back(s.data, static_cast<qsizetype>(s.size));
    }
    return true;
}

QByteArray encodeRelease(const ReleaseMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(20U);
    writeHeader(w, MessageType::Release);
    w.u64(msg.leaseId);
    w.u32(msg.generation);
    w.u32(0U);
    return toQByteArray(buf);
}

bool decodeRelease(const QByteArray& payload, ReleaseMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::Release)) return false;
    std::uint32_t reserved = 0;
    if (r.u64(out->leaseId) != GraphicsFrameWire::WireError::None) return false;
    if (r.u32(out->generation) != GraphicsFrameWire::WireError::None) return false;
    if (r.u32(reserved) != GraphicsFrameWire::WireError::None) return false;
    return r.remaining() == 0U && reserved == 0U && out->leaseId != 0U && out->generation != 0U;
}

QByteArray encodeGoodbye(const GoodbyeMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(12U);
    writeHeader(w, MessageType::Goodbye);
    w.u64(msg.grantsReceived);
    return toQByteArray(buf);
}

bool decodeGoodbye(const QByteArray& payload, GoodbyeMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::Goodbye)) return false;
    if (r.u64(out->grantsReceived) != GraphicsFrameWire::WireError::None) return false;
    return r.remaining() == 0U;
}

QByteArray encodeReclaim(const ReclaimMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(28U);
    writeHeader(w, MessageType::Reclaim);
    w.u64(msg.classBytes);
    w.u64(msg.alignment);
    w.u64(msg.count);
    return toQByteArray(buf);
}

bool decodeReclaim(const QByteArray& payload, ReclaimMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::Reclaim)) return false;
    if (r.u64(out->classBytes) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->alignment) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->count) != GraphicsFrameWire::WireError::None) return false;
    return r.remaining() == 0U && out->classBytes != 0U && isPowerOfTwo64(out->alignment) && out->count != 0U;
}

QByteArray encodeClassUpdate(const ClassUpdateMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(8U + msg.classes.size() * 24U);
    writeHeader(w, MessageType::ClassUpdate);
    w.u32(static_cast<std::uint32_t>(msg.classes.size()));
    for (const auto& cls : msg.classes) {
        w.u64(static_cast<std::uint64_t>(cls.bytes));
        w.u64(static_cast<std::uint64_t>(cls.alignment));
        w.u64(static_cast<std::uint64_t>(cls.slotCount));
    }
    return toQByteArray(buf);
}

bool decodeClassUpdate(const QByteArray& payload, ClassUpdateMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::ClassUpdate)) return false;
    std::uint32_t count = 0;
    if (r.u32(count) != GraphicsFrameWire::WireError::None) return false;
    if (r.checkCount(count, 24U, kMaxBackingClasses) != GraphicsFrameWire::WireError::None) return false;
    if (r.remaining() != static_cast<std::size_t>(count) * 24U) return false;
    out->classes.clear();
    out->classes.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint64_t b = 0, a = 0, s = 0;
        if (r.u64(b) != GraphicsFrameWire::WireError::None) return false;
        if (r.u64(a) != GraphicsFrameWire::WireError::None) return false;
        if (r.u64(s) != GraphicsFrameWire::WireError::None) return false;
        if (b == 0U || !isPowerOfTwo64(a) || s == 0U
            || b > (std::numeric_limits<std::size_t>::max)()
            || a > (std::numeric_limits<std::size_t>::max)()
            || s > (std::numeric_limits<std::size_t>::max)()) {
            return false;
        }
        out->classes.push_back(GraphicsBackingClass{
            static_cast<std::size_t>(b),
            static_cast<std::size_t>(a),
            static_cast<std::size_t>(s)});
    }
    return r.remaining() == 0U;
}

QByteArray encodeClassDemand(const ClassDemandMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(28U);
    writeHeader(w, MessageType::ClassDemand);
    w.u64(msg.bytes);
    w.u64(msg.alignment);
    w.u64(msg.sequence);
    return toQByteArray(buf);
}

bool decodeClassDemand(const QByteArray& payload, ClassDemandMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::ClassDemand)) return false;
    if (r.u64(out->bytes) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->alignment) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->sequence) != GraphicsFrameWire::WireError::None) return false;
    return r.remaining() == 0U && out->bytes != 0U && isPowerOfTwo64(out->alignment) && out->sequence != 0U;
}

const char* classDemandOutcomeName(const ClassDemandOutcome outcome) noexcept
{
    switch (outcome) {
    case ClassDemandOutcome::GrantScheduled: return "GrantScheduled";
    case ClassDemandOutcome::Capacity: return "Capacity";
    case ClassDemandOutcome::PlatformAllocation: return "PlatformAllocation";
    case ClassDemandOutcome::MetadataLimit: return "MetadataLimit";
    case ClassDemandOutcome::Unsupported: return "Unsupported";
    case ClassDemandOutcome::Closed: return "Closed";
    }
    return "Unknown";
}

QByteArray encodeClassDemandResult(const ClassDemandResultMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(29U);
    writeHeader(w, MessageType::ClassDemandResult);
    w.u64(msg.bytes); w.u64(msg.alignment); w.u64(msg.sequence);
    w.u8(static_cast<std::uint8_t>(msg.outcome));
    return toQByteArray(buf);
}

bool decodeClassDemandResult(const QByteArray& payload, ClassDemandResultMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    std::uint8_t outcome = 0;
    if (!readHeader(r, MessageType::ClassDemandResult)
        || r.u64(out->bytes) != GraphicsFrameWire::WireError::None
        || r.u64(out->alignment) != GraphicsFrameWire::WireError::None
        || r.u64(out->sequence) != GraphicsFrameWire::WireError::None
        || r.u8(outcome) != GraphicsFrameWire::WireError::None) return false;
    if (r.remaining() != 0U || out->bytes == 0U || !isPowerOfTwo64(out->alignment)
        || out->sequence == 0U || outcome < 1U || outcome > 6U) return false;
    out->outcome = static_cast<ClassDemandOutcome>(outcome);
    return true;
}

QByteArray encodeClassRefused(const ClassRefusedMessage& msg)
{
    std::vector<std::uint8_t> buf;
    GraphicsFrameWire::WireWriter w(buf);
    w.reserve(24U + msg.reason.size());
    writeHeader(w, MessageType::ClassRefused);
    w.u64(msg.bytes);
    w.u64(msg.alignment);
    if (w.string(msg.reason) != GraphicsFrameWire::WireError::None) {
        std::vector<std::uint8_t> fallback;
        GraphicsFrameWire::WireWriter wf(fallback);
        writeHeader(wf, MessageType::ClassRefused);
        wf.u64(msg.bytes);
        wf.u64(msg.alignment);
        (void)wf.string("Class preparation refused.");
        return toQByteArray(fallback);
    }
    return toQByteArray(buf);
}

bool decodeClassRefused(const QByteArray& payload, ClassRefusedMessage* out)
{
    if (!out) return false;
    GraphicsFrameWire::WireReader r(payload.constData(), static_cast<std::size_t>(payload.size()));
    if (!readHeader(r, MessageType::ClassRefused)) return false;
    if (r.u64(out->bytes) != GraphicsFrameWire::WireError::None) return false;
    if (r.u64(out->alignment) != GraphicsFrameWire::WireError::None) return false;
    if (r.string(out->reason) != GraphicsFrameWire::WireError::None) return false;
    return r.remaining() == 0U && out->bytes != 0U && isPowerOfTwo64(out->alignment);
}

} // namespace GraphicsFramePlane
