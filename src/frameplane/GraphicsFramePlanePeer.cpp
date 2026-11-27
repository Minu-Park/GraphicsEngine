#include "frameplane/GraphicsFramePlanePeer.h"

#include "backend/GraphicsSharedAllocation.h"
#include "frameplane/GraphicsFramePlaneStorage.h"
#include "frameplane/GraphicsFrameWire.h"
#include "ipc/IpcChannel.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace GraphicsFramePlane {

namespace {

constexpr int kReceiveSliceMs = 60000;
// A failed reserve() asks the host for a credit; at most one request per class per interval goes out.
constexpr std::int64_t kMinCreditRequestIntervalNs = 1000000;

std::uint64_t currentOsProcessId() noexcept
{
#ifdef Q_OS_WIN
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

[[nodiscard]] bool fitsSize(const std::uint64_t value) noexcept
{
    return value <= static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)());
}

[[nodiscard]] bool toLayout(
    const std::uint64_t mappedBytes,
    const std::uint64_t payloadOffset,
    const std::uint64_t payloadCapacity,
    const std::uint64_t alignment,
    GraphicsSharedAllocation::SharedLayout* out) noexcept
{
    if (!fitsSize(mappedBytes) || !fitsSize(payloadOffset) || !fitsSize(payloadCapacity) || !fitsSize(alignment)) {
        return false;
    }
    out->mappedBytes = static_cast<std::size_t>(mappedBytes);
    out->payloadOffset = static_cast<std::size_t>(payloadOffset);
    out->payloadCapacity = static_cast<std::size_t>(payloadCapacity);
    out->alignment = static_cast<std::size_t>(alignment);
    return true;
}

[[nodiscard]] bool sameLayout(
    const GraphicsSharedAllocation::SharedLayout& layout,
    const std::uint64_t mappedBytes,
    const std::uint64_t payloadOffset,
    const std::uint64_t payloadCapacity,
    const std::uint64_t alignment) noexcept
{
    return layout.mappedBytes == mappedBytes && layout.payloadOffset == payloadOffset
        && layout.payloadCapacity == payloadCapacity && layout.alignment == alignment;
}

} // namespace

struct GraphicsFramePlanePeerSession::Core : std::enable_shared_from_this<Core>
{
    Core(const GraphicsPeerRole roleIn,
         const GraphicsPeerId peer,
         const GraphicsConnectionEpoch epochIn,
         const std::uint64_t domain,
         std::vector<GraphicsBackingClass> classesIn,
         std::unique_ptr<Ipc::IpcChannel> channelIn,
         GraphicsPeerOptions optionsIn)
        : role(roleIn)
        , peerId(peer)
        , epoch(epochIn)
        , domainId(domain)
        , classes(std::move(classesIn))
        , options(std::move(optionsIn))
        , channel(std::move(channelIn))
    {
        sortedClasses = classes;
        std::sort(sortedClasses.begin(), sortedClasses.end(),
            [](const GraphicsBackingClass& a, const GraphicsBackingClass& b) {
                return a.bytes != b.bytes ? a.bytes < b.bytes : a.alignment < b.alignment;
            });
        lastRequestNs = std::make_unique<std::atomic<std::int64_t>[]>(std::max<std::size_t>(sortedClasses.size(), 1U));
        for (std::size_t i = 0; i < sortedClasses.size(); ++i) {
            lastRequestNs[i].store(0, std::memory_order_relaxed);
        }
    }

    struct Installed
    {
        std::shared_ptr<Ipc::SharedRegion> mapping;
        GraphicsSharedAllocation::SharedLayout layout;
    };

    const GraphicsPeerRole role;
    const GraphicsPeerId peerId;
    const GraphicsConnectionEpoch epoch;
    const std::uint64_t domainId;
    const std::vector<GraphicsBackingClass> classes;
    const GraphicsPeerOptions options;
    std::unique_ptr<Ipc::IpcChannel> channel;
    std::unique_ptr<GraphicsSharedCreditWallet> wallet; // producer only
    std::vector<GraphicsBackingClass> sortedClasses;
    std::unique_ptr<std::atomic<std::int64_t>[]> lastRequestNs;

    std::thread ioThread;
    std::atomic<bool> closed{false};
    std::atomic<bool> localClose{false};
    std::atomic<bool> goodbyeSent{false};

    mutable std::mutex installMutex; // installs: the I/O thread maps and retires, publish() reads
    std::unordered_map<GraphicsAllocationId, Installed> installs;

    // I/O thread only.
    bool endSet = false;
    GraphicsSessionEndReason endReason = GraphicsSessionEndReason::PeerClosed;
    GraphicsProtocolError protocolError = GraphicsProtocolError::None;
    QString endDetail;

    std::atomic<std::uint64_t> statInstalls{0};
    std::atomic<std::uint64_t> statRetires{0};
    std::atomic<std::uint64_t> statGrants{0};
    std::atomic<std::uint64_t> statCreditRequests{0};
    std::atomic<std::uint64_t> statFrames{0};
    std::atomic<std::uint64_t> statReleases{0};

    void createWallet()
    {
        wallet = std::make_unique<GraphicsSharedCreditWallet>(
            peerId, epoch, domainId, classes,
            [weak = weak_from_this()](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
                if (const auto core = weak.lock()) core->requestCredit(bytes, alignment);
            });
    }

    void start()
    {
        ioThread = std::thread([this] { run(); });
    }

    void join() noexcept
    {
        if (ioThread.joinable()) {
            if (ioThread.get_id() == std::this_thread::get_id()) {
                ioThread.detach();
            } else {
                ioThread.join();
            }
        }
    }

    // -- Sends (any thread) -----------------------------------------------------------------

    void requestCredit(const std::size_t bytes, const std::size_t alignment)
    {
        if (closed.load(std::memory_order_acquire)) return;
        std::size_t index = sortedClasses.size();
        for (std::size_t i = 0; i < sortedClasses.size(); ++i) {
            if (sortedClasses[i].bytes >= bytes && sortedClasses[i].alignment >= alignment) {
                index = i;
                break;
            }
        }
        if (index >= sortedClasses.size()) return;
        const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        std::int64_t last = lastRequestNs[index].load(std::memory_order_relaxed);
        if (now - last < kMinCreditRequestIntervalNs
            || !lastRequestNs[index].compare_exchange_strong(last, now, std::memory_order_relaxed)) {
            return;
        }
        QString error;
        if (channel->send(encodeCreditRequest(CreditRequestMessage{bytes, alignment}), &error)) {
            statCreditRequests.fetch_add(1U, std::memory_order_relaxed);
        }
    }

    /** Called when the last local holder of a backing's lease drops; sends nothing once the session is closed. */
    void sendRelease(const GraphicsLeaseId leaseId, const std::uint32_t generation)
    {
        if (closed.load(std::memory_order_acquire)) return;
        QString error;
        if (channel->send(encodeRelease(ReleaseMessage{leaseId, generation}), &error)) {
            statReleases.fetch_add(1U, std::memory_order_relaxed);
        }
    }

    static void releaseThunk(
        const std::weak_ptr<void>& owner, const std::uint64_t leaseId, const std::uint32_t generation) noexcept
    {
        try
        {
            if (const auto core = std::static_pointer_cast<Core>(owner.lock()))
            {
                core->sendRelease(leaseId, generation);
            }
        }
        catch (...)
        {
        }
    }

    [[nodiscard]] GraphicsSharedAllocation::FinalReleaseAction releaseHook(
        const GraphicsLeaseId leaseId, const std::uint32_t generation)
    {
        return GraphicsSharedAllocation::FinalReleaseAction{
            weak_from_this(),
            leaseId,
            generation,
            &Core::releaseThunk
        };
    }

    [[nodiscard]] GraphicsPublishResult publish(const GraphicsFrame& frame)
    {
        if (role != GraphicsPeerRole::Producer || !wallet) return GraphicsPublishResult::NotProducer;
        if (closed.load(std::memory_order_acquire)) return GraphicsPublishResult::Closed;

        const std::vector<GraphicsSubmittedLease> leases = wallet->takeSubmittedLeases(frame);
        if (leases.empty()) return GraphicsPublishResult::NoGrantedStorage;

        std::vector<LeaseStorageResolver::Range> ranges;
        ranges.reserve(leases.size());
        {
            std::lock_guard<std::mutex> lock(installMutex);
            for (const GraphicsSubmittedLease& lease : leases) {
                const auto it = installs.find(lease.allocationId);
                if (it == installs.end() || it->second.mapping->data() == nullptr) {
                    return GraphicsPublishResult::EncodeFailed;
                }
                ranges.push_back(LeaseStorageResolver::Range{
                    static_cast<const std::uint8_t*>(it->second.mapping->data()) + it->second.layout.payloadOffset,
                    it->second.layout.payloadCapacity});
            }
        }
        LeaseStorageResolver resolver(std::move(ranges));
        std::vector<std::uint8_t> body;
        GraphicsFrameWire::WireWriter writer(body);
        if (!encodeGraphicsFrameBody(frame, resolver, writer)) return GraphicsPublishResult::EncodeFailed;

        PublishMessage message;
        message.leases = leases;
        message.frameBody = QByteArray(reinterpret_cast<const char*>(body.data()), static_cast<qsizetype>(body.size()));
        QString error;
        if (!channel->send(encodePublish(message), &error)) {
            channel->close();
            return GraphicsPublishResult::SendFailed;
        }
        statFrames.fetch_add(1U, std::memory_order_relaxed);
        return GraphicsPublishResult::Sent;
    }

    void goodbye() noexcept
    {
        if (closed.load(std::memory_order_acquire) || goodbyeSent.exchange(true)) return;
        // Dropping the unused credits releases their leases (final-release hooks) before Goodbye is sent.
        if (wallet) wallet->shutdown();
        QString error;
        (void)channel->send(encodeGoodbye(), &error);
        channel->close();
    }

    void close() noexcept
    {
        localClose.store(true, std::memory_order_release);
        channel->close();
    }

    // -- I/O loop ----------------------------------------------------------------------------------

    bool fail(const GraphicsSessionEndReason reason, const GraphicsProtocolError error, QString text = {})
    {
        if (!endSet) {
            endSet = true;
            endReason = reason;
            protocolError = error;
            endDetail = std::move(text);
        }
        // Closing at once keeps the release hooks of anything dropped during cleanup from sending.
        closed.store(true, std::memory_order_release);
        channel->close();
        return false;
    }

    bool protocolFail(const GraphicsProtocolError error, QString text = {})
    {
        return fail(GraphicsSessionEndReason::ProtocolError, error, std::move(text));
    }

    [[nodiscard]] GraphicsSessionEndReason closedReason() const
    {
        if (goodbyeSent.load(std::memory_order_acquire)) return GraphicsSessionEndReason::CleanGoodbye;
        if (localClose.load(std::memory_order_acquire)) return GraphicsSessionEndReason::LocalClose;
        return GraphicsSessionEndReason::PeerClosed;
    }

    void run()
    {
        bool running = true;
        while (running) {
            Ipc::IpcChannel::Message message;
            QString error;
            switch (channel->receive(&message, kReceiveSliceMs, &error)) {
            case Ipc::IpcChannel::ReceiveStatus::Message:
                running = handleMessage(message);
                break;
            case Ipc::IpcChannel::ReceiveStatus::Timeout:
                break;
            case Ipc::IpcChannel::ReceiveStatus::Closed:
                running = fail(closedReason(), GraphicsProtocolError::None, error);
                break;
            case Ipc::IpcChannel::ReceiveStatus::Error:
                running = fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None, error);
                break;
            }
        }
        finish();
    }

    bool handleMessage(Ipc::IpcChannel::Message& message)
    {
        MessageType type{};
        switch (peekMessageHeader(message.payload, &type)) {
        case MessageHeaderStatus::Ok:
            break;
        case MessageHeaderStatus::UnknownType:
            return protocolFail(GraphicsProtocolError::UnknownMessageType, QStringLiteral("Unknown message type."));
        case MessageHeaderStatus::Truncated:
        case MessageHeaderStatus::BadFlags:
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed message header."));
        }
        if (type != MessageType::Install && message.descriptor.has_value()) {
            return protocolFail(GraphicsProtocolError::UnsolicitedDescriptor, QStringLiteral("Unexpected region descriptor."));
        }
        switch (type) {
        case MessageType::Install:
            return handleInstall(message);
        case MessageType::Retire:
            return handleRetire(message.payload);
        case MessageType::Grant:
            if (role == GraphicsPeerRole::Producer) return handleGrant(message.payload);
            break;
        case MessageType::Frame:
            if (role == GraphicsPeerRole::Reader) return handleFrame(message.payload);
            break;
        default:
            break;
        }
        return protocolFail(GraphicsProtocolError::UnexpectedMessage,
            QStringLiteral("Message type %1 is not valid here.").arg(static_cast<int>(type)));
    }

    bool handleInstall(Ipc::IpcChannel::Message& message)
    {
        if (!message.descriptor.has_value()) {
            return protocolFail(GraphicsProtocolError::MissingDescriptor, QStringLiteral("Install carries no descriptor."));
        }
        InstallMessage install;
        if (!decodeInstall(message.payload, &install)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed Install."));
        }
        GraphicsSharedAllocation::SharedLayout layout;
        if (!toLayout(install.mappedBytes, install.payloadOffset, install.payloadCapacity, install.alignment, &layout)) {
            return protocolFail(GraphicsProtocolError::InstallRejected, QStringLiteral("Install layout is out of range."));
        }
        {
            std::lock_guard<std::mutex> lock(installMutex);
            if (installs.count(install.allocationId) != 0U) {
                return protocolFail(GraphicsProtocolError::InstallRejected,
                    QStringLiteral("Backing %1 is installed twice.").arg(install.allocationId));
            }
        }
        // The one map this backing will ever need on this peer.
        auto mapping = GraphicsSharedAllocation::mapBacking(
            std::move(*message.descriptor), layout, role == GraphicsPeerRole::Producer);
        if (!mapping) {
            return protocolFail(GraphicsProtocolError::InstallRejected, QStringLiteral("The region could not be mapped."));
        }
        {
            std::lock_guard<std::mutex> lock(installMutex);
            installs.emplace(install.allocationId, Installed{std::move(mapping).value(), layout});
        }
        statInstalls.fetch_add(1U, std::memory_order_relaxed);
        return true;
    }

    bool handleRetire(const QByteArray& payload)
    {
        RetireMessage retire;
        if (!decodeRetire(payload, &retire)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed Retire."));
        }
        Installed dropped; // unmapped after the lock is released, once no local holder remains
        {
            std::lock_guard<std::mutex> lock(installMutex);
            const auto it = installs.find(retire.allocationId);
            if (it == installs.end()) {
                return protocolFail(GraphicsProtocolError::UnknownBacking,
                    QStringLiteral("Retire names backing %1, which is not installed.").arg(retire.allocationId));
            }
            dropped = std::move(it->second);
            installs.erase(it);
        }
        statRetires.fetch_add(1U, std::memory_order_relaxed);
        return true;
    }

    bool handleGrant(const QByteArray& payload)
    {
        GrantMessage grant;
        if (!decodeGrant(payload, &grant)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed Grant."));
        }
        Installed installed;
        {
            std::lock_guard<std::mutex> lock(installMutex);
            const auto it = installs.find(grant.allocationId);
            if (it == installs.end()) {
                return protocolFail(GraphicsProtocolError::UnknownBacking,
                    QStringLiteral("Grant names backing %1, which is not installed.").arg(grant.allocationId));
            }
            installed = it->second;
        }
        if (!sameLayout(installed.layout, grant.mappedBytes, grant.payloadOffset, grant.classBytes, grant.alignment)) {
            return protocolFail(GraphicsProtocolError::GrantRejected, QStringLiteral("Grant does not match its installed backing."));
        }
        // A new allocation object over the existing mapping: no map, unmap or protection call per grant.
        auto bound = GraphicsSharedAllocation::bindWritable(
            installed.mapping, installed.layout, grant.generation, domainId, releaseHook(grant.leaseId, grant.generation));
        if (!bound) {
            return protocolFail(GraphicsProtocolError::GrantRejected, QStringLiteral("The grant could not be bound."));
        }
        GraphicsWriterGrant writerGrant;
        writerGrant.allocationId = grant.allocationId;
        writerGrant.leaseId = grant.leaseId;
        writerGrant.generation = grant.generation;
        writerGrant.peerId = peerId;
        writerGrant.epoch = epoch;
        writerGrant.classBytes = installed.layout.payloadCapacity;
        writerGrant.alignment = installed.layout.alignment;
        writerGrant.mappedBytes = installed.layout.mappedBytes;
        writerGrant.payloadOffset = installed.layout.payloadOffset;
        if (!wallet->depositCredit(writerGrant, std::move(bound).value())) {
            return protocolFail(GraphicsProtocolError::GrantRejected, QStringLiteral("The wallet refused the credit."));
        }
        statGrants.fetch_add(1U, std::memory_order_relaxed);
        return true;
    }

    bool handleFrame(const QByteArray& payload)
    {
        FrameMessage frame;
        if (!decodeFrame(payload, &frame)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed Frame."));
        }
        std::vector<GraphicsAllocationRef> views;
        views.reserve(frame.readerLeases.size());
        for (const FrameLeaseEntry& entry : frame.readerLeases) {
            Installed installed;
            {
                std::lock_guard<std::mutex> lock(installMutex);
                const auto it = installs.find(entry.allocationId);
                if (it == installs.end()) {
                    return protocolFail(GraphicsProtocolError::UnknownBacking,
                        QStringLiteral("Frame names backing %1, which is not installed.").arg(entry.allocationId));
                }
                installed = it->second;
            }
            if (!sameLayout(installed.layout, entry.mappedBytes, entry.payloadOffset, entry.payloadCapacity, entry.alignment)) {
                return protocolFail(GraphicsProtocolError::InstallRejected, QStringLiteral("Frame does not match its installed backing."));
            }
            // A read-only view over the existing mapping; its final release sends this lease's Release.
            auto view = GraphicsSharedAllocation::bindReadOnly(
                installed.mapping, installed.layout, entry.generation, releaseHook(entry.leaseId, entry.generation));
            if (!view) {
                return protocolFail(GraphicsProtocolError::FrameDecodeFailed, QStringLiteral("A backing is not sealed at the frame's generation."));
            }
            views.push_back(std::move(view).value());
        }
        LeaseViewImporter importer(std::move(views));
        GraphicsFrameWire::WireReader reader(frame.frameBody.constData(), static_cast<std::size_t>(frame.frameBody.size()));
        auto decoded = decodeGraphicsFrameBody(reader, importer, GraphicsFrameContext::local());
        if (!decoded) {
            return protocolFail(
                importer.sawIndexOutOfRange() ? GraphicsProtocolError::StorageIndexOutOfRange
                                              : GraphicsProtocolError::FrameDecodeFailed,
                QStringLiteral("The frame body was refused."));
        }
        if (reader.remaining() != 0U) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Bytes trail the frame body."));
        }
        statFrames.fetch_add(1U, std::memory_order_relaxed);
        if (options.onFrame) options.onFrame(std::move(decoded).value());
        return true;
    }

    void finish()
    {
        closed.store(true, std::memory_order_release);
        channel->close();
        if (wallet) wallet->shutdown(); // reserve() now reports Disconnected; frames already published stay valid
        if (!endSet) endReason = closedReason();
        if (options.onSessionEvent) {
            GraphicsSessionEvent event;
            event.kind = GraphicsSessionEvent::Kind::Ended;
            event.peerId = peerId;
            event.epoch = epoch;
            event.role = role;
            event.reason = endReason;
            event.protocolError = protocolError;
            event.detail = endDetail;
            options.onSessionEvent(event);
        }
    }
};

GraphicsFramePlanePeerSession::GraphicsFramePlanePeerSession(std::shared_ptr<Core> core) noexcept
    : m_core(std::move(core))
{
}

GraphicsFramePlanePeerSession::~GraphicsFramePlanePeerSession()
{
    if (m_core) {
        m_core->close();
        m_core->join();
    }
}

GraphicsPeerId GraphicsFramePlanePeerSession::peerId() const noexcept { return m_core->peerId; }
GraphicsConnectionEpoch GraphicsFramePlanePeerSession::epoch() const noexcept { return m_core->epoch; }
GraphicsPeerRole GraphicsFramePlanePeerSession::role() const noexcept { return m_core->role; }
std::uint64_t GraphicsFramePlanePeerSession::domainId() const noexcept { return m_core->domainId; }
const std::vector<GraphicsBackingClass>& GraphicsFramePlanePeerSession::classes() const noexcept { return m_core->classes; }
bool GraphicsFramePlanePeerSession::isClosed() const noexcept { return m_core->closed.load(std::memory_order_acquire); }
void GraphicsFramePlanePeerSession::goodbye() noexcept { m_core->goodbye(); }
void GraphicsFramePlanePeerSession::close() noexcept { m_core->close(); }
GraphicsPublishResult GraphicsFramePlanePeerSession::publish(const GraphicsFrame& frame) { return m_core->publish(frame); }

GraphicsFrameContext* GraphicsFramePlanePeerSession::context() noexcept
{
    return m_core->wallet ? &m_core->wallet->context() : nullptr;
}

std::size_t GraphicsFramePlanePeerSession::availableCredits() const noexcept
{
    return m_core->wallet ? m_core->wallet->availableCredits() : 0U;
}

GraphicsFramePlaneStats GraphicsFramePlanePeerSession::stats() const
{
    GraphicsFramePlaneStats stats;
    stats.installs = m_core->statInstalls.load(std::memory_order_relaxed);
    stats.retires = m_core->statRetires.load(std::memory_order_relaxed);
    stats.grants = m_core->statGrants.load(std::memory_order_relaxed);
    stats.creditRequests = m_core->statCreditRequests.load(std::memory_order_relaxed);
    stats.frames = m_core->statFrames.load(std::memory_order_relaxed);
    stats.releases = m_core->statReleases.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(m_core->installMutex);
        stats.mappedBackings = m_core->installs.size();
    }
    return stats;
}

// ---------------------------------------------------------------------------
// GraphicsFramePlanePeer
// ---------------------------------------------------------------------------

GraphicsPeerConnectResult GraphicsFramePlanePeer::connect(
    const QString& invitationToken,
    const GraphicsPeerRole role,
    GraphicsPeerOptions options)
{
    QString endpoint;
    std::array<std::uint8_t, kNonceBytes> nonce{};
    QString parseError;
    if (!decodeInvitationToken(invitationToken, &endpoint, &nonce, &parseError)) {
        return GraphicsPeerConnectResult{nullptr, GraphicsPeerRejectReason::InvalidMessage, parseError};
    }

    QString connectError;
    auto channel = Ipc::IpcChannel::connectChild(endpoint, &connectError);
    if (!channel) {
        return GraphicsPeerConnectResult{nullptr, GraphicsPeerRejectReason::ChannelError, connectError};
    }

    HelloMessage hello;
    hello.magic = kProtocolMagic;
    hello.protocolVersion = kProtocolVersion;
    hello.role = role;
    hello.nonce = nonce;
    hello.osProcessId = currentOsProcessId();

    QString sendError;
    if (!channel->send(encodeHello(hello), &sendError)) {
        channel->close();
        return GraphicsPeerConnectResult{nullptr, GraphicsPeerRejectReason::ChannelError, sendError};
    }

    Ipc::IpcChannel::Message message;
    QString rxError;
    const auto status = channel->receive(&message, options.handshakeTimeoutMs, &rxError);
    if (status == Ipc::IpcChannel::ReceiveStatus::Timeout) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr, GraphicsPeerRejectReason::Timeout, QStringLiteral("Timed out waiting for Welcome.")};
    }
    if (status != Ipc::IpcChannel::ReceiveStatus::Message || message.descriptor.has_value()) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            rxError.isEmpty() ? QStringLiteral("Channel closed during handshake.") : rxError};
    }

    MessageType type{};
    if (peekMessageHeader(message.payload, &type) != MessageHeaderStatus::Ok) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr, GraphicsPeerRejectReason::InvalidMessage, QStringLiteral("Invalid handshake response header.")};
    }
    if (type == MessageType::Reject) {
        RejectMessage reject;
        channel->close();
        if (!decodeReject(message.payload, &reject)) {
            return GraphicsPeerConnectResult{
                nullptr, GraphicsPeerRejectReason::InvalidMessage, QStringLiteral("Malformed Reject message.")};
        }
        return GraphicsPeerConnectResult{nullptr, reject.reason, QString::fromStdString(reject.detail)};
    }
    if (type != MessageType::Welcome) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr, GraphicsPeerRejectReason::InvalidMessage, QStringLiteral("Unexpected handshake response message.")};
    }

    WelcomeMessage welcome;
    if (!decodeWelcome(message.payload, &welcome)) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr, GraphicsPeerRejectReason::InvalidMessage, QStringLiteral("Malformed Welcome message.")};
    }
    if ((role == GraphicsPeerRole::Reader) != welcome.classes.empty()) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::InvalidMessage,
            QStringLiteral("Welcome classes do not match the peer role.")};
    }

    auto core = std::make_shared<GraphicsFramePlanePeerSession::Core>(
        role, welcome.peerId, welcome.epoch, welcome.domainId, std::move(welcome.classes), std::move(channel),
        std::move(options));
    if (role == GraphicsPeerRole::Producer) {
        core->createWallet();
    }
    core->start();
    return GraphicsPeerConnectResult{
        std::unique_ptr<GraphicsFramePlanePeerSession>(new GraphicsFramePlanePeerSession(std::move(core))),
        GraphicsPeerRejectReason::None,
        {}};
}

} // namespace GraphicsFramePlane
