#include "framebridge/FrameBridgeComposition_p.h"

#include "backend/GraphicsEngine.h"
#include "frameplane/GraphicsFramePlaneHost.h"
#include "frameplane/GraphicsFramePlanePeer.h"

#include <utility>
#include <vector>

#ifndef GRAPHICSENGINE_NATIVE_FRAMEPLANE
#error "The internal FrameBridge proof requires the native FramePlane composition."
#endif

namespace GraphicsFrameBridge
{
using namespace GraphicsFramePlane;

namespace
{
FrameView frameView(GraphicsFrameBatchView batch) noexcept
{
    const auto route = batch.routeBytes();
    return {batch.begin(), batch.size(), {route.data(), route.size()}};
}

PublishStatus publicationStatus(GraphicsPublishResult result) noexcept
{
    switch (result) {
    case GraphicsPublishResult::Sent: return PublishStatus::Enqueued;
    case GraphicsPublishResult::NotProducer: return PublishStatus::NotProducer;
    case GraphicsPublishResult::Closed: return PublishStatus::Closed;
    case GraphicsPublishResult::NoGrantedStorage: return PublishStatus::NoGrantedStorage;
    case GraphicsPublishResult::EncodeFailed: return PublishStatus::EncodeFailed;
    case GraphicsPublishResult::SendFailed: return PublishStatus::SendFailed;
    case GraphicsPublishResult::RouteTooLarge: return PublishStatus::CorrelationTooLarge;
    case GraphicsPublishResult::InvalidBatch: return PublishStatus::InvalidBatch;
    case GraphicsPublishResult::NotShareable: return PublishStatus::NotShareable;
    case GraphicsPublishResult::ReferenceNotAuthorized: return PublishStatus::ReferenceNotAuthorized;
    case GraphicsPublishResult::OutboxFull: return PublishStatus::OutboxFull;
    case GraphicsPublishResult::Aborted: return PublishStatus::Aborted;
    case GraphicsPublishResult::SealedNotSent: return PublishStatus::SealedNotSent;
    }
    return PublishStatus::SendFailed;
}

struct Standalone
{
    explicit Standalone(std::size_t budgetBytes) : engine(GraphicsEngine::Config{budgetBytes}), broker(engine) {}
    GraphicsEngine engine;
    GraphicsSharedBroker broker;
    std::unique_ptr<GraphicsFramePlaneHost> host;
};
} // namespace

struct Invitation::Impl
{
    // The lower-level invitation borrows the producer until acceptance.
    std::shared_ptr<GraphicsFramePlaneHost> host;
    std::shared_ptr<const GraphicsProducer> producer;
    std::unique_ptr<GraphicsPeerInvitation> invitation;
    bool prepared = false;
};

struct Host::Impl
{
    std::shared_ptr<GraphicsFramePlaneHost> host;
    GraphicsEngine* ownedEngine = nullptr; // Lives in the aliasing host's control block.
};

struct ProducerHandle::Impl
{
    std::shared_ptr<GraphicsFramePlaneHost> host;
    std::shared_ptr<const GraphicsProducer> producer;
};

struct HostSession::Impl
{
    // Destroy the native session reference before releasing its writer registration and composition.
    std::shared_ptr<GraphicsFramePlaneHost> host;
    std::shared_ptr<const GraphicsProducer> producer;
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
};

struct Peer::Impl
{
    std::unique_ptr<GraphicsFramePlanePeerSession> session;
};

Invitation::Invitation(std::unique_ptr<Impl> impl) noexcept : m_impl(std::move(impl)) {}
Invitation::~Invitation() = default;
Invitation::Invitation(Invitation&&) noexcept = default;
Invitation& Invitation::operator=(Invitation&&) noexcept = default;

std::optional<Launch> Invitation::prepareChild(std::string* error)
{
    if (!m_impl || m_impl->prepared) {
        if (error) *error = "FrameBridge invitation is empty or already prepared.";
        return std::nullopt;
    }
    Launch launch{m_impl->invitation->childToken(), {}};
    if (launch.childToken.empty()) {
        if (error) *error = "FrameBridge invitation has no child token.";
        return std::nullopt;
    }
    if (!m_impl->invitation->channel()->childProcessSetup(&launch.childSetup, error))
        return std::nullopt;
    m_impl->prepared = true;
    return launch;
}

Host::Host(std::unique_ptr<Impl> impl) noexcept : m_impl(std::move(impl)) {}
Host::~Host() { shutdown(); }

std::unique_ptr<Host> Host::createStandalone(std::size_t budgetBytes, HostCallbacks callbacks, std::string* error)
{
    if (budgetBytes == 0U) {
        if (error) *error = "Standalone FrameBridge requires a positive fixed budget.";
        return {};
    }
    auto owned = std::make_shared<Standalone>(budgetBytes);
    GraphicsFramePlaneHostCallbacks native;
    if (callbacks.onPublication) {
        native.onFrame = [notify = std::move(callbacks.onPublication)](auto peer, auto epoch, auto batch) {
            notify(peer, epoch, frameView(batch));
        };
    }
    native.onOfferReleased = std::move(callbacks.onOfferReleased);
    if (callbacks.onSessionEvent) {
        native.onSessionEvent = [notify = std::move(callbacks.onSessionEvent)](const GraphicsSessionEvent& event) {
            if (event.kind == GraphicsSessionEvent::Kind::Ended) {
                notify({event.peerId, event.epoch, SessionEvent::Kind::Ended,
                        event.reason == GraphicsSessionEndReason::CleanGoodbye});
            } else if (event.kind == GraphicsSessionEvent::Kind::EpochDead) {
                notify({event.peerId, event.epoch, SessionEvent::Kind::EpochDead, false});
            }
        };
    }
    auto created = GraphicsFramePlaneHost::create(owned->broker, std::move(native), error);
    if (!created) return {};
    owned->host = std::move(created).value();
    auto alias = std::shared_ptr<GraphicsFramePlaneHost>(owned, owned->host.get());
    return std::unique_ptr<Host>(new Host(std::make_unique<Impl>(Impl{std::move(alias), &owned->engine})));
}

void Host::shutdown() noexcept
{
    if (!m_impl->ownedEngine) return; // The existing private composition still owns shutdown.
    m_impl->ownedEngine->beginShutdown();
    m_impl->host->shutdown();
}

ProducerHandle::ProducerHandle(std::unique_ptr<Impl> impl) noexcept : m_impl(std::move(impl)) {}
ProducerHandle::~ProducerHandle() = default;
ProducerHandle::ProducerHandle(ProducerHandle&&) noexcept = default;
ProducerHandle& ProducerHandle::operator=(ProducerHandle&&) noexcept = default;

std::unique_ptr<ProducerHandle> Host::registerProducer(std::string name, std::size_t budgetBytes, std::string* error)
{
    if (!m_impl->ownedEngine || name.empty() || budgetBytes == 0U) {
        if (error) *error = "A named producer with a positive budget requires an owned FrameBridge host.";
        return {};
    }
    auto registered = m_impl->ownedEngine->registerProducer({std::move(name), 0U, budgetBytes});
    if (!registered) {
        if (error) *error = "FrameBridge could not register the producer.";
        return {};
    }
    return detail::Composition::bindProducer(*this, std::make_shared<GraphicsProducer>(std::move(registered).value()));
}

std::unique_ptr<Host> detail::Composition::useExistingHost(std::shared_ptr<GraphicsFramePlaneHost> existing)
{
    if (!existing) return {};
    return std::unique_ptr<Host>(new Host(std::make_unique<Host::Impl>(Host::Impl{std::move(existing)})));
}

std::unique_ptr<ProducerHandle> detail::Composition::bindProducer(
    const Host& host, std::shared_ptr<const GraphicsProducer> producer)
{
    if (!producer || !producer->isActive()) return {};
    return std::unique_ptr<ProducerHandle>(new ProducerHandle(std::make_unique<ProducerHandle::Impl>(
        ProducerHandle::Impl{host.m_impl->host, std::move(producer)})));
}

std::optional<Invitation> Host::inviteProducer(std::uint64_t peerId, const ProducerHandle& producer,
                                               WriterClass writerClass, std::string* error) const
{
    return inviteWriter(Role::Producer, peerId, producer, writerClass, error);
}

std::optional<Invitation> Host::inviteReadWrite(std::uint64_t peerId, const ProducerHandle& producer,
                                                WriterClass writerClass, std::string* error) const
{
    return inviteWriter(Role::ReadWrite, peerId, producer, writerClass, error);
}

std::optional<Invitation> Host::inviteOfferedReader(std::uint64_t peerId, std::string* error) const
{
    auto invitation = m_impl->host->createOfferedReaderInvitation(peerId, error);
    if (!invitation) return std::nullopt;
    return Invitation(std::make_unique<Invitation::Impl>(
        Invitation::Impl{m_impl->host, {}, std::move(invitation)}));
}

std::optional<Invitation> Host::inviteWriter(Role role, std::uint64_t peerId,
    const ProducerHandle& producer, WriterClass writerClass, std::string* error) const
{
    if (!producer.m_impl || producer.m_impl->host != m_impl->host) {
        if (error) *error = "The FrameBridge producer belongs to a different host.";
        return std::nullopt;
    }
    const auto& registered = producer.m_impl->producer;
    std::vector<GraphicsBackingClass> classes{{writerClass.bytes, writerClass.alignment, writerClass.slots}};
    auto invitation = role == Role::ReadWrite
        ? m_impl->host->createReadWriteInvitation(peerId, *registered, std::move(classes), error)
        : m_impl->host->createProducerInvitation(peerId, *registered, std::move(classes), error);
    if (!invitation) return std::nullopt;
    return Invitation(std::make_unique<Invitation::Impl>(
        Invitation::Impl{m_impl->host, registered, std::move(invitation)}));
}

std::unique_ptr<HostSession> Host::accept(Invitation invitation, std::uint64_t spawnedPid,
                                          int timeoutMs, std::string* error) const
{
    if (!invitation.m_impl || invitation.m_impl->host != m_impl->host || !invitation.m_impl->prepared) {
        if (error) *error = "FrameBridge invitation was not prepared by this host.";
        return {};
    }
    auto pinned = GraphicsPeerProcess::pin(spawnedPid, error);
    if (!pinned) return {};
    auto accepted = m_impl->host->accept(*invitation.m_impl->invitation, std::move(pinned).value(), timeoutMs);
    if (!accepted) {
        if (error) *error = std::move(accepted.errorMessage);
        return {};
    }
    return std::unique_ptr<HostSession>(new HostSession(std::make_unique<HostSession::Impl>(
        HostSession::Impl{m_impl->host, std::move(invitation.m_impl->producer), std::move(accepted.session)})));
}

HostSession::HostSession(std::unique_ptr<Impl> impl) noexcept : m_impl(std::move(impl)) {}
HostSession::~HostSession() = default;

std::uint64_t HostSession::peerId() const noexcept { return m_impl->session->peerId(); }
std::uint64_t HostSession::epoch() const noexcept { return m_impl->session->epoch(); }
std::size_t HostSession::liveOffers() const noexcept { return m_impl->session->liveOffers(); }

OfferResult HostSession::offer(const GraphicsFrame& frame, ByteView correlation)
{
    if (correlation.size != 0U && !correlation.data) return {OfferStatus::Rejected, 0U};
    const auto result = m_impl->session->offerFrame(frame, {correlation.data, correlation.size});
    switch (result.status) {
    case GraphicsOfferStatus::Enqueued: return {OfferStatus::Enqueued, result.offerId};
    case GraphicsOfferStatus::NotReader: return {OfferStatus::NotReader, 0U};
    case GraphicsOfferStatus::SessionEnded: return {OfferStatus::Ended, 0U};
    case GraphicsOfferStatus::NeedsMaterialization: return {OfferStatus::NeedsMaterialization, 0U};
    default: return {OfferStatus::Rejected, 0U};
    }
}

Peer::Peer(std::unique_ptr<Impl> impl) noexcept : m_impl(std::move(impl)) {}
Peer::~Peer() = default;

std::unique_ptr<Peer> Peer::connect(
    const std::string& childToken, Role role, PeerCallbacks callbacks, std::string* error)
{
    GraphicsPeerRole nativeRole;
    switch (role) {
    case Role::Producer: nativeRole = GraphicsPeerRole::Producer; break;
    case Role::OfferedReader: nativeRole = GraphicsPeerRole::Reader; break;
    case Role::ReadWrite: nativeRole = GraphicsPeerRole::ReadWrite; break;
    default:
        if (error) *error = "Invalid FrameBridge role.";
        return {};
    }
    GraphicsPeerOptions options;
    if (callbacks.onOffer) {
        options.onFrame = [onOffer = std::move(callbacks.onOffer)](GraphicsFrameBatchView batch) {
            onOffer(frameView(batch));
        };
    }
    if (callbacks.onEnded) {
        options.onSessionEvent = [onEnded = std::move(callbacks.onEnded)](const GraphicsSessionEvent& event) {
            if (event.kind == GraphicsSessionEvent::Kind::Ended) onEnded();
        };
    }
    auto connected = GraphicsFramePlanePeer::connect(childToken, nativeRole, std::move(options));
    if (!connected) {
        if (error) *error = std::move(connected.errorMessage);
        return {};
    }
    return std::unique_ptr<Peer>(new Peer(std::make_unique<Impl>(Impl{std::move(connected.session)})));
}

bool Peer::requestCredit(WriterClass writerClass)
{
    return m_impl->session->demandClass(writerClass.bytes, writerClass.alignment);
}

bool Peer::waitForCredit(WriterClass writerClass, std::chrono::steady_clock::time_point deadline)
{
    return m_impl->session->waitForCredit(writerClass.bytes, writerClass.alignment, deadline)
        == GraphicsCreditWaitStatus::Ready;
}

GraphicsResult<GraphicsFrameContext> Peer::tryBeginFrame(std::size_t bytes) noexcept
{
    return m_impl->session->tryBeginFrame(bytes);
}

bool Peer::publish(const GraphicsFrame& frame)
{
    return m_impl->session->publish(frame) == GraphicsPublishResult::Sent;
}
PublishStatus Peer::publishRouted(const GraphicsFrame& frame, ByteView correlation)
{
    if (!correlation.data && correlation.size != 0U) return PublishStatus::InvalidCorrelation;
    return publicationStatus(m_impl->session->publish(frame, {correlation.data, correlation.size}));
}

PublishStatus Peer::publishTransaction(
    const GraphicsFrame* const* frames, std::size_t count, ByteView correlation)
{
    if (!correlation.data && correlation.size != 0U) return PublishStatus::InvalidCorrelation;
    if (!frames && count != 0U) return PublishStatus::InvalidBatch;
    return publicationStatus(m_impl->session->publishTransaction({frames, count},
                                                                {correlation.data, correlation.size}));
}

std::size_t Peer::availableCredits() const { return m_impl->session->availableCredits(); }

bool Peer::mayBorrow(const GraphicsAllocationRef& allocation, const void* data, std::size_t bytes) const noexcept
{
    return m_impl->session->checkBorrowedSpan(allocation, data, bytes) == GraphicsBorrowCheck::Authorized;
}

void Peer::goodbye() noexcept { m_impl->session->goodbye(); }
} // namespace GraphicsFrameBridge
