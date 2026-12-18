#include "framebridge/FrameBridgeComposition_p.h"

#include "frameplane/GraphicsFramePlaneHost.h"
#include "frameplane/GraphicsFramePlanePeer.h"

#include <utility>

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

struct Producer::Impl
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
    if (!producer) {
        if (error) *error = "FrameBridge producer is missing.";
        return std::nullopt;
    }
    auto invitation = m_impl->host->createProducerInvitation(
        peerId, *producer, {{writerClass.bytes, writerClass.alignment, writerClass.slots}}, error);
    if (!invitation) return std::nullopt;
    return Invitation(std::make_unique<Invitation::Impl>(
        Invitation::Impl{m_impl->host, std::move(producer), std::move(invitation)}));
}

std::optional<AcceptedProducer> Host::accept(Invitation invitation, std::uint64_t spawnedPid,
                                               int timeoutMs, std::string* error) const
{
    if (!invitation.m_impl || invitation.m_impl->host != m_impl->host || !invitation.m_impl->prepared) {
        if (error) *error = "FrameBridge invitation was not prepared by this host.";
        return std::nullopt;
    }
    auto pinned = GraphicsPeerProcess::pin(spawnedPid, error);
    if (!pinned) return std::nullopt;
    auto accepted = m_impl->host->accept(*invitation.m_impl->invitation, std::move(pinned).value(), timeoutMs);
    if (!accepted) {
        if (error) *error = std::move(accepted.errorMessage);
        return std::nullopt;
    }
    return AcceptedProducer{accepted.session->peerId(), accepted.session->epoch()};
}

Producer::Producer(std::unique_ptr<Impl> impl) noexcept : m_impl(std::move(impl)) {}
Producer::~Producer() = default;

std::unique_ptr<Producer> Producer::connect(const std::string& childToken, std::string* error)
{
    auto connected = GraphicsFramePlanePeer::connect(childToken, GraphicsPeerRole::Producer);
    if (!connected) {
        if (error) *error = std::move(connected.errorMessage);
        return {};
    }
    return std::unique_ptr<Producer>(new Producer(std::make_unique<Impl>(Impl{std::move(connected.session)})));
}

bool Producer::requestCredit(WriterClass writerClass)
{
    return m_impl->session->demandClass(writerClass.bytes, writerClass.alignment);
}

bool Producer::waitForCredit(WriterClass writerClass, std::chrono::steady_clock::time_point deadline)
{
    return m_impl->session->waitForCredit(writerClass.bytes, writerClass.alignment, deadline)
        == GraphicsCreditWaitStatus::Ready;
}

GraphicsResult<GraphicsFrameContext> Producer::tryBeginFrame(std::size_t bytes) noexcept
{
    return m_impl->session->tryBeginFrame(bytes);
}

bool Producer::publish(const GraphicsFrame& frame)
{
    return m_impl->session->publish(frame) == GraphicsPublishResult::Sent;
}
} // namespace GraphicsFrameBridge
