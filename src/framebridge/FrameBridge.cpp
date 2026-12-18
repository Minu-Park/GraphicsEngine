#include "framebridge/FrameBridgeComposition_p.h"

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
};

struct HostSession::Impl
{
    // The accepting composition stays alive until after the native session reference is destroyed.
    std::shared_ptr<GraphicsFramePlaneHost> host;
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
Host::~Host() = default;

std::unique_ptr<Host> detail::Composition::useExistingHost(std::shared_ptr<GraphicsFramePlaneHost> existing)
{
    if (!existing) return {};
    return std::unique_ptr<Host>(new Host(std::make_unique<Host::Impl>(Host::Impl{std::move(existing)})));
}

std::optional<Invitation> Host::inviteProducer(std::uint64_t peerId, std::shared_ptr<const GraphicsProducer> producer,
                                               WriterClass writerClass, std::string* error) const
{
    return inviteWriter(Role::Producer, peerId, std::move(producer), writerClass, error);
}

std::optional<Invitation> Host::inviteReadWrite(std::uint64_t peerId, std::shared_ptr<const GraphicsProducer> producer,
                                                WriterClass writerClass, std::string* error) const
{
    return inviteWriter(Role::ReadWrite, peerId, std::move(producer), writerClass, error);
}

std::optional<Invitation> Host::inviteOfferedReader(std::uint64_t peerId, std::string* error) const
{
    auto invitation = m_impl->host->createOfferedReaderInvitation(peerId, error);
    if (!invitation) return std::nullopt;
    return Invitation(std::make_unique<Invitation::Impl>(
        Invitation::Impl{m_impl->host, {}, std::move(invitation)}));
}

std::optional<Invitation> Host::inviteWriter(Role role, std::uint64_t peerId,
    std::shared_ptr<const GraphicsProducer> producer, WriterClass writerClass, std::string* error) const
{
    if (!producer) {
        if (error) *error = "FrameBridge producer is missing.";
        return std::nullopt;
    }
    std::vector<GraphicsBackingClass> classes{{writerClass.bytes, writerClass.alignment, writerClass.slots}};
    auto invitation = role == Role::ReadWrite
        ? m_impl->host->createReadWriteInvitation(peerId, *producer, std::move(classes), error)
        : m_impl->host->createProducerInvitation(peerId, *producer, std::move(classes), error);
    if (!invitation) return std::nullopt;
    return Invitation(std::make_unique<Invitation::Impl>(
        Invitation::Impl{m_impl->host, std::move(producer), std::move(invitation)}));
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
        HostSession::Impl{m_impl->host, std::move(accepted.session)})));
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
            const auto route = batch.routeBytes();
            onOffer({batch.begin(), batch.size(), {route.data(), route.size()}});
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
std::size_t Peer::availableCredits() const { return m_impl->session->availableCredits(); }

bool Peer::mayBorrow(const GraphicsAllocationRef& allocation, const void* data, std::size_t bytes) const noexcept
{
    return m_impl->session->checkBorrowedSpan(allocation, data, bytes) == GraphicsBorrowCheck::Authorized;
}

void Peer::goodbye() noexcept { m_impl->session->goodbye(); }
} // namespace GraphicsFrameBridge
