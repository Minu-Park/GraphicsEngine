#include "frameplane/GraphicsFramePlaneHost.h"

#include "frameplane/GraphicsFramePlaneOutbox.h"
#include "frameplane/GraphicsFramePlaneStorage.h"
#include "backend/GraphicsFramePlaneTestProbe.h"
#include "frameplane/GraphicsFrameWire.h"

#include <QDebug>
#include <QScopeGuard>

#include <algorithm>
#include <array>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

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
    using SessionList = std::vector<std::shared_ptr<GraphicsFramePlaneHostSession>>;

    HostShared(GraphicsSharedBroker& brokerRef, GraphicsFramePlaneHostCallbacks callbacksIn)
        : broker(brokerRef)
        , callbacks(std::move(callbacksIn))
    {
    }

    [[nodiscard]] std::shared_ptr<const SessionList> roster() const noexcept
    {
        FRAMEPLANE_TEST_PROBE(Roster);
        return std::atomic_load_explicit(&m_roster, std::memory_order_acquire);
    }

    /** Tells every peer that had the freed backing installed to drop its mapping. Runs on any thread, lock-free of the broker. */
    static void onBackingFreedThunk(void* ctx, GraphicsFreedBacking freed) noexcept;
    void onBackingFreed(const GraphicsFreedBacking& freed) const noexcept;

    GraphicsSharedBroker& broker;
    const GraphicsFramePlaneHostCallbacks callbacks;
    std::atomic<bool> stopping{false};
    mutable std::mutex mutex;
    const std::shared_ptr<const SessionList> emptyRoster = std::make_shared<const SessionList>();
    std::shared_ptr<const SessionList> m_roster = emptyRoster;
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
        outbox.setHooks(Outbox::Hooks{&Impl::wakeThunk, this});
        if (role == GraphicsPeerRole::Producer) {
            std::size_t slotSum = 0U;
            for (const GraphicsBackingClass& cls : classes) {
                if (cls.slotCount > GraphicsFrameWire::kMaxStorageRefs - slotSum) {
                    slotSum = GraphicsFrameWire::kMaxStorageRefs;
                    break;
                }
                slotSum += cls.slotCount;
            }
            publishScratchCap = slotSum;
            publishViewsScratch.reserve(publishScratchCap);
            if (publishScratchCap > 3U) {
                std::size_t tableCap = 16U;
                while (tableCap < publishScratchCap * 2U) {
                    tableCap <<= 1U;
                }
                publishSeenKeys.assign(tableCap, 0U);
                publishSeenStamps.assign(tableCap, 0U);
            }
        }
    }

    enum class GrantResult : std::uint8_t { Granted, Capacity, Failed };
    enum class InstallPhase : std::uint8_t { ColdPrepared = 0, Installed = 1, RetireQueued = 2, Retired = 3 };

    static void wakeThunk(void* const ctx) noexcept
    {
        static_cast<Impl*>(ctx)->channel->wakeDuplex();
    }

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

    struct ReaderLease final
    {
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        bool active = false;
        QByteArray encodedFrame;
        OutboundLink frameLink;
    };


    using ReaderLeaseIndex = std::unordered_map<GraphicsLeaseId, ReaderLease*>;

    struct InstalledBacking final
    {
        GraphicsAllocationId allocationId = 0;
        InstallPhase phase = InstallPhase::ColdPrepared;
        std::size_t activeDependents = 0;
        std::optional<Ipc::RegionDescriptor> descriptor;
        bool readOnlyDescriptor = false;
        std::uint64_t mappedBytes = 0;
        std::uint64_t payloadOffset = 0;
        std::uint64_t payloadCapacity = 0;
        std::uint64_t alignment = 0;
        OutboundLink installLink;
        OutboundLink retireLink;
        // One live reader lease per backing in the frame-plane path: the broker's
        // findIdleReusableBackingLocked requires Idle, reached when the arena's
        // retireOrFree emits BecameIdle and applyArenaEventLocked handles it after
        // holders drop. handlePublish rejects re-publication of a grant and
        // fanOutToReaders shares each submitted lease once per reader.
        ReaderLease readerSlot;
        ReaderLeaseIndex::node_type readerNode;
    };

    struct GrantRecord final
    {
        GraphicsAllocationId allocationId = 0;
        GraphicsLeaseId leaseId = 0;
        std::uint32_t generation = 0;
        std::uint64_t classBytes = 0;
        std::uint64_t alignment = 0;
        std::uint64_t mappedBytes = 0;
        std::uint64_t payloadOffset = 0;
        bool published = false;
        OutboundLink grantLink;
    };

    // Lock order: transactionMutex -> installedMutex -> readerMutex -> outbox.mutex(). Never call broker inside locks.
    std::mutex transactionMutex;
    std::mutex installedMutex;
    std::unordered_map<GraphicsAllocationId, std::unique_ptr<InstalledBacking>> installed;
    std::unordered_map<GraphicsLeaseId, std::unique_ptr<GrantRecord>> grants; // producer; I/O thread writes, teardown drains
    std::mutex readerMutex; // readerLeases: producer I/O threads add, this session's I/O thread removes
    ReaderLeaseIndex readerLeases;

    // Producer I/O thread publish scratch (sized once at setup).
    std::size_t publishScratchCap = 0;
    std::vector<GraphicsAllocationRef> publishViewsScratch;
    std::vector<GraphicsLeaseId> publishSeenKeys;
    std::vector<std::uint32_t> publishSeenStamps;
    std::uint32_t publishStamp = 0;

    Outbox outbox;
    std::size_t activeRetireQueued = 0;
    std::array<char, kMaxControlWireBytes> controlTxBuffer{};

    std::atomic<std::uint64_t> statInstalls{0};
    std::atomic<std::uint64_t> statRetires{0};
    std::atomic<std::size_t> statRetireHighWater{0};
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

    void armStartedLink(OutboundLink& link, Ipc::IpcChannel::TxCursor& tx)
    {
        tx.reset();
        switch (link.kind) {
        case OutboundKind::HostInstall: {
            auto* const backing = static_cast<InstalledBacking*>(link.record);
            Ipc::RegionDescriptor desc;
            bool readOnly = false;
            std::uint64_t allocId = 0;
            std::uint64_t mapped = 0;
            std::uint64_t offset = 0;
            std::uint64_t capacity = 0;
            std::uint64_t align = 0;
            {
                std::lock_guard<std::mutex> lock(installedMutex);
                allocId = backing->allocationId;
                mapped = backing->mappedBytes;
                offset = backing->payloadOffset;
                capacity = backing->payloadCapacity;
                align = backing->alignment;
                readOnly = backing->readOnlyDescriptor;
                if (backing->descriptor.has_value()) {
                    desc = std::move(*backing->descriptor);
                    backing->descriptor.reset();
                }
            }
            const std::size_t wireBytes = encodeInstallInline(
                controlTxBuffer.data(), allocId, mapped, offset, capacity, align);
            tx.slices[0] = Ipc::IpcChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            if (desc.valid()) {
                tx.descriptor = std::move(desc);
                tx.readOnlyDescriptor = readOnly;
            }
            break;
        }
        case OutboundKind::HostGrant: {
            auto* const rec = static_cast<GrantRecord*>(link.record);
            const std::size_t wireBytes = encodeGrantInline(
                controlTxBuffer.data(), rec->allocationId, rec->leaseId, rec->generation,
                rec->classBytes, rec->alignment, rec->mappedBytes, rec->payloadOffset);
            tx.slices[0] = Ipc::IpcChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::HostFrame: {
            auto* const lease = static_cast<ReaderLease*>(link.record);
            tx.slices[0] = Ipc::IpcChannel::TxSlice{
                lease->encodedFrame.constData(),
                static_cast<std::size_t>(lease->encodedFrame.size())};
            tx.sliceCount = 1U;
            break;
        }
        case OutboundKind::HostRetire: {
            auto* const backing = static_cast<InstalledBacking*>(link.record);
            const std::size_t wireBytes = encodeRetireInline(controlTxBuffer.data(), backing->allocationId);
            tx.slices[0] = Ipc::IpcChannel::TxSlice{controlTxBuffer.data(), wireBytes};
            tx.sliceCount = 1U;
            break;
        }
        default:
            break;
        }
    }

    void completeStartedLink(OutboundLink& link) noexcept
    {
        switch (link.kind) {
        case OutboundKind::HostInstall: {
            auto* const backing = static_cast<InstalledBacking*>(link.record);
            std::optional<Ipc::RegionDescriptor> droppedDesc;
            {
                std::lock_guard<std::mutex> instLock(installedMutex);
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                outbox.completeLocked(link);
                if (backing->phase == InstallPhase::ColdPrepared) {
                    backing->phase = InstallPhase::Installed;
                }
                droppedDesc = std::move(backing->descriptor);
            }
            droppedDesc.reset();
            statInstalls.fetch_add(1U, std::memory_order_relaxed);
            break;
        }
        case OutboundKind::HostGrant:
            outbox.complete(link);
            statGrants.fetch_add(1U, std::memory_order_relaxed);
            break;
        case OutboundKind::HostFrame: {
            auto* const lease = static_cast<ReaderLease*>(link.record);
            QByteArray droppedFrame;
            {
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                outbox.completeLocked(link);
                droppedFrame = std::move(lease->encodedFrame);
            }
            droppedFrame = QByteArray();
            statFrames.fetch_add(1U, std::memory_order_relaxed);
            break;
        }
        case OutboundKind::HostRetire: {
            auto* const backing = static_cast<InstalledBacking*>(link.record);
            const GraphicsAllocationId allocId = backing->allocationId;
            std::unique_ptr<InstalledBacking> droppedBacking;
            {
                std::lock_guard<std::mutex> instLock(installedMutex);
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    outbox.completeLocked(link);
                    if (backing->phase == InstallPhase::RetireQueued && activeRetireQueued > 0U) {
                        --activeRetireQueued;
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
                        GraphicsFramePlaneTestProbe::recordRetireQueueDelta(-1);
#endif
                    }
                    backing->phase = InstallPhase::Retired;
                }
                if (backing->activeDependents == 0U && backing->installLink.isIdle() && backing->retireLink.isIdle()) {
                    const auto it = installed.find(allocId);
                    if (it != installed.end() && it->second.get() == backing) {
                        droppedBacking = std::move(it->second);
                        installed.erase(it);
                    }
                }
            }
            droppedBacking.reset();
            statRetires.fetch_add(1U, std::memory_order_relaxed);
            break;
        }
        default:
            outbox.complete(link);
            break;
        }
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
            reapOutboxAndRecords(nullptr);
            finish();
            return;
        }

        Ipc::IpcChannel::TxCursor activeTx;
        OutboundLink* startedLink = nullptr;
        bool running = !outbox.hasStateViolation() && ((role != GraphicsPeerRole::Producer) || preGrant());

        while (running) {
            if (outbox.hasStateViolation()) {
                running = protocolFail(GraphicsProtocolError::OutboundStateViolation,
                    QStringLiteral("Outbound link state violation."));
                break;
            }
            if (startedLink == nullptr) {
                startedLink = outbox.startNext();
                if (startedLink != nullptr) {
                    armStartedLink(*startedLink, activeTx);
                }
            }

            Ipc::IpcChannel::RxFrameView rx{};
            Ipc::IpcChannel::IpcFailure failure{};
            const auto events = channel->pumpDuplex(
                startedLink != nullptr ? &activeTx : nullptr, &rx, {kReceiveSliceMs}, &failure);

            if (events.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
                if (startedLink != nullptr) {
                    activeTx.reset();
                    completeStartedLink(*startedLink);
                    startedLink = nullptr;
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
            if (running && outbox.hasStateViolation()) {
                running = protocolFail(GraphicsProtocolError::OutboundStateViolation,
                    QStringLiteral("Outbound link state violation."));
            }
        }

        reapOutboxAndRecords(&activeTx);
        finish();
    }

    void reapOutboxAndRecords(Ipc::IpcChannel::TxCursor* const activeTx) noexcept
    {
        outbox.closeAllAdmission();
        channel->close();
        if (activeTx != nullptr) {
            activeTx->reset();
        }
        std::unordered_map<GraphicsAllocationId, std::unique_ptr<InstalledBacking>> droppedInstalled;
        std::unordered_map<GraphicsLeaseId, std::unique_ptr<GrantRecord>> droppedGrants;
        ReaderLeaseIndex droppedReaderLeases;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            std::lock_guard<std::mutex> readerLock(readerMutex);
            std::lock_guard<std::mutex> outLock(outbox.mutex());
            OutboundLink* detached = outbox.unlinkAllLocked();
            while (detached != nullptr) {
                OutboundLink* const nxt = detached->batchNext;
                detached->batchNext = nullptr;
                detached = nxt;
            }
            activeRetireQueued = 0U;
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
            GraphicsFramePlaneTestProbe::resetRetireQueueCount();
#endif
            droppedInstalled.swap(installed);
            droppedGrants.swap(grants);
            droppedReaderLeases.swap(readerLeases);
        }
        droppedReaderLeases.clear();
        droppedGrants.clear();
        droppedInstalled.clear();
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

        std::unique_ptr<InstalledBacking> newBacking;
        if (grant.needsInstall) {
            auto descriptor = shared->broker.exportWritableDescriptor(grant.leaseId, grant.generation, peerId, epoch);
            if (!descriptor) {
                fail(GraphicsSessionEndReason::ChannelError, GraphicsProtocolError::None, leaseErrorText(descriptor.error()));
                return GrantResult::Failed;
            }
            newBacking = std::make_unique<InstalledBacking>();
            newBacking->allocationId = grant.allocationId;
            newBacking->phase = InstallPhase::ColdPrepared;
            newBacking->descriptor = std::move(descriptor).value();
            newBacking->readOnlyDescriptor = false;
            newBacking->mappedBytes = grant.mappedBytes;
            newBacking->payloadOffset = grant.payloadOffset;
            newBacking->payloadCapacity = grant.classBytes;
            newBacking->alignment = grant.alignment;
            newBacking->installLink.bind(&outbox, newBacking.get(), OutboundKind::HostInstall);
            newBacking->retireLink.bind(&outbox, newBacking.get(), OutboundKind::HostRetire);
        }

        auto grantRec = std::make_unique<GrantRecord>();
        grantRec->allocationId = grant.allocationId;
        grantRec->leaseId = grant.leaseId;
        grantRec->generation = grant.generation;
        grantRec->classBytes = grant.classBytes;
        grantRec->alignment = grant.alignment;
        grantRec->mappedBytes = grant.mappedBytes;
        grantRec->payloadOffset = grant.payloadOffset;
        grantRec->grantLink.bind(&outbox, grantRec.get(), OutboundKind::HostGrant);

        bool shouldWake = false;
        bool committed = false;
        std::unique_ptr<InstalledBacking> failedBacking;
        std::unique_ptr<GrantRecord> failedGrant;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            const bool createdNewBacking = static_cast<bool>(newBacking);
            if (createdNewBacking) {
                installed.emplace(grant.allocationId, std::move(newBacking));
            }
            const auto bIt = installed.find(grant.allocationId);
            if (bIt == installed.end()) {
                failedGrant = std::move(grantRec);
            } else {
                InstalledBacking* const backing = bIt->second.get();
                ++backing->activeDependents;
                grants.emplace(grant.leaseId, std::move(grantRec));

                OutboundBatch batch;
                if (createdNewBacking) {
                    batch.push(backing->installLink);
                }
                GrantRecord* const gPtr = grants.at(grant.leaseId).get();
                batch.push(gPtr->grantLink);

                Outbox::CommitStatus status = Outbox::CommitStatus::Closed;
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    status = outbox.commitLocked(batch, &shouldWake);
                }
                if (status == Outbox::CommitStatus::Committed) {
                    committed = true;
                } else {
                    if (backing->activeDependents > 0U) {
                        --backing->activeDependents;
                    }
                    const auto gIt = grants.find(grant.leaseId);
                    if (gIt != grants.end()) {
                        failedGrant = std::move(gIt->second);
                        grants.erase(gIt);
                    }
                    if (createdNewBacking && backing->activeDependents == 0U && backing->installLink.isIdle()) {
                        failedBacking = std::move(bIt->second);
                        installed.erase(bIt);
                    }
                }
            }
        }
        failedGrant.reset();
        failedBacking.reset();
        outbox.wakeOutsideLock(shouldWake);
        if (!committed) {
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
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        GraphicsFramePlaneTestProbe::recordCreditRequest(request.requestedBytes, request.alignment);
#endif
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
        {
        FRAMEPLANE_TEST_PROBE(Duplicate);
        if (++publishStamp == 0U) {
            std::fill(publishSeenStamps.begin(), publishSeenStamps.end(), 0U);
            ++publishStamp;
        }
        for (std::size_t i = 0; i < publish.leases.size(); ++i) {
            const GraphicsSubmittedLease& lease = publish.leases[i];
            bool duplicate = false;
            if (publish.leases.size() <= 3U || publish.leases.size() > publishScratchCap) {
                for (std::size_t j = 0; j < i; ++j) {
                    duplicate |= publish.leases[j].leaseId == lease.leaseId;
                }
            } else {
                const std::size_t mask = publishSeenKeys.size() - 1U;
                std::size_t slot = std::hash<GraphicsLeaseId>{}(lease.leaseId) & mask;
                while (publishSeenStamps[slot] == publishStamp && publishSeenKeys[slot] != lease.leaseId) {
                    slot = (slot + 1U) & mask;
                }
                duplicate = publishSeenStamps[slot] == publishStamp;
                publishSeenStamps[slot] = publishStamp;
                publishSeenKeys[slot] = lease.leaseId;
            }
            if (duplicate) {
                return protocolFail(GraphicsProtocolError::DuplicateLease, QStringLiteral("Lease %1 appears twice.").arg(lease.leaseId));
            }
            const auto it = grants.find(lease.leaseId);
            if (it == grants.end()) {
                return protocolFail(GraphicsProtocolError::UnknownLease,
                    QStringLiteral("Lease %1 was not granted to this session.").arg(lease.leaseId));
            }
            if (it->second->published || it->second->allocationId != lease.allocationId
                || it->second->generation != lease.generation) {
                return protocolFail(GraphicsProtocolError::LeaseMismatch,
                    QStringLiteral("Lease %1 does not match its grant.").arg(lease.leaseId));
            }
        }
        }
        for (const GraphicsSubmittedLease& lease : publish.leases) {
            const auto result = shared->broker.publish(lease.leaseId, lease.generation, peerId, epoch);
            if (!result) {
                return protocolFail(GraphicsProtocolError::PublishRejected, leaseErrorText(result.error()));
            }
            grants.at(lease.leaseId)->published = true;
        }

        auto& views = publishViewsScratch;
        const auto clearViews = qScopeGuard([&views] { views.clear(); });
        for (const GraphicsSubmittedLease& lease : publish.leases) {
            auto view = shared->broker.createLocalReaderView(lease.allocationId, lease.generation);
            if (!view) {
                return protocolFail(GraphicsProtocolError::FrameDecodeFailed,
                    QStringLiteral("No local view for lease %1: %2").arg(lease.leaseId).arg(leaseErrorText(view.error())));
            }
            {
                FRAMEPLANE_TEST_PROBE(Views);
                views.push_back(std::move(view).value());
            }
        }
        LeaseViewImporter importer(views.data(), views.size());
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
        for (const auto& other : *shared->roster()) {
            Impl& reader = *other->m_impl;
            if (reader.role == GraphicsPeerRole::Reader && !reader.ended.load(std::memory_order_acquire)) {
                reader.enqueueFrame(leases, body);
            }
        }
    }

    // -- Reader: frames ----------------------------------------------------------

    /** Shares each backing with this reader and commits Install(s)+Frame; any pre-commit failure rolls back exact install marks. */
    void enqueueFrame(const std::vector<GraphicsSubmittedLease>& leases, const QByteArray& body)
    {
        if (leases.empty() || ended.load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> txLock(transactionMutex);
        if (ended.load(std::memory_order_acquire)) return;

        FrameMessage frame;
        frame.frameBody = body;
        std::vector<GraphicsReaderLease> shareLeases;
        shareLeases.reserve(leases.size());
        std::vector<std::unique_ptr<InstalledBacking>> coldInstalls;

        const auto rollbackShares = [&] {
            for (const GraphicsReaderLease& lease : shareLeases) {
                (void)shared->broker.rollbackUnsentShare(lease);
            }
        };

        for (const GraphicsSubmittedLease& lease : leases) {
            auto shareResult = shared->broker.share(lease.allocationId, lease.generation, peerId, epoch);
            if (!shareResult) {
                rollbackShares();
                return;
            }
            const GraphicsReaderLease readerLease = shareResult.value();
            shareLeases.push_back(readerLease);

            if (readerLease.needsInstall) {
                auto descriptor = shared->broker.exportReadOnlyDescriptor(readerLease.allocationId, readerLease.generation);
                if (!descriptor) {
                    rollbackShares();
                    return;
                }
                auto backing = std::make_unique<InstalledBacking>();
                backing->allocationId = readerLease.allocationId;
                backing->phase = InstallPhase::ColdPrepared;
                backing->descriptor = std::move(descriptor).value();
                backing->readOnlyDescriptor = true;
                backing->mappedBytes = readerLease.mappedBytes;
                backing->payloadOffset = readerLease.payloadOffset;
                backing->payloadCapacity = readerLease.payloadCapacity;
                backing->alignment = readerLease.alignment;
                backing->installLink.bind(&outbox, backing.get(), OutboundKind::HostInstall);
                backing->retireLink.bind(&outbox, backing.get(), OutboundKind::HostRetire);
                backing->readerSlot.allocationId = readerLease.allocationId;
                backing->readerSlot.frameLink.bind(&outbox, &backing->readerSlot, OutboundKind::HostFrame);
                ReaderLeaseIndex preparedNode;
                preparedNode.emplace(0U, &backing->readerSlot);
                backing->readerNode = preparedNode.extract(0U);
                coldInstalls.push_back(std::move(backing));
            }

            frame.readerLeases.push_back(FrameLeaseEntry{
                readerLease.allocationId, readerLease.leaseId, readerLease.generation, readerLease.mappedBytes,
                readerLease.payloadOffset, readerLease.payloadCapacity, readerLease.alignment});
        }

        QByteArray encodedFrame = encodeFrame(frame);
        if (encodedFrame.isEmpty()) {
            rollbackShares();
            return;
        }

        bool shouldWake = false;
        bool committed = false;
        std::vector<std::unique_ptr<InstalledBacking>> failedInstalls;
        QByteArray failedFrame;
        GraphicsAllocationId duplicateSlotAllocation = 0;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            std::lock_guard<std::mutex> readerLock(readerMutex);

            OutboundBatch batch;
            std::vector<GraphicsAllocationId> insertedInstallIds;
            insertedInstallIds.reserve(coldInstalls.size());
            std::vector<InstalledBacking*> pinnedBackings;
            pinnedBackings.reserve(shareLeases.size());
            if (!coldInstalls.empty()) {
                readerLeases.reserve(installed.size() + coldInstalls.size());
            }
            bool missingInstall = false;

            for (auto& backing : coldInstalls) {
                const GraphicsAllocationId allocId = backing->allocationId;
                if (installed.find(allocId) != installed.end()) {
                    missingInstall = true;
                    break;
                }
                InstalledBacking* const raw = backing.get();
                installed.emplace(allocId, std::move(backing));
                insertedInstallIds.push_back(allocId);
                batch.push(raw->installLink);
            }

            std::vector<GraphicsLeaseId> insertedLeaseIds;
            insertedLeaseIds.reserve(shareLeases.size());
            ReaderLease* leaderPtr = nullptr;
            if (!missingInstall) {
                for (const auto& rec : shareLeases) {
                    const auto bIt = installed.find(rec.allocationId);
                    if (bIt == installed.end()) {
                        missingInstall = true;
                        break;
                    }
                    if (bIt->second->readerNode.empty()) {
                        duplicateSlotAllocation = rec.allocationId;
                        missingInstall = true;
                        break;
                    }
                    InstalledBacking* const backing = bIt->second.get();
                    ReaderLease* const slot = &backing->readerSlot;
                    slot->leaseId = rec.leaseId;
                    slot->generation = rec.generation;
                    backing->readerNode.key() = rec.leaseId;
                    auto inserted = [&] {
                        FRAMEPLANE_TEST_PROBE(ReaderSlot);
                        return readerLeases.insert(std::move(backing->readerNode));
                    }();
                    if (!inserted.inserted) {
                        backing->readerNode = std::move(inserted.node);
                        missingInstall = true;
                        break;
                    }
                    if (leaderPtr == nullptr) {
                        leaderPtr = slot;
                        slot->encodedFrame = std::move(encodedFrame);
                    }
                    ++backing->activeDependents;
                    pinnedBackings.push_back(backing);
                    insertedLeaseIds.push_back(rec.leaseId);
                }
            }
            if (!missingInstall) {
                batch.push(leaderPtr->frameLink);
                Outbox::CommitStatus status = Outbox::CommitStatus::Closed;
                {
                    std::lock_guard<std::mutex> outLock(outbox.mutex());
                    status = outbox.commitLocked(batch, &shouldWake);
                }
                committed = (status == Outbox::CommitStatus::Committed);
            } else {
                batch.clearUncommitted();
            }

            if (!committed) {
                for (InstalledBacking* const b : pinnedBackings) {
                    if (b->activeDependents > 0U) {
                        --b->activeDependents;
                    }
                }
                for (const GraphicsLeaseId lid : insertedLeaseIds) {
                    const auto rIt = readerLeases.find(lid);
                    if (rIt != readerLeases.end()) {
                        ReaderLease* const slot = rIt->second;
                        const auto bIt = installed.find(slot->allocationId);
                        if (bIt != installed.end()) {
                            bIt->second->readerNode = readerLeases.extract(rIt);
                            if (slot == leaderPtr) failedFrame = std::move(slot->encodedFrame);
                        }
                    }
                }
                for (const GraphicsAllocationId allocId : insertedInstallIds) {
                    const auto bIt = installed.find(allocId);
                    if (bIt != installed.end()) {
                        failedInstalls.push_back(std::move(bIt->second));
                        installed.erase(bIt);
                    }
                }
            }
        }
        failedFrame.clear();
        failedInstalls.clear();
        if (!committed) {
            outbox.wakeOutsideLock(shouldWake);
            rollbackShares();
            if (duplicateSlotAllocation != 0U) {
                qWarning() << "Frame-plane reader lease slot already occupied for allocation" << duplicateSlotAllocation;
                Q_ASSERT_X(false, "GraphicsFramePlaneHostSession::enqueueFrame", "reader lease slot already occupied");
            }
            return;
        }
        outbox.wakeOutsideLock(shouldWake);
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
            std::unique_ptr<GrantRecord> releasedGrant;
            GraphicsProtocolError err = GraphicsProtocolError::None;
            QString errDetail;
            {
                std::lock_guard<std::mutex> instLock(installedMutex);
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                const auto it = grants.find(release.leaseId);
                if (it == grants.end()) {
                    err = GraphicsProtocolError::UnknownLease;
                    errDetail = QStringLiteral("Lease %1 is not held.").arg(release.leaseId);
                } else if (it->second->generation != release.generation) {
                    err = GraphicsProtocolError::LeaseMismatch;
                    errDetail = QStringLiteral("Lease %1 has another generation.").arg(release.leaseId);
                } else if (!it->second->grantLink.isIdle()) {
                    err = GraphicsProtocolError::ReleaseRejected;
                    errDetail = QStringLiteral("Lease %1 was released before its Grant completed.").arg(release.leaseId);
                } else {
                    const auto bIt = installed.find(it->second->allocationId);
                    if (bIt != installed.end() && bIt->second->activeDependents > 0U) {
                        --bIt->second->activeDependents;
                    }
                    releasedGrant = std::move(it->second);
                    grants.erase(it);
                }
            }
            releasedGrant.reset();
            if (err != GraphicsProtocolError::None) {
                return protocolFail(err, std::move(errDetail));
            }
        } else {
            GraphicsProtocolError err = GraphicsProtocolError::None;
            QString errDetail;
            {
                std::lock_guard<std::mutex> instLock(installedMutex);
                std::lock_guard<std::mutex> readerLock(readerMutex);
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                const auto it = readerLeases.find(release.leaseId);
                if (it == readerLeases.end()) {
                    err = GraphicsProtocolError::UnknownLease;
                    errDetail = QStringLiteral("Lease %1 is not held.").arg(release.leaseId);
                } else if (it->second->generation != release.generation) {
                    err = GraphicsProtocolError::LeaseMismatch;
                    errDetail = QStringLiteral("Lease %1 has another generation.").arg(release.leaseId);
                } else if (!it->second->frameLink.isIdle()) {
                    err = GraphicsProtocolError::ReleaseRejected;
                    errDetail = QStringLiteral("Lease %1 was released before its Frame completed.").arg(release.leaseId);
                } else {
                    const auto bIt = installed.find(it->second->allocationId);
                    if (bIt == installed.end() || bIt->second->activeDependents == 0U
                        || !bIt->second->readerNode.empty()) {
                        err = GraphicsProtocolError::ReleaseRejected;
                        errDetail = QStringLiteral("Reader lease slot is inconsistent.");
                    } else {
                        --bIt->second->activeDependents;
                        bIt->second->readerNode = readerLeases.extract(it);
                    }
                }
            }
            if (err != GraphicsProtocolError::None) {
                return protocolFail(err, std::move(errDetail));
            }
        }
        const auto result = shared->broker.releaseLease(release.leaseId, release.generation, peerId, epoch);
        if (!result) {
            return protocolFail(GraphicsProtocolError::ReleaseRejected, leaseErrorText(result.error()));
        }
        return true;
    }

    // -- Retire ------------------------------------------------------------------------

    void enqueueRetire(const GraphicsAllocationId allocationId) noexcept
    {
        FRAMEPLANE_TEST_PROBE(Retire);
        if (ended.load(std::memory_order_acquire)) return;
        std::optional<Ipc::RegionDescriptor> droppedDesc;
        std::unique_ptr<InstalledBacking> droppedBacking;
        bool shouldWake = false;
        bool externalViolation = false;
        {
            std::lock_guard<std::mutex> instLock(installedMutex);
            const auto it = installed.find(allocationId);
            if (it == installed.end()) return;
            InstalledBacking* const backing = it->second.get();
            bool eraseBacking = false;
            {
                std::lock_guard<std::mutex> outLock(outbox.mutex());
                if (backing->phase == InstallPhase::RetireQueued || backing->phase == InstallPhase::Retired
                    || outbox.isClosedLocked()) {
                    return;
                }
                if (backing->installLink.state == OutboundState::Linked) {
                    if (backing->activeDependents == 0U && outbox.removeLinkedLocked(backing->installLink)) {
                        backing->phase = InstallPhase::Retired;
                        droppedDesc = std::move(backing->descriptor);
                        eraseBacking = true;
                    } else {
                        externalViolation = true;
                    }
                } else {
                    OutboundBatch batch;
                    batch.push(backing->retireLink);
                    const Outbox::CommitStatus status = outbox.commitLocked(batch, &shouldWake);
                    if (status == Outbox::CommitStatus::Committed) {
                        backing->phase = InstallPhase::RetireQueued;
                        ++activeRetireQueued;
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
                        GraphicsFramePlaneTestProbe::recordRetireQueueDelta(1);
#endif
                        const std::size_t currentHW = statRetireHighWater.load(std::memory_order_relaxed);
                        if (activeRetireQueued > currentHW) {
                            statRetireHighWater.store(activeRetireQueued, std::memory_order_relaxed);
                        }
                    }
                }
            }
            if (eraseBacking) {
                droppedBacking = std::move(it->second);
                installed.erase(it);
            }
        }
        droppedDesc.reset();
        droppedBacking.reset();
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        // Test-only: the Retire link is committed, but hold its wake so the test can inspect the queued high-water.
        if (shouldWake) GraphicsFramePlaneTestProbe::waitFreedObserverGate();
#endif
        if (externalViolation) {
            outbox.signalExternalViolation();
        } else {
            outbox.wakeOutsideLock(shouldWake);
        }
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
    stats.retireHighWater = m_impl->statRetireHighWater.load(std::memory_order_relaxed);
    return stats;
}

void HostShared::onBackingFreedThunk(void* const ctx, const GraphicsFreedBacking freed) noexcept
{
    static_cast<HostShared*>(ctx)->onBackingFreed(freed);
}

void HostShared::onBackingFreed(const GraphicsFreedBacking& freed) const noexcept
{
    FRAMEPLANE_TEST_PROBE(Freed);
    if (stopping.load(std::memory_order_acquire) || freed.peerId == 0U || freed.epoch == 0U) return;
    const auto live = roster();
    for (const auto& session : *live) {
        GraphicsFramePlaneHostSession::Impl& impl = *session->m_impl;
        if (impl.peerId == freed.peerId && impl.epoch == freed.epoch) {
            impl.enqueueRetire(freed.allocationId);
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
    return m_shared->roster()->size();
}

void GraphicsFramePlaneHost::shutdown() noexcept
{
    if (!m_shared) return;
    std::shared_ptr<const HostShared::SessionList> sessions;
    {
        std::lock_guard<std::mutex> lock(m_shared->mutex);
        m_shared->stopping.store(true, std::memory_order_release);
        sessions = std::atomic_exchange_explicit(&m_shared->m_roster, m_shared->emptyRoster, std::memory_order_acq_rel);
    }
    m_freedRegistration.unregister();
    for (const auto& session : *sessions) {
        session->m_impl->requestStop();
    }
    for (const auto& session : *sessions) {
        session->m_impl->joinThreads();
    }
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
            auto sessions = std::make_shared<HostShared::SessionList>(*m_shared->roster());
            for (auto it = sessions->begin(); it != sessions->end();) {
                if ((*it)->m_impl->finished.load(std::memory_order_acquire)) {
                    finishedSessions.push_back(std::move(*it));
                    it = sessions->erase(it);
                } else {
                    ++it;
                }
            }
            std::shared_ptr<const HostShared::SessionList> published = std::move(sessions);
            std::atomic_store_explicit(&m_shared->m_roster, std::move(published), std::memory_order_release);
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
        if (m_shared->stopping.load(std::memory_order_acquire)) {
            return GraphicsPeerAcceptResult{nullptr, GraphicsPeerRejectReason::ChannelError,
                QStringLiteral("Host is shutting down.")};
        }
        auto sessions = std::make_shared<HostShared::SessionList>(*m_shared->roster());
        sessions->push_back(session);
        std::shared_ptr<const HostShared::SessionList> published = std::move(sessions);
        session->m_impl->start();
        std::atomic_store_explicit(&m_shared->m_roster, std::move(published), std::memory_order_release);
    }
    return GraphicsPeerAcceptResult{std::move(session), GraphicsPeerRejectReason::None, {}};
}

} // namespace GraphicsFramePlane
