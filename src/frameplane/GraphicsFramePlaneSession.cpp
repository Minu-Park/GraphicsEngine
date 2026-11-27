#include "frameplane/GraphicsFramePlaneSession.h"

#include <cstring>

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

std::uint64_t currentOsProcessId() noexcept
{
#ifdef Q_OS_WIN
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

GraphicsPeerAcceptResult rejectAndClose(
    GraphicsPeerInvitation& invitation,
    Ipc::IpcChannel* channel,
    const GraphicsPeerRejectReason reason,
    const QString& detail)
{
    if (channel != nullptr && !channel->isClosed()) {
        QString ignored;
        (void)channel->send(
            encodeReject(RejectMessage{reason, detail.toStdString()}),
            &ignored);
        channel->close();
    }
    return GraphicsPeerAcceptResult{nullptr, reason, detail};
}

} // namespace

// ---------------------------------------------------------------------------
// GraphicsPeerInvitation
// ---------------------------------------------------------------------------

GraphicsPeerInvitation::GraphicsPeerInvitation(
    std::unique_ptr<Ipc::IpcChannel> channel,
    const GraphicsPeerId peerId,
    const GraphicsPeerRole role,
    const GraphicsProducer* producer,
    std::vector<GraphicsBackingClass> classes,
    std::array<std::uint8_t, kNonceBytes> nonce) noexcept
    : m_channel(std::move(channel))
    , m_peerId(peerId)
    , m_role(role)
    , m_producer(producer)
    , m_classes(std::move(classes))
    , m_nonce(nonce)
{
}

GraphicsPeerInvitation::~GraphicsPeerInvitation()
{
    consume();
}

GraphicsPeerInvitation::GraphicsPeerInvitation(GraphicsPeerInvitation&& other) noexcept
    : m_channel(std::move(other.m_channel))
    , m_peerId(other.m_peerId)
    , m_role(other.m_role)
    , m_producer(other.m_producer)
    , m_classes(std::move(other.m_classes))
    , m_nonce(other.m_nonce)
    , m_consumed(other.m_consumed)
{
    other.consume();
}

GraphicsPeerInvitation& GraphicsPeerInvitation::operator=(GraphicsPeerInvitation&& other) noexcept
{
    if (this != &other) {
        consume();
        m_channel = std::move(other.m_channel);
        m_peerId = other.m_peerId;
        m_role = other.m_role;
        m_producer = other.m_producer;
        m_classes = std::move(other.m_classes);
        m_nonce = other.m_nonce;
        m_consumed = other.m_consumed;
        other.consume();
    }
    return *this;
}

QString GraphicsPeerInvitation::childToken() const
{
    if (!m_channel) return {};
    return encodeInvitationToken(m_channel->childEndpoint(), m_nonce);
}

void GraphicsPeerInvitation::consume() noexcept
{
    m_consumed = true;
    volatile std::uint8_t* p = m_nonce.data();
    for (std::size_t i = 0; i < m_nonce.size(); ++i) {
        p[i] = 0U;
    }
}

// ---------------------------------------------------------------------------
// GraphicsFramePlaneHostSession
// ---------------------------------------------------------------------------

GraphicsFramePlaneHostSession::GraphicsFramePlaneHostSession(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const GraphicsPeerRole role,
    std::unique_ptr<Ipc::IpcChannel> channel,
    std::unique_ptr<GraphicsPeerProcess> process) noexcept
    : m_peerId(peerId)
    , m_epoch(epoch)
    , m_role(role)
    , m_channel(std::move(channel))
    , m_process(std::move(process))
{
}

GraphicsFramePlaneHostSession::~GraphicsFramePlaneHostSession()
{
    close();
}

void GraphicsFramePlaneHostSession::close() noexcept
{
    if (m_process) m_process->cancelWait();
    if (m_channel) m_channel->close();
}

// ---------------------------------------------------------------------------
// GraphicsFramePlaneHost
// ---------------------------------------------------------------------------

GraphicsFramePlaneHost::GraphicsFramePlaneHost(GraphicsSharedBroker& broker) noexcept
    : m_broker(broker)
{
}

GraphicsFramePlaneHost::~GraphicsFramePlaneHost() = default;

std::unique_ptr<GraphicsPeerInvitation> GraphicsFramePlaneHost::createProducerInvitation(
    const GraphicsPeerId peerId,
    const GraphicsProducer& producer,
    std::vector<GraphicsBackingClass> classes,
    QString* error)
{
    if (peerId == 0U || !producer.isActive() || classes.empty()) {
        if (error) *error = QStringLiteral("Invalid producer invitation parameters.");
        return nullptr;
    }
    std::array<std::uint8_t, kNonceBytes> nonce{};
    if (!generateNonce128(nonce, error)) {
        return nullptr;
    }
    auto channel = Ipc::IpcChannel::createHost(error);
    if (!channel) {
        return nullptr;
    }
    return std::unique_ptr<GraphicsPeerInvitation>(new GraphicsPeerInvitation(
        std::move(channel),
        peerId,
        GraphicsPeerRole::Producer,
        &producer,
        std::move(classes),
        nonce));
}

std::unique_ptr<GraphicsPeerInvitation> GraphicsFramePlaneHost::createReaderInvitation(
    const GraphicsPeerId peerId,
    QString* error)
{
    if (peerId == 0U) {
        if (error) *error = QStringLiteral("Invalid reader peer id.");
        return nullptr;
    }
    std::array<std::uint8_t, kNonceBytes> nonce{};
    if (!generateNonce128(nonce, error)) {
        return nullptr;
    }
    auto channel = Ipc::IpcChannel::createHost(error);
    if (!channel) {
        return nullptr;
    }
    return std::unique_ptr<GraphicsPeerInvitation>(new GraphicsPeerInvitation(
        std::move(channel),
        peerId,
        GraphicsPeerRole::Reader,
        nullptr,
        {},
        nonce));
}

GraphicsPeerAcceptResult GraphicsFramePlaneHost::accept(
    GraphicsPeerInvitation& invitation,
    const std::uint64_t expectedPid,
    const int timeoutMs)
{
    if (expectedPid == 0U) {
        invitation.consume();
        return rejectAndClose(
            invitation,
            invitation.m_channel.get(),
            GraphicsPeerRejectReason::ProcessIdMismatch,
            QStringLiteral("Expected peer process id cannot be zero."));
    }
    if (invitation.m_consumed || !invitation.m_channel) {
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::InvitationConsumed,
            QStringLiteral("Invitation has already been consumed.")};
    }

    QString waitError;
    if (!invitation.m_channel->waitForPeer(qint64(expectedPid), timeoutMs, &waitError)) {
        invitation.consume();
        invitation.m_channel->close();
        invitation.m_channel.reset();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            waitError.isEmpty() ? QStringLiteral("Peer failed to connect.") : waitError};
    }

    QString pinError;
    auto pinRes = GraphicsPeerProcess::pin(expectedPid, &pinError);
    if (!pinRes) {
        invitation.consume();
        invitation.m_channel->close();
        invitation.m_channel.reset();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            pinError.isEmpty() ? QStringLiteral("Failed to pin peer process.") : pinError};
    }

    return accept(invitation, std::move(pinRes).value(), timeoutMs);
}

GraphicsPeerAcceptResult GraphicsFramePlaneHost::accept(
    GraphicsPeerInvitation& invitation,
    std::unique_ptr<GraphicsPeerProcess> pinnedProcess,
    const int timeoutMs)
{
    if (invitation.m_consumed || !invitation.m_channel) {
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::InvitationConsumed,
            QStringLiteral("Invitation has already been consumed.")};
    }
    if (!pinnedProcess || pinnedProcess->osProcessId() == 0U) {
        invitation.consume();
        auto ch = std::move(invitation.m_channel);
        return rejectAndClose(
            invitation,
            ch.get(),
            GraphicsPeerRejectReason::ProcessIdMismatch,
            QStringLiteral("Pinned peer process is invalid."));
    }

    std::unique_ptr<Ipc::IpcChannel> channel = std::move(invitation.m_channel);
    QString waitError;
    if (!channel->waitForPeer(qint64(pinnedProcess->osProcessId()), timeoutMs, &waitError)) {
        invitation.consume();
        channel->close();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            waitError.isEmpty() ? QStringLiteral("Peer failed to connect.") : waitError};
    }

    Ipc::IpcChannel::Message msg;
    QString rxError;
    const auto rxStatus = channel->receive(&msg, timeoutMs, &rxError);
    if (rxStatus == Ipc::IpcChannel::ReceiveStatus::Timeout) {
        invitation.consume();
        return rejectAndClose(
            invitation,
            channel.get(),
            GraphicsPeerRejectReason::Timeout,
            QStringLiteral("Timed out waiting for Hello."));
    }
    if (rxStatus != Ipc::IpcChannel::ReceiveStatus::Message) {
        invitation.consume();
        channel->close();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            rxError.isEmpty() ? QStringLiteral("Channel closed before Hello.") : rxError};
    }
    if (msg.descriptor.has_value()) {
        invitation.consume();
        return rejectAndClose(
            invitation,
            channel.get(),
            GraphicsPeerRejectReason::InvalidMessage,
            QStringLiteral("Hello cannot attach a region descriptor."));
    }

    HelloMessage hello;
    if (!decodeHello(msg.payload, &hello)) {
        invitation.consume();
        return rejectAndClose(
            invitation,
            channel.get(),
            GraphicsPeerRejectReason::InvalidMessage,
            QStringLiteral("Invalid Hello message."));
    }
    if (hello.magic != kProtocolMagic) {
        invitation.consume();
        return rejectAndClose(
            invitation,
            channel.get(),
            GraphicsPeerRejectReason::BadMagic,
            QStringLiteral("Hello magic does not match."));
    }
    if (hello.protocolVersion != kProtocolVersion) {
        invitation.consume();
        return rejectAndClose(
            invitation,
            channel.get(),
            GraphicsPeerRejectReason::VersionMismatch,
            QStringLiteral("Unsupported protocol version."));
    }
    if (!constantTimeEqual16(hello.nonce, invitation.m_nonce)) {
        invitation.consume();
        return rejectAndClose(
            invitation,
            channel.get(),
            GraphicsPeerRejectReason::BadNonce,
            QStringLiteral("Nonce verification failed."));
    }
    if (hello.role != invitation.m_role) {
        invitation.consume();
        return rejectAndClose(
            invitation,
            channel.get(),
            GraphicsPeerRejectReason::RoleMismatch,
            QStringLiteral("Peer role does not match invitation."));
    }
    if (hello.osProcessId != pinnedProcess->osProcessId()) {
        invitation.consume();
        return rejectAndClose(
            invitation,
            channel.get(),
            GraphicsPeerRejectReason::ProcessIdMismatch,
            QStringLiteral("Hello process id does not match pinned peer process."));
    }

    // Single-use nonce consumed before epoch allocation and broker registration.
    invitation.consume();

    const GraphicsConnectionEpoch epoch = m_nextEpoch.fetch_add(1U, std::memory_order_relaxed);
    GraphicsBrokerResult<void> regRes(GraphicsLeaseError::InvalidInput);
    if (invitation.m_role == GraphicsPeerRole::Producer) {
        if (!invitation.m_producer) {
            return rejectAndClose(
                invitation,
                channel.get(),
                GraphicsPeerRejectReason::BrokerRejected,
                QStringLiteral("Producer handle is null."));
        }
        regRes = m_broker.registerPeer(
            invitation.m_peerId,
            epoch,
            *invitation.m_producer,
            invitation.m_classes);
    } else {
        regRes = m_broker.registerReaderPeer(invitation.m_peerId, epoch);
    }
    if (!regRes) {
        return rejectAndClose(
            invitation,
            channel.get(),
            GraphicsPeerRejectReason::BrokerRejected,
            QStringLiteral("Broker rejected peer registration (%1).")
                .arg(static_cast<int>(regRes.error())));
    }

    const std::uint64_t domainId = epoch;
    WelcomeMessage welcome;
    welcome.peerId = invitation.m_peerId;
    welcome.epoch = epoch;
    welcome.domainId = domainId;
    if (invitation.m_role == GraphicsPeerRole::Producer) {
        welcome.classes = invitation.m_classes;
    }

    QString sendError;
    if (!channel->send(encodeWelcome(welcome), &sendError)) {
        (void)m_broker.markEpochDisconnectedUncertain(invitation.m_peerId, epoch);
        if (auto proof = pinnedProcess->buildDeadEpochProof()) {
            (void)m_broker.declareEpochDead(invitation.m_peerId, epoch, *proof);
        }
        channel->close();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            sendError.isEmpty() ? QStringLiteral("Failed to send Welcome.") : sendError};
    }

    auto session = std::unique_ptr<GraphicsFramePlaneHostSession>(new GraphicsFramePlaneHostSession(
        invitation.m_peerId,
        epoch,
        invitation.m_role,
        std::move(channel),
        std::move(pinnedProcess)));
    return GraphicsPeerAcceptResult{std::move(session), GraphicsPeerRejectReason::None, {}};
}

// ---------------------------------------------------------------------------
// GraphicsFramePlanePeerSession / GraphicsFramePlanePeer
// ---------------------------------------------------------------------------

GraphicsFramePlanePeerSession::GraphicsFramePlanePeerSession(
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const GraphicsPeerRole role,
    const std::uint64_t domainId,
    std::vector<GraphicsBackingClass> classes,
    std::unique_ptr<Ipc::IpcChannel> channel) noexcept
    : m_peerId(peerId)
    , m_epoch(epoch)
    , m_role(role)
    , m_domainId(domainId)
    , m_classes(std::move(classes))
    , m_channel(std::move(channel))
{
}

GraphicsFramePlanePeerSession::~GraphicsFramePlanePeerSession()
{
    close();
}

void GraphicsFramePlanePeerSession::close() noexcept
{
    if (m_channel) m_channel->close();
}

GraphicsPeerConnectResult GraphicsFramePlanePeer::connect(
    const QString& invitationToken,
    const GraphicsPeerRole role,
    const int timeoutMs)
{
    QString endpoint;
    std::array<std::uint8_t, kNonceBytes> nonce{};
    QString parseError;
    if (!decodeInvitationToken(invitationToken, &endpoint, &nonce, &parseError)) {
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::InvalidMessage,
            parseError};
    }

    QString connectError;
    auto channel = Ipc::IpcChannel::connectChild(endpoint, &connectError);
    if (!channel) {
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            connectError};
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
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            sendError};
    }

    Ipc::IpcChannel::Message msg;
    QString rxError;
    const auto status = channel->receive(&msg, timeoutMs, &rxError);
    if (status == Ipc::IpcChannel::ReceiveStatus::Timeout) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::Timeout,
            QStringLiteral("Timed out waiting for Welcome.")};
    }
    if (status != Ipc::IpcChannel::ReceiveStatus::Message || msg.descriptor.has_value()) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            rxError.isEmpty() ? QStringLiteral("Channel closed during handshake.") : rxError};
    }

    MessageType type{};
    if (!peekMessageType(msg.payload, &type)) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::InvalidMessage,
            QStringLiteral("Invalid handshake response header.")};
    }

    if (type == MessageType::Reject) {
        RejectMessage reject;
        channel->close();
        if (!decodeReject(msg.payload, &reject)) {
            return GraphicsPeerConnectResult{
                nullptr,
                GraphicsPeerRejectReason::InvalidMessage,
                QStringLiteral("Malformed Reject message.")};
        }
        return GraphicsPeerConnectResult{
            nullptr,
            reject.reason,
            QString::fromStdString(reject.detail)};
    }

    if (type != MessageType::Welcome) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::InvalidMessage,
            QStringLiteral("Unexpected handshake response message.")};
    }

    WelcomeMessage welcome;
    if (!decodeWelcome(msg.payload, &welcome)) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::InvalidMessage,
            QStringLiteral("Malformed Welcome message.")};
    }
    if (role == GraphicsPeerRole::Reader && !welcome.classes.empty()) {
        channel->close();
        return GraphicsPeerConnectResult{
            nullptr,
            GraphicsPeerRejectReason::InvalidMessage,
            QStringLiteral("Reader Welcome cannot include backing classes.")};
    }

    auto session = std::unique_ptr<GraphicsFramePlanePeerSession>(new GraphicsFramePlanePeerSession(
        welcome.peerId,
        welcome.epoch,
        role,
        welcome.domainId,
        std::move(welcome.classes),
        std::move(channel)));
    return GraphicsPeerConnectResult{std::move(session), GraphicsPeerRejectReason::None, {}};
}

} // namespace GraphicsFramePlane
