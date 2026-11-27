#include "frameplane/GraphicsFramePlaneHost.h"

#include "frameplane/GraphicsFramePlaneStorage.h"
#include "frameplane/GraphicsFrameWire.h"

#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace GraphicsFramePlane {

namespace {

// Receive slice of the I/O loop. close() and wakeDuplex() wake a blocked pumpDuplex at once, so this only bounds idle wakeups.
constexpr int kReceiveSliceMs = 60000;

[[nodiscard]] QString leaseErrorText(const GraphicsLeaseError error)
{
    return QStringLiteral("broker error %1").arg(static_cast<int>(error));
}

[[nodiscard]] QString failureText(const Ipc::IpcChannel::IpcFailure& failure)
{
    if (!failure.operation) return {};
    if (failure.nativeCode == 0U) return QString::fromLatin1(failure.operation);
    return QStringLiteral("%1 (%2)").arg(QString::fromLatin1(failure.operation)).arg(failure.nativeCode);
}

GraphicsPeerAcceptResult rejectAndClose(
    Ipc::IpcChannel* channel,
    const GraphicsPeerRejectReason reason,
    const QString& detail)
{
    if (channel != nullptr && !channel->isClosed()) {
        QString ignored;
        (void)channel->send(encodeReject(RejectMessage{reason, detail.toStdString()}), &ignored);
        channel->close();
    }
    return GraphicsPeerAcceptResult{nullptr, reason, detail};
}

} // namespace

// ---------------------------------------------------------------------------
// Shared host state
// ---------------------------------------------------------------------------

struct HostShared
{
    HostShared(GraphicsSharedBroker& brokerRef, GraphicsFramePlaneHostCallbacks callbacksIn)
        : broker(brokerRef)
        , callbacks(std::move(callbacksIn))
    {
    }

    [[nodiscard]] std::vector<std::shared_ptr<GraphicsFramePlaneHostSession>> snapshot() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return sessions;
    }

    /** Tells every peer that had the freed backing installed to drop its mapping. Runs on any thread, lock-free of the broker. */
    static void onBackingFreedThunk(void* ctx, GraphicsFreedBacking freed) noexcept;
    void onBackingFreed(const GraphicsFreedBacking& freed) const noexcept;

    GraphicsSharedBroker& broker;
    const GraphicsFramePlaneHostCallbacks callbacks;
    std::atomic<bool> stopping{false};
    mutable std::mutex mutex;
    std::vector<std::shared_ptr<GraphicsFramePlaneHostSession>> sessions;
};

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
// Host session
// ---------------------------------------------------------------------------

struct GraphicsFramePlaneHostSession::Impl
{
    Impl(std::shared_ptr<HostShared> sharedIn,
         const GraphicsPeerId peer,
         const GraphicsConnectionEpoch epochIn,
         const GraphicsPeerRole roleIn,
         std::vector<GraphicsBackingClass> classesIn,
         std::unique_ptr<Ipc::IpcChannel> channelIn,
         std::unique_ptr<GraphicsPeerProcess> processIn)
        : shared(std::move(sharedIn))
        , peerId(peer)
        , epoch(epochIn)
        , role(roleIn)
        , classes(std::move(classesIn))
        , channel(std::move(channelIn))
        , process(std::move(processIn))
    {
    }

    enum class GrantResult : std::uint8_t { Granted, Capacity, Failed };

    std::shared_ptr<HostShared> shared;
    const GraphicsPeerId peerId;
    const GraphicsConnectionEpoch epoch;
    const GraphicsPeerRole role;
    const std::vector<GraphicsBackingClass> classes;
    std::unique_ptr<Ipc::IpcChannel> channel;
    std::unique_ptr<GraphicsPeerProcess> process;

    std::thread ioThread;
    std::thread watcherThread;
    std::atomic<bool> localClose{false};
    std::atomic<bool> ended{false};
    std::atomic<bool> finished{false};
    std::atomic<bool> epochDead{false};

    // I/O thread only.
    bool endSet = false;
    GraphicsSessionEndReason endReason = GraphicsSessionEndReason::PeerClosed;
    GraphicsProtocolError protocolError = GraphicsProtocolError::None;
    QString endDetail;

    struct GrantRecord
    {
        GraphicsAllocationId allocationId = 0;
        std::uint32_t generation = 0;
        bool published = false;
    };
    std::unordered_map<GraphicsLeaseId, GrantRecord> grants; // producer; I/O thread only

    struct ReaderLease
    {
        GraphicsAllocationId allocationId = 0;
        std::uint32_t generation = 0;
    };
    std::mutex readerMutex; // readerLeases: producer I/O threads add, this session's I/O thread removes
    std::unordered_map<GraphicsLeaseId, ReaderLease> readerLeases;

    enum class OutboundCounter : std::uint8_t { None, Install, Grant, Frame, Retire };
    struct PendingOutbound
    {
        QByteArray payload;
        std::optional<Ipc::RegionDescriptor> descriptor;
        bool readOnlyDescriptor = false;
        OutboundCounter counter = OutboundCounter::None;
    };

    std::mutex outboxMutex;
    std::deque<PendingOutbound> outboundQueue;
    bool outboundClosed = false;

    std::atomic<std::uint64_t> statInstalls{0};
    std::atomic<std::uint64_t> statRetires{0};
    std::atomic<std::uint64_t> statGrants{0};
    std::atomic<std::uint64_t> statCreditRequests{0};
    std::atomic<std::uint64_t> statFrames{0};
    std::atomic<std::uint64_t> statReleases{0};

    ~Impl()
    {
        joinThreads();
    }

    void start()
    {
        watcherThread = std::thread([this] { watch(); });
        ioThread = std::thread([this] { run(); });
    }

    /** Closes the channel only; the process watcher keeps observing so a later exit still retires the epoch. */
    void requestClose() noexcept
    {
        localClose.store(true, std::memory_order_release);
        channel->close();
    }

    /** Closes the channel and stops waiting for the process (host shutdown). */
    void requestStop() noexcept
    {
        localClose.store(true, std::memory_order_release);
        channel->close();
        process->cancelWait();
    }

    void joinThreads() noexcept
    {
        if (ioThread.joinable()) {
            if (ioThread.get_id() == std::this_thread::get_id()) {
                ioThread.detach(); // last reference dropped on the session's own thread; cannot self-join
            } else {
                ioThread.join();
            }
        }
    }

    bool fail(const GraphicsSessionEndReason reason, const GraphicsProtocolError error, QString text = {})
    {
        if (!endSet) {
            endSet = true;
            endReason = reason;
            protocolError = error;
            endDetail = std::move(text);
        }
        return false;
    }

    bool protocolFail(const GraphicsProtocolError error, QString text = {})
    {
        return fail(GraphicsSessionEndReason::ProtocolError, error, std::move(text));
    }

    [[nodiscard]] GraphicsSessionEndReason closedReason() const
    {
        if (shared->stopping.load(std::memory_order_acquire)) return GraphicsSessionEndReason::Shutdown;
        if (localClose.load(std::memory_order_acquire)) return GraphicsSessionEndReason::LocalClose;
        return GraphicsSessionEndReason::PeerClosed;
    }

    void emitEvent(GraphicsSessionEvent event) const
    {
        if (shared->stopping.load(std::memory_order_acquire) || !shared->callbacks.onSessionEvent) return;
        event.peerId = peerId;
        event.epoch = epoch;
        event.role = role;
        shared->callbacks.onSessionEvent(event);
    }

    // -- Process watcher ----------------------------------------------------

    /** Blocks on the pinned process handle; on exit it wakes the I/O thread by closing the channel. */
    void watch()
    {
        if (process->waitForExit(-1)) {
            channel->close();
        }
    }

    void completeOutbound(const OutboundCounter counter) noexcept
    {
        switch (counter) {
        case OutboundCounter::None:
            break;
        case OutboundCounter::Install:
            statInstalls.fetch_add(1U, std::memory_order_relaxed);
            break;
        case OutboundCounter::Grant:
            statGrants.fetch_add(1U, std::memory_order_relaxed);
            break;
        case OutboundCounter::Frame:
            statFrames.fetch_add(1U, std::memory_order_relaxed);
            break;
        case OutboundCounter::Retire:
            statRetires.fetch_add(1U, std::memory_order_relaxed);
            break;
        }
    }

    bool enqueueOutbound(PendingOutbound item)
    {
        {
            std::lock_guard<std::mutex> lock(outboxMutex);
            if (outboundClosed || ended.load(std::memory_order_acquire)) return false;
            outboundQueue.push_back(std::move(item));
        }
        channel->wakeDuplex();
        return true;
    }

    bool enqueueOutboundBatch(std::vector<PendingOutbound>& items)
    {
        if (items.empty()) return true;
        {
            std::lock_guard<std::mutex> lock(outboxMutex);
            if (outboundClosed || ended.load(std::memory_order_acquire)) return false;
            for (PendingOutbound& item : items) {
                outboundQueue.push_back(std::move(item));
            }
        }
        channel->wakeDuplex();
        return true;
    }

    // -- I/O loop -------------------------------------------------------------

    void run()
    {
        QString duplexError;
        if (!channel->beginDuplex(&duplexError)) {
            const GraphicsSessionEndReason reason = channel->isClosed()
                ? closedReason()
                : GraphicsSessionEndReason::ChannelError;
            (void)fail(reason, GraphicsProtocolError::None, duplexError);
            closeOutboxAndDiscard();
            finish();
            return;
        }

        Ipc::IpcChannel::TxCursor activeTx;
        std::optional<PendingOutbound> inFlight;
        bool running = (role != GraphicsPeerRole::Producer) || preGrant();

        while (running) {
            if (!inFlight) {
                {
                    std::lock_guard<std::mutex> lock(outboxMutex);
                    if (!outboundQueue.empty()) {
                        inFlight = std::move(outboundQueue.front());
                        outboundQueue.pop_front();
                    }
                }
                if (inFlight) {
                    activeTx.reset();
                    activeTx.slices[0] = Ipc::IpcChannel::TxSlice{
                        inFlight->payload.constData(),
                        static_cast<std::size_t>(inFlight->payload.size())};
                    activeTx.sliceCount = 1U;
                    if (inFlight->descriptor.has_value()) {
                        activeTx.descriptor = std::move(*inFlight->descriptor);
                        activeTx.readOnlyDescriptor = inFlight->readOnlyDescriptor;
                    }
                }
            }

            Ipc::IpcChannel::RxFrameView rx{};
            Ipc::IpcChannel::IpcFailure failure{};
            const auto events = channel->pumpDuplex(
                inFlight.has_value() ? &activeTx : nullptr, &rx, {kReceiveSliceMs}, &failure);

            if (events.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
                if (inFlight) {
                    completeOutbound(inFlight->counter);
                    inFlight.reset();
                    activeTx.reset();
                }
            }
            if (events.testFlag(Ipc::IpcChannel::DuplexEvent::ReadComplete)) {
                running = handleMessage(rx);
            }
            if (running && events.testFlag(Ipc::IpcChannel::DuplexEvent::Closed)) {
                running = fail(closedReason(), GraphicsProtocolError::None, failureText(failure));
            }
            if (running && events.testFlag(Ipc::IpcChannel::DuplexEvent::Error)) {
                running = fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None, failureText(failure));
            }
        }

        inFlight.reset();
        activeTx.reset();
        closeOutboxAndDiscard();
        finish();
    }

    void closeOutboxAndDiscard() noexcept
    {
        std::deque<PendingOutbound> dropped;
        {
            std::lock_guard<std::mutex> lock(outboxMutex);
            outboundClosed = true;
            dropped.swap(outboundQueue);
        }
        dropped.clear();
    }

    bool handleMessage(Ipc::IpcChannel::RxFrameView& rx)
    {
        if (rx.descriptor.has_value()) {
            rx.descriptor.reset();
            return protocolFail(GraphicsProtocolError::UnsolicitedDescriptor, QStringLiteral("The peer attached a region descriptor."));
        }
        const QByteArray payload = QByteArray::fromRawData(rx.data, rx.size);
        MessageType type{};
        switch (peekMessageHeader(payload, &type)) {
        case MessageHeaderStatus::Ok:
            break;
        case MessageHeaderStatus::UnknownType:
            return protocolFail(GraphicsProtocolError::UnknownMessageType, QStringLiteral("Unknown message type."));
        case MessageHeaderStatus::Truncated:
        case MessageHeaderStatus::BadFlags:
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed message header."));
        }

        if (type == MessageType::Goodbye) {
            if (!decodeGoodbye(payload)) {
                return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed Goodbye."));
            }
            return fail(GraphicsSessionEndReason::CleanGoodbye, GraphicsProtocolError::None);
        }
        if (type == MessageType::Release) return handleRelease(payload);
        if (role == GraphicsPeerRole::Producer) {
            if (type == MessageType::CreditRequest) return handleCreditRequest(payload);
            if (type == MessageType::Publish) return handlePublish(payload);
        }
        return protocolFail(GraphicsProtocolError::UnexpectedMessage,
            QStringLiteral("Message type %1 is not valid here.").arg(static_cast<int>(type)));
    }

    // -- Producer: grants ------------------------------------------------------

    [[nodiscard]] bool preGrant()
    {
        for (const GraphicsBackingClass& cls : classes) {
            for (std::size_t slot = 0; slot < cls.slotCount; ++slot) {
                const GrantResult result = grantOne(cls.bytes, cls.alignment);
                if (result == GrantResult::Failed) return false;
                if (result == GrantResult::Capacity) break;
            }
        }
        return true;
    }

    /** Grants one credit; Install precedes the Grant that first names a backing. */
    GrantResult grantOne(const std::size_t bytes, const std::size_t alignment)
    {
        auto granted = shared->broker.grantWriter(peerId, epoch, bytes, alignment);
        if (!granted) {
            const GraphicsLeaseError error = granted.error();
            if (error == GraphicsLeaseError::Disconnected || error == GraphicsLeaseError::WrongEpoch
                || error == GraphicsLeaseError::WrongPeer) {
                fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None, leaseErrorText(error));
                return GrantResult::Failed;
            }
            return GrantResult::Capacity; // no capacity now, or no class fits: the peer simply stays empty
        }
        const GraphicsWriterGrant grant = granted.value();
        grants.emplace(grant.leaseId, GrantRecord{grant.allocationId, grant.generation, false});

        std::vector<PendingOutbound> batch;
        batch.reserve(grant.needsInstall ? 2U : 1U);
        if (grant.needsInstall) {
            auto descriptor = shared->broker.exportWritableDescriptor(grant.leaseId, grant.generation, peerId, epoch);
            if (!descriptor) {
                fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None, leaseErrorText(descriptor.error()));
                return GrantResult::Failed;
            }
            const InstallMessage install{
                grant.allocationId, grant.mappedBytes, grant.payloadOffset, grant.classBytes, grant.alignment};
            PendingOutbound installOut;
            installOut.payload = encodeInstall(install);
            installOut.descriptor = std::move(descriptor).value();
            installOut.readOnlyDescriptor = false;
            installOut.counter = OutboundCounter::Install;
            batch.push_back(std::move(installOut));
        }
        const GrantMessage message{
            grant.allocationId, grant.leaseId, grant.generation, grant.classBytes, grant.alignment,
            grant.mappedBytes, grant.payloadOffset};
        PendingOutbound grantOut;
        grantOut.payload = encodeGrant(message);
        grantOut.counter = OutboundCounter::Grant;
        batch.push_back(std::move(grantOut));
        if (!enqueueOutboundBatch(batch)) {
            fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None, QStringLiteral("Outbox closed."));
            return GrantResult::Failed;
        }
        return GrantResult::Granted;
    }

    bool handleCreditRequest(const QByteArray& payload)
    {
        CreditRequestMessage request;
        if (!decodeCreditRequest(payload, &request)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed CreditRequest."));
        }
        statCreditRequests.fetch_add(1U, std::memory_order_relaxed);
        constexpr auto kMax = static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)());
        if (request.requestedBytes > kMax || request.alignment > kMax) return true; // no class can fit it
        return grantOne(static_cast<std::size_t>(request.requestedBytes), static_cast<std::size_t>(request.alignment))
            != GrantResult::Failed;
    }

    // -- Producer: publish -----------------------------------------------------

    bool handlePublish(const QByteArray& payload)
    {
        PublishMessage publish;
        if (!decodePublish(payload, &publish)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed Publish."));
        }
        statFrames.fetch_add(1U, std::memory_order_relaxed);

        // Every lease must be one this session was granted, unpublished, with the granted allocation and
        // generation. Nothing is published until all of them check out.
        std::unordered_set<GraphicsLeaseId> seen;
        for (const GraphicsSubmittedLease& lease : publish.leases) {
            if (!seen.insert(lease.leaseId).second) {
                return protocolFail(GraphicsProtocolError::DuplicateLease, QStringLiteral("Lease %1 appears twice.").arg(lease.leaseId));
            }
            const auto it = grants.find(lease.leaseId);
            if (it == grants.end()) {
                return protocolFail(GraphicsProtocolError::UnknownLease,
                    QStringLiteral("Lease %1 was not granted to this session.").arg(lease.leaseId));
            }
            if (it->second.published || it->second.allocationId != lease.allocationId
                || it->second.generation != lease.generation) {
                return protocolFail(GraphicsProtocolError::LeaseMismatch,
                    QStringLiteral("Lease %1 does not match its grant.").arg(lease.leaseId));
            }
        }
        for (const GraphicsSubmittedLease& lease : publish.leases) {
            const auto result = shared->broker.publish(lease.leaseId, lease.generation, peerId, epoch);
            if (!result) {
                return protocolFail(GraphicsProtocolError::PublishRejected, leaseErrorText(result.error()));
            }
            grants[lease.leaseId].published = true;
        }

        std::vector<GraphicsAllocationRef> views;
        views.reserve(publish.leases.size());
        for (const GraphicsSubmittedLease& lease : publish.leases) {
            auto view = shared->broker.createLocalReaderView(lease.allocationId, lease.generation);
            if (!view) {
                return protocolFail(GraphicsProtocolError::FrameDecodeFailed,
                    QStringLiteral("No local view for lease %1: %2").arg(lease.leaseId).arg(leaseErrorText(view.error())));
            }
            views.push_back(std::move(view).value());
        }
        LeaseViewImporter importer(std::move(views));
        GraphicsFrameWire::WireReader reader(
            publish.frameBody.constData(), static_cast<std::size_t>(publish.frameBody.size()));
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

        GraphicsFrame frame = std::move(decoded).value();
        if (!shared->stopping.load(std::memory_order_acquire) && shared->callbacks.onFrame) {
            shared->callbacks.onFrame(peerId, epoch, std::move(frame));
        }
        fanOutToReaders(publish.leases, publish.frameBody);
        return true;
    }

    void fanOutToReaders(const std::vector<GraphicsSubmittedLease>& leases, const QByteArray& body) const
    {
        for (const auto& other : shared->snapshot()) {
            Impl& reader = *other->m_impl;
            if (reader.role == GraphicsPeerRole::Reader && !reader.ended.load(std::memory_order_acquire)) {
                reader.sendFrame(leases, body);
            }
        }
    }

    // -- Reader: frames ----------------------------------------------------------

    /** Shares each backing with this reader and sends one Frame; any step that fails rolls the shares back. */
    void sendFrame(const std::vector<GraphicsSubmittedLease>& leases, const QByteArray& body)
    {
        FrameMessage frame;
        frame.frameBody = body;
        std::vector<GraphicsReaderLease> shareLeases;
        const auto rollback = [&] {
            for (const GraphicsReaderLease& lease : shareLeases) {
                {
                    std::lock_guard<std::mutex> lock(readerMutex);
                    readerLeases.erase(lease.leaseId);
                }
                (void)shared->broker.releaseLease(lease.leaseId, lease.generation, peerId, epoch);
            }
        };

        std::vector<PendingOutbound> batch;
        batch.reserve(leases.size() + 1U);
        for (const GraphicsSubmittedLease& lease : leases) {
            auto shareResult = shared->broker.share(lease.allocationId, lease.generation, peerId, epoch);
            if (!shareResult) {
                rollback();
                return;
            }
            const GraphicsReaderLease readerLease = shareResult.value();
            {
                std::lock_guard<std::mutex> lock(readerMutex);
                readerLeases.emplace(readerLease.leaseId, ReaderLease{readerLease.allocationId, readerLease.generation});
            }
            shareLeases.push_back(readerLease);
            if (readerLease.needsInstall) {
                auto descriptor = shared->broker.exportReadOnlyDescriptor(readerLease.allocationId, readerLease.generation);
                if (!descriptor) {
                    rollback();
                    return;
                }
                const InstallMessage install{
                    readerLease.allocationId, readerLease.mappedBytes, readerLease.payloadOffset,
                    readerLease.payloadCapacity, readerLease.alignment};
                PendingOutbound installOut;
                installOut.payload = encodeInstall(install);
                installOut.descriptor = std::move(descriptor).value();
                installOut.readOnlyDescriptor = true;
                installOut.counter = OutboundCounter::Install;
                batch.push_back(std::move(installOut));
            }
            frame.readerLeases.push_back(FrameLeaseEntry{
                readerLease.allocationId, readerLease.leaseId, readerLease.generation, readerLease.mappedBytes,
                readerLease.payloadOffset, readerLease.payloadCapacity, readerLease.alignment});
        }
        PendingOutbound frameOut;
        frameOut.payload = encodeFrame(frame);
        frameOut.counter = OutboundCounter::Frame;
        batch.push_back(std::move(frameOut));
        if (!enqueueOutboundBatch(batch)) {
            rollback();
        }
    }

    // -- Release -------------------------------------------------------------------

    bool handleRelease(const QByteArray& payload)
    {
        ReleaseMessage release;
        if (!decodeRelease(payload, &release)) {
            return protocolFail(GraphicsProtocolError::MalformedMessage, QStringLiteral("Malformed Release."));
        }
        statReleases.fetch_add(1U, std::memory_order_relaxed);

        if (role == GraphicsPeerRole::Producer) {
            const auto it = grants.find(release.leaseId);
            if (it == grants.end()) {
                return protocolFail(GraphicsProtocolError::UnknownLease, QStringLiteral("Lease %1 is not held.").arg(release.leaseId));
            }
            if (it->second.generation != release.generation) {
                return protocolFail(GraphicsProtocolError::LeaseMismatch, QStringLiteral("Lease %1 has another generation.").arg(release.leaseId));
            }
            grants.erase(it);
        } else {
            std::lock_guard<std::mutex> lock(readerMutex);
            const auto it = readerLeases.find(release.leaseId);
            if (it == readerLeases.end()) {
                return protocolFail(GraphicsProtocolError::UnknownLease, QStringLiteral("Lease %1 is not held.").arg(release.leaseId));
            }
            if (it->second.generation != release.generation) {
                return protocolFail(GraphicsProtocolError::LeaseMismatch, QStringLiteral("Lease %1 has another generation.").arg(release.leaseId));
            }
            readerLeases.erase(it);
        }
        const auto result = shared->broker.releaseLease(release.leaseId, release.generation, peerId, epoch);
        if (!result) {
            return protocolFail(GraphicsProtocolError::ReleaseRejected, leaseErrorText(result.error()));
        }
        return true;
    }

    // -- Retire ------------------------------------------------------------------------

    void sendRetire(const GraphicsAllocationId allocationId)
    {
        if (ended.load(std::memory_order_acquire)) return;
        PendingOutbound item;
        item.payload = encodeRetire(RetireMessage{allocationId});
        item.counter = OutboundCounter::Retire;
        (void)enqueueOutbound(std::move(item));
    }

    // -- End of session --------------------------------------------------------------------

    void finish()
    {
        channel->close();

        bool clean = false;
        if (endReason == GraphicsSessionEndReason::CleanGoodbye && endSet) {
            const auto closed = shared->broker.closeEpoch(peerId, epoch);
            if (closed) {
                clean = true;
            } else {
                endReason = GraphicsSessionEndReason::LeftoverLeases;
                endDetail = leaseErrorText(closed.error());
            }
        }
        if (!endSet) {
            endReason = closedReason();
        }
        if (!clean) {
            // EOF alone proves nothing: backings stay charged and quarantined until the process is proven dead.
            (void)shared->broker.markEpochDisconnectedUncertain(peerId, epoch);
        }
        {
            std::lock_guard<std::mutex> lock(readerMutex);
            readerLeases.clear();
        }
        grants.clear();
        ended.store(true, std::memory_order_release);

        GraphicsSessionEvent event;
        event.kind = GraphicsSessionEvent::Kind::Ended;
        event.reason = endReason;
        event.protocolError = protocolError;
        event.detail = endDetail;
        emitEvent(std::move(event));

        if (clean) {
            process->cancelWait(); // nothing left to prove; let the watcher return
        }
        if (watcherThread.joinable()) {
            watcherThread.join(); // returns when the process exits or the wait is cancelled; no polling
        }
        if (!clean && process->hasExited()) {
            if (const auto proof = process->buildDeadEpochProof()) {
                if (shared->broker.declareEpochDead(peerId, epoch, *proof)) {
                    epochDead.store(true, std::memory_order_release);
                    GraphicsSessionEvent dead;
                    dead.kind = GraphicsSessionEvent::Kind::EpochDead;
                    dead.reason = endReason;
                    dead.protocolError = protocolError;
                    const auto status = process->exitStatus();
                    dead.exitCodeKnown = status && status->exitCode.has_value();
                    dead.exitCode = dead.exitCodeKnown ? *status->exitCode : 0;
                    emitEvent(std::move(dead));
                }
            }
        }
        finished.store(true, std::memory_order_release);
    }
};

GraphicsFramePlaneHostSession::GraphicsFramePlaneHostSession(std::unique_ptr<Impl> impl) noexcept
    : m_impl(std::move(impl))
{
}

GraphicsFramePlaneHostSession::~GraphicsFramePlaneHostSession()
{
    if (m_impl) {
        m_impl->requestStop();
        m_impl->joinThreads();
    }
}

GraphicsPeerId GraphicsFramePlaneHostSession::peerId() const noexcept { return m_impl->peerId; }
GraphicsConnectionEpoch GraphicsFramePlaneHostSession::epoch() const noexcept { return m_impl->epoch; }
GraphicsPeerRole GraphicsFramePlaneHostSession::role() const noexcept { return m_impl->role; }
const GraphicsPeerProcess& GraphicsFramePlaneHostSession::peerProcess() const noexcept { return *m_impl->process; }
bool GraphicsFramePlaneHostSession::hasEnded() const noexcept { return m_impl->ended.load(std::memory_order_acquire); }
bool GraphicsFramePlaneHostSession::isEpochDead() const noexcept { return m_impl->epochDead.load(std::memory_order_acquire); }
void GraphicsFramePlaneHostSession::close() noexcept { m_impl->requestClose(); }

GraphicsFramePlaneStats GraphicsFramePlaneHostSession::stats() const
{
    GraphicsFramePlaneStats stats;
    stats.installs = m_impl->statInstalls.load(std::memory_order_relaxed);
    stats.retires = m_impl->statRetires.load(std::memory_order_relaxed);
    stats.grants = m_impl->statGrants.load(std::memory_order_relaxed);
    stats.creditRequests = m_impl->statCreditRequests.load(std::memory_order_relaxed);
    stats.frames = m_impl->statFrames.load(std::memory_order_relaxed);
    stats.releases = m_impl->statReleases.load(std::memory_order_relaxed);
    return stats;
}

void HostShared::onBackingFreedThunk(void* const ctx, const GraphicsFreedBacking freed) noexcept
{
    static_cast<HostShared*>(ctx)->onBackingFreed(freed);
}

void HostShared::onBackingFreed(const GraphicsFreedBacking& freed) const noexcept
{
    if (stopping.load(std::memory_order_acquire) || freed.peerId == 0U || freed.epoch == 0U) return;
    const auto live = snapshot();
    for (const auto& session : live) {
        GraphicsFramePlaneHostSession::Impl& impl = *session->m_impl;
        if (impl.peerId == freed.peerId && impl.epoch == freed.epoch) {
            impl.sendRetire(freed.allocationId);
        }
    }
}

// ---------------------------------------------------------------------------
// GraphicsFramePlaneHost
// ---------------------------------------------------------------------------

GraphicsBrokerResult<std::unique_ptr<GraphicsFramePlaneHost>> GraphicsFramePlaneHost::create(
    GraphicsSharedBroker& broker,
    GraphicsFramePlaneHostCallbacks callbacks,
    QString* error)
{
    auto shared = std::make_shared<HostShared>(broker, std::move(callbacks));
    auto registered = broker.setBackingFreedCallback(GraphicsSharedBroker::BackingFreedCallback{
        shared,
        &HostShared::onBackingFreedThunk});
    if (!registered) {
        if (error) {
            *error = (registered.error() == GraphicsLeaseError::CallbackAlreadySet)
                ? QStringLiteral("Broker already has a backing-freed callback registered.")
                : QStringLiteral("Broker rejected backing-freed callback registration (%1).")
                      .arg(static_cast<int>(registered.error()));
        }
        return registered.error();
    }
    return std::unique_ptr<GraphicsFramePlaneHost>(
        new GraphicsFramePlaneHost(broker, std::move(shared), std::move(registered).value()));
}

GraphicsFramePlaneHost::GraphicsFramePlaneHost(
    GraphicsSharedBroker& broker,
    std::shared_ptr<HostShared> shared,
    GraphicsSharedBroker::BackingFreedRegistration freedRegistration) noexcept
    : m_broker(broker)
    , m_shared(std::move(shared))
    , m_freedRegistration(std::move(freedRegistration))
{
}

GraphicsFramePlaneHost::~GraphicsFramePlaneHost()
{
    shutdown();
}

std::size_t GraphicsFramePlaneHost::sessionCount() const
{
    std::lock_guard<std::mutex> lock(m_shared->mutex);
    return m_shared->sessions.size();
}

void GraphicsFramePlaneHost::shutdown() noexcept
{
    if (!m_shared) return;
    m_shared->stopping.store(true, std::memory_order_release);
    m_freedRegistration.unregister();
    const auto sessions = m_shared->snapshot();
    for (const auto& session : sessions) {
        session->m_impl->requestStop();
    }
    for (const auto& session : sessions) {
        session->m_impl->joinThreads();
    }
    std::lock_guard<std::mutex> lock(m_shared->mutex);
    m_shared->sessions.clear();
}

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
        std::move(channel), peerId, GraphicsPeerRole::Producer, &producer, std::move(classes), nonce));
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
        std::move(channel), peerId, GraphicsPeerRole::Reader, nullptr, {}, nonce));
}

GraphicsPeerAcceptResult GraphicsFramePlaneHost::accept(
    GraphicsPeerInvitation& invitation,
    const std::uint64_t expectedPid,
    const int timeoutMs)
{
    if (invitation.m_consumed || !invitation.m_channel) {
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::InvitationConsumed,
            QStringLiteral("Invitation has already been consumed.")};
    }
    if (expectedPid == 0U) {
        invitation.consume();
        auto channel = std::move(invitation.m_channel);
        return rejectAndClose(
            channel.get(),
            GraphicsPeerRejectReason::ProcessIdMismatch,
            QStringLiteral("Expected peer process id cannot be zero."));
    }

    QString waitError;
    if (!invitation.m_channel->waitForPeer(static_cast<qint64>(expectedPid), timeoutMs, &waitError)) {
        invitation.consume();
        invitation.m_channel->close();
        invitation.m_channel.reset();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            waitError.isEmpty() ? QStringLiteral("Peer failed to connect.") : waitError};
    }

    QString pinError;
    auto pinned = GraphicsPeerProcess::pin(expectedPid, &pinError);
    if (!pinned) {
        invitation.consume();
        invitation.m_channel->close();
        invitation.m_channel.reset();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            pinError.isEmpty() ? QStringLiteral("Failed to pin peer process.") : pinError};
    }
    return handshake(invitation, std::move(pinned).value(), timeoutMs);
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
        auto channel = std::move(invitation.m_channel);
        return rejectAndClose(
            channel.get(),
            GraphicsPeerRejectReason::ProcessIdMismatch,
            QStringLiteral("Pinned peer process is invalid."));
    }

    QString waitError;
    if (!invitation.m_channel->waitForPeer(static_cast<qint64>(pinnedProcess->osProcessId()), timeoutMs, &waitError)) {
        invitation.consume();
        invitation.m_channel->close();
        invitation.m_channel.reset();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            waitError.isEmpty() ? QStringLiteral("Peer failed to connect.") : waitError};
    }
    return handshake(invitation, std::move(pinnedProcess), timeoutMs);
}

GraphicsPeerAcceptResult GraphicsFramePlaneHost::handshake(
    GraphicsPeerInvitation& invitation,
    std::unique_ptr<GraphicsPeerProcess> pinnedProcess,
    const int timeoutMs)
{
    // Finished sessions are pruned here, on a caller thread, so a join never runs on a session thread.
    {
        std::vector<std::shared_ptr<GraphicsFramePlaneHostSession>> finishedSessions;
        {
            std::lock_guard<std::mutex> lock(m_shared->mutex);
            auto& sessions = m_shared->sessions;
            for (auto it = sessions.begin(); it != sessions.end();) {
                if ((*it)->m_impl->finished.load(std::memory_order_acquire)) {
                    finishedSessions.push_back(std::move(*it));
                    it = sessions.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (const auto& session : finishedSessions) {
            session->m_impl->joinThreads();
        }
    }

    std::unique_ptr<Ipc::IpcChannel> channel = std::move(invitation.m_channel);

    Ipc::IpcChannel::Message message;
    QString rxError;
    const auto rxStatus = channel->receive(&message, timeoutMs, &rxError);
    if (rxStatus == Ipc::IpcChannel::ReceiveStatus::Timeout) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::Timeout, QStringLiteral("Timed out waiting for Hello."));
    }
    if (rxStatus != Ipc::IpcChannel::ReceiveStatus::Message) {
        invitation.consume();
        channel->close();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            rxError.isEmpty() ? QStringLiteral("Channel closed before Hello.") : rxError};
    }
    if (message.descriptor.has_value()) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::InvalidMessage,
            QStringLiteral("Hello cannot attach a region descriptor."));
    }

    HelloMessage hello;
    if (!decodeHello(message.payload, &hello)) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::InvalidMessage, QStringLiteral("Invalid Hello message."));
    }
    if (hello.magic != kProtocolMagic) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BadMagic, QStringLiteral("Hello magic does not match."));
    }
    if (hello.protocolVersion != kProtocolVersion) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::VersionMismatch, QStringLiteral("Unsupported protocol version."));
    }
    if (!constantTimeEqual16(hello.nonce, invitation.m_nonce)) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BadNonce, QStringLiteral("Nonce verification failed."));
    }
    if (hello.role != invitation.m_role) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::RoleMismatch, QStringLiteral("Peer role does not match invitation."));
    }
    if (hello.osProcessId != pinnedProcess->osProcessId()) {
        invitation.consume();
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::ProcessIdMismatch,
            QStringLiteral("Hello process id does not match pinned peer process."));
    }

    // Single-use nonce consumed before epoch allocation and broker registration.
    invitation.consume();

    const auto epochRes = m_broker.allocateEpoch();
    if (!epochRes) {
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BrokerRejected,
            QStringLiteral("Broker rejected epoch allocation (%1).").arg(static_cast<int>(epochRes.error())));
    }
    const GraphicsConnectionEpoch epoch = epochRes.value();
    GraphicsBrokerResult<void> registered(GraphicsLeaseError::InvalidInput);
    if (invitation.m_role == GraphicsPeerRole::Producer) {
        if (!invitation.m_producer) {
            return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BrokerRejected, QStringLiteral("Producer handle is null."));
        }
        registered = m_broker.registerPeer(invitation.m_peerId, epoch, *invitation.m_producer, invitation.m_classes);
    } else {
        registered = m_broker.registerReaderPeer(invitation.m_peerId, epoch);
    }
    if (!registered) {
        return rejectAndClose(channel.get(), GraphicsPeerRejectReason::BrokerRejected,
            QStringLiteral("Broker rejected peer registration (%1).").arg(static_cast<int>(registered.error())));
    }

    WelcomeMessage welcome;
    welcome.peerId = invitation.m_peerId;
    welcome.epoch = epoch;
    welcome.domainId = epoch; // nonzero, and unique per session
    if (invitation.m_role == GraphicsPeerRole::Producer) {
        welcome.classes = invitation.m_classes;
    }

    QString sendError;
    if (!channel->send(encodeWelcome(welcome), &sendError)) {
        (void)m_broker.markEpochDisconnectedUncertain(invitation.m_peerId, epoch);
        if (const auto proof = pinnedProcess->buildDeadEpochProof()) {
            (void)m_broker.declareEpochDead(invitation.m_peerId, epoch, *proof);
        }
        channel->close();
        return GraphicsPeerAcceptResult{
            nullptr,
            GraphicsPeerRejectReason::ChannelError,
            sendError.isEmpty() ? QStringLiteral("Failed to send Welcome.") : sendError};
    }

    auto impl = std::make_unique<GraphicsFramePlaneHostSession::Impl>(
        m_shared, invitation.m_peerId, epoch, invitation.m_role, std::move(welcome.classes),
        std::move(channel), std::move(pinnedProcess));
    std::shared_ptr<GraphicsFramePlaneHostSession> session(new GraphicsFramePlaneHostSession(std::move(impl)));
    {
        std::lock_guard<std::mutex> lock(m_shared->mutex);
        m_shared->sessions.push_back(session);
    }
    session->m_impl->start();
    return GraphicsPeerAcceptResult{std::move(session), GraphicsPeerRejectReason::None, {}};
}

} // namespace GraphicsFramePlane
