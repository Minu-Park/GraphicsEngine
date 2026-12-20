#pragma once

/**
 * @file FramePlaneProtocolDriver.h
 * @brief Test-only protocol drivers for the frame-plane process tests.
 *
 * HostRoleDriver plays the host side of one reader session by speaking the established protocol directly over
 * IpcChannel with the public GraphicsFramePlaneProtocol codecs, so a test can hand a real reader child process
 * messages the production host would never send (for example a Frame whose lease generation disagrees with the
 * backing's generation word). It adds nothing to the production targets: it uses only public contracts.
 */

#include "FramePlaneTestSupport.h"
#include "backend/GraphicsSharedAllocation.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"
#include "frameplane/GraphicsFrameWire.h"
#include "ipc/NativeIpcChannel.h"

#include <string>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace FramePlaneTest {

/** Resolves every span to storage index 0 at byte offset 0, so a body can be encoded without any real storage. */
struct FirstLeaseResolver final : GraphicsWireStorageResolver
{
    GraphicsResult<GraphicsWireStorageRef> resolve(const void*, std::size_t, std::size_t) const noexcept override
    {
        return GraphicsWireStorageRef{0U, 0U};
    }
};

/** A frame body holding one Mono8 image of @p bytes samples whose pixels live in storage index 0 of the message's leases. */
inline std::string encodeFirstLeaseImageBody(const std::uint8_t fill, const std::size_t bytes)
{
    GraphicsFrame frame = makeFilledImageFrame(GraphicsFrameContext::local(), fill, bytes);
    if (!frame.isValid()) return {};
    FirstLeaseResolver resolver;
    std::vector<std::uint8_t> body;
    GraphicsFrameWire::WireWriter writer(body);
    if (!encodeGraphicsFrameBody(frame, resolver, writer)) return {};
    return std::string(reinterpret_cast<const char*>(body.data()), body.size());
}

/** The host end of one reader session, driven by the test. */
class HostRoleDriver
{
public:
    static constexpr std::size_t kPayloadBytes = 256U;
    static constexpr std::size_t kAlignment = 64U;

    /** Creates the host channel and the single-use nonce. Returns false with @p error set on failure. */
    bool open(std::string* error)
    {
        m_channel = Ipc::native::IpcChannel::createHost(error);
        if (!m_channel) return false;
        return GraphicsFramePlane::generateNonce128(m_nonce, error);
    }

    /** The invitation text to give the child process as its first argument. */
    [[nodiscard]] std::string childToken() const
    {
        return GraphicsFramePlane::encodeInvitationToken(m_channel->childEndpoint(), m_nonce);
    }

    /** POSIX only: the pre-exec hook that hands the child end of the channel to the spawned process. */
    bool childProcessSetup(std::function<void()>* setup, std::string* error) { return m_channel->childProcessSetup(setup, error); }

    /** Waits for the child, verifies its Hello as the production host does and answers with a Welcome. */
    bool acceptReader(const std::int64_t childProcessId, const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch, std::string* error)
    {
        using namespace GraphicsFramePlane;
        if (!m_channel->waitForPeer(childProcessId, 10000, error)) return false;
        Ipc::native::IpcChannel::Message message;
        if (m_channel->receive(&message, 10000, error) != Ipc::native::IpcChannel::ReceiveStatus::Message) {
            if (error) *error = "No Hello arrived from the child.";
            return false;
        }
        HelloMessage hello;
        if (!decodeHello(message.payload, &hello) || message.descriptor.has_value() || hello.magic != kProtocolMagic
            || hello.protocolVersion != kProtocolVersion || hello.role != GraphicsPeerRole::Reader
            || !constantTimeEqual16(hello.nonce, m_nonce) || hello.osProcessId != static_cast<std::uint64_t>(childProcessId)) {
            if (error) *error = "The child's Hello does not match the invitation.";
            return false;
        }
        WelcomeMessage welcome;
        welcome.peerId = peerId;
        welcome.epoch = epoch;
        welcome.domainId = epoch;
        return m_channel->send(encodeWelcome(welcome), error);
    }

    /**
     * Creates one shared backing, fills its payload with @p fill, writes @p sealedGeneration into its generation word
     * and installs it into the reader with a read-only descriptor.
     */
    bool installBacking(const GraphicsAllocationId allocationId, const std::uint8_t fill, const std::uint32_t sealedGeneration, std::string* error)
    {
        using namespace GraphicsFramePlane;
        auto created = GraphicsSharedAllocation::createWritable(kPayloadBytes, kAlignment, sealedGeneration, 0U);
        if (!created) {
            if (error) *error = "The backing could not be allocated.";
            return false;
        }
        m_backing = std::move(created).value();
        const auto* shared = dynamic_cast<const GraphicsSharedAllocation*>(m_backing.get());
        if (shared == nullptr || !shared->sharedRegion() || shared->sharedRegion()->data() == nullptr) {
            if (error) *error = "The backing has no writable mapping.";
            return false;
        }
        auto* base = static_cast<std::uint8_t*>(shared->sharedRegion()->data());
        std::fill(base + shared->payloadOffset(), base + shared->payloadOffset() + kPayloadBytes, fill);
        // Sealing: the word a reader compares with the generation its Frame names.
        reinterpret_cast<GraphicsSharedAllocation::SharedHeader*>(base)->generation.store(sealedGeneration, std::memory_order_release);

        m_allocationId = allocationId;
        m_mappedBytes = shared->mappedBytes();
        m_payloadOffset = shared->payloadOffset();
        InstallMessage install;
        install.allocationId = allocationId;
        install.mappedBytes = m_mappedBytes;
        install.payloadOffset = m_payloadOffset;
        install.payloadCapacity = kPayloadBytes;
        install.alignment = kAlignment;
        Ipc::native::Error regionError;
        Ipc::RegionDescriptor descriptor = shared->exportReadOnlyDescriptor(&regionError);
        if (!descriptor.valid()) {
            if (error) *error = "Could not export the read-only descriptor";
            return false;
        }
        return m_channel->sendReadOnlyDescriptor(encodeInstall(install), descriptor, error);
    }

    /** Sends one Frame that names the installed backing under @p leaseId and @p leaseGeneration. */
    bool sendFrame(const GraphicsLeaseId leaseId, const std::uint32_t leaseGeneration, const std::uint8_t fill, std::string* error)
    {
        using namespace GraphicsFramePlane;
        FrameMessage frame;
        frame.readerLeases.push_back(FrameLeaseEntry{
            m_allocationId, leaseId, leaseGeneration, m_mappedBytes, m_payloadOffset, kPayloadBytes, kAlignment});
        const std::string body = encodeFirstLeaseImageBody(fill, kPayloadBytes);
        if (body.empty()) {
            if (error) *error = "The frame body could not be encoded.";
            return false;
        }
        frame.frameBodies.push_back(body);
        return m_channel->send(encodeFrame(frame), error);
    }

    [[nodiscard]] Ipc::native::IpcChannel& channel() { return *m_channel; }

private:
    std::unique_ptr<Ipc::native::IpcChannel> m_channel;
    std::array<std::uint8_t, GraphicsFramePlane::kNonceBytes> m_nonce{};
    GraphicsAllocationRef m_backing;
    GraphicsAllocationId m_allocationId = 0;
    std::size_t m_mappedBytes = 0;
    std::size_t m_payloadOffset = 0;
};

} // namespace FramePlaneTest
