#pragma once

#include "GraphicsEngineFramePlaneExport.h"
#include "backend/GraphicsSharedBroker.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"
#include "frameplane/GraphicsPeerProcess.h"
#include "ipc/IpcChannel.h"

#include <QString>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace GraphicsFramePlane {

class GraphicsFramePlaneHost;

/**
 * Host-side single-use invitation binding a peer id, role, IPC channel, and 128-bit CSPRNG nonce.
 */
class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsPeerInvitation final
{
public:
    ~GraphicsPeerInvitation();
    GraphicsPeerInvitation(const GraphicsPeerInvitation&) = delete;
    GraphicsPeerInvitation& operator=(const GraphicsPeerInvitation&) = delete;
    GraphicsPeerInvitation(GraphicsPeerInvitation&&) noexcept;
    GraphicsPeerInvitation& operator=(GraphicsPeerInvitation&&) noexcept;

    [[nodiscard]] GraphicsPeerId peerId() const noexcept { return m_peerId; }
    [[nodiscard]] GraphicsPeerRole role() const noexcept { return m_role; }
    [[nodiscard]] const std::vector<GraphicsBackingClass>& classes() const noexcept { return m_classes; }
    [[nodiscard]] bool isConsumed() const noexcept { return m_consumed; }

    /** Opaque text passed to the child process (endpoint + 128-bit nonce). */
    [[nodiscard]] QString childToken() const;

    /** Host IPC channel (for childProcessSetup before spawn). Null once accepted or rejected. */
    [[nodiscard]] Ipc::IpcChannel* channel() noexcept { return m_channel.get(); }
    [[nodiscard]] const Ipc::IpcChannel* channel() const noexcept { return m_channel.get(); }

private:
    friend class GraphicsFramePlaneHost;

    GraphicsPeerInvitation(
        std::unique_ptr<Ipc::IpcChannel> channel,
        GraphicsPeerId peerId,
        GraphicsPeerRole role,
        const GraphicsProducer* producer,
        std::vector<GraphicsBackingClass> classes,
        std::array<std::uint8_t, kNonceBytes> nonce) noexcept;

    void consume() noexcept;

    std::unique_ptr<Ipc::IpcChannel> m_channel;
    GraphicsPeerId m_peerId = 0;
    GraphicsPeerRole m_role = GraphicsPeerRole::Producer;
    const GraphicsProducer* m_producer = nullptr;
    std::vector<GraphicsBackingClass> m_classes;
    std::array<std::uint8_t, kNonceBytes> m_nonce{};
    bool m_consumed = false;
};

class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsFramePlaneHostSession final
{
public:
    ~GraphicsFramePlaneHostSession();
    GraphicsFramePlaneHostSession(const GraphicsFramePlaneHostSession&) = delete;
    GraphicsFramePlaneHostSession& operator=(const GraphicsFramePlaneHostSession&) = delete;

    [[nodiscard]] GraphicsPeerId peerId() const noexcept { return m_peerId; }
    [[nodiscard]] GraphicsConnectionEpoch epoch() const noexcept { return m_epoch; }
    [[nodiscard]] GraphicsPeerRole role() const noexcept { return m_role; }
    [[nodiscard]] const GraphicsPeerProcess& peerProcess() const noexcept { return *m_process; }
    [[nodiscard]] Ipc::IpcChannel* channel() noexcept { return m_channel.get(); }

    void close() noexcept;

private:
    friend class GraphicsFramePlaneHost;

    GraphicsFramePlaneHostSession(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        GraphicsPeerRole role,
        std::unique_ptr<Ipc::IpcChannel> channel,
        std::unique_ptr<GraphicsPeerProcess> process) noexcept;

    GraphicsPeerId m_peerId = 0;
    GraphicsConnectionEpoch m_epoch = 0;
    GraphicsPeerRole m_role = GraphicsPeerRole::Producer;
    std::unique_ptr<Ipc::IpcChannel> m_channel;
    std::unique_ptr<GraphicsPeerProcess> m_process;
};

struct GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsPeerAcceptResult
{
    std::unique_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsPeerRejectReason rejectReason = GraphicsPeerRejectReason::None;
    QString errorMessage;

    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(session); }
};

class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsFramePlaneHost final
{
public:
    explicit GraphicsFramePlaneHost(GraphicsSharedBroker& broker) noexcept;
    ~GraphicsFramePlaneHost();

    GraphicsFramePlaneHost(const GraphicsFramePlaneHost&) = delete;
    GraphicsFramePlaneHost& operator=(const GraphicsFramePlaneHost&) = delete;

    [[nodiscard]] GraphicsSharedBroker& broker() noexcept { return m_broker; }
    /** Epoch the next accepted peer receives; epochs are host-wide, monotonic and never reused. */
    [[nodiscard]] GraphicsConnectionEpoch peekNextEpoch() const noexcept
    {
        return m_nextEpoch.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::unique_ptr<GraphicsPeerInvitation> createProducerInvitation(
        GraphicsPeerId peerId,
        const GraphicsProducer& producer,
        std::vector<GraphicsBackingClass> classes,
        QString* error = nullptr);

    [[nodiscard]] std::unique_ptr<GraphicsPeerInvitation> createReaderInvitation(
        GraphicsPeerId peerId,
        QString* error = nullptr);

    [[nodiscard]] GraphicsPeerAcceptResult accept(
        GraphicsPeerInvitation& invitation,
        std::uint64_t expectedPid,
        int timeoutMs = 10000);

    [[nodiscard]] GraphicsPeerAcceptResult accept(
        GraphicsPeerInvitation& invitation,
        std::unique_ptr<GraphicsPeerProcess> pinnedProcess,
        int timeoutMs = 10000);

private:
    GraphicsSharedBroker& m_broker;
    std::atomic<GraphicsConnectionEpoch> m_nextEpoch{1U};
};

class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsFramePlanePeerSession final
{
public:
    ~GraphicsFramePlanePeerSession();
    GraphicsFramePlanePeerSession(const GraphicsFramePlanePeerSession&) = delete;
    GraphicsFramePlanePeerSession& operator=(const GraphicsFramePlanePeerSession&) = delete;

    [[nodiscard]] GraphicsPeerId peerId() const noexcept { return m_peerId; }
    [[nodiscard]] GraphicsConnectionEpoch epoch() const noexcept { return m_epoch; }
    [[nodiscard]] GraphicsPeerRole role() const noexcept { return m_role; }
    [[nodiscard]] std::uint64_t domainId() const noexcept { return m_domainId; }
    [[nodiscard]] const std::vector<GraphicsBackingClass>& classes() const noexcept { return m_classes; }
    [[nodiscard]] Ipc::IpcChannel* channel() noexcept { return m_channel.get(); }

    void close() noexcept;

private:
    friend class GraphicsFramePlanePeer;

    GraphicsFramePlanePeerSession(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        GraphicsPeerRole role,
        std::uint64_t domainId,
        std::vector<GraphicsBackingClass> classes,
        std::unique_ptr<Ipc::IpcChannel> channel) noexcept;

    GraphicsPeerId m_peerId = 0;
    GraphicsConnectionEpoch m_epoch = 0;
    GraphicsPeerRole m_role = GraphicsPeerRole::Producer;
    std::uint64_t m_domainId = 0;
    std::vector<GraphicsBackingClass> m_classes;
    std::unique_ptr<Ipc::IpcChannel> m_channel;
};

struct GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsPeerConnectResult
{
    std::unique_ptr<GraphicsFramePlanePeerSession> session;
    GraphicsPeerRejectReason rejectReason = GraphicsPeerRejectReason::None;
    QString errorMessage;

    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(session); }
};

class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsFramePlanePeer final
{
public:
    [[nodiscard]] static GraphicsPeerConnectResult connect(
        const QString& invitationToken,
        GraphicsPeerRole role,
        int timeoutMs = 10000);
};

} // namespace GraphicsFramePlane
