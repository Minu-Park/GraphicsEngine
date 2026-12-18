#pragma once

#include "GraphicsEngineFramePlaneExport.h"
#include "backend/GraphicsSharedBroker.h"

#include "frameplane/FramePlaneValues.h"

#ifdef Q_OS_MACOS
struct kevent;
#endif

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace GraphicsFramePlane {

struct GraphicsPeerExitStatus
{
    bool exited = false;
    bool terminated = false;
    std::optional<std::int64_t> exitCode;
};

/**
 * Pins a spawned peer process by OS PID and observes its exit without polling.
 *
 * Precondition: the owner must pin the process immediately after spawn, on the
 * thread that owns the process object and before returning to its event loop,
 * so the process cannot be reaped or its PID reused before pinning.
 */
class GRAPHICSENGINEFRAMEPLANE_EXPORT GraphicsPeerProcess final
{
public:
    [[nodiscard]] static GraphicsResult<std::unique_ptr<GraphicsPeerProcess>> pin(
        std::uint64_t osProcessId,
        PlaneText* error = nullptr);

    ~GraphicsPeerProcess();
    GraphicsPeerProcess(const GraphicsPeerProcess&) = delete;
    GraphicsPeerProcess& operator=(const GraphicsPeerProcess&) = delete;
    GraphicsPeerProcess(GraphicsPeerProcess&&) = delete;
    GraphicsPeerProcess& operator=(GraphicsPeerProcess&&) = delete;

    [[nodiscard]] std::uint64_t osProcessId() const noexcept { return m_osProcessId; }
    [[nodiscard]] bool hasExited() const;
    [[nodiscard]] std::optional<GraphicsPeerExitStatus> exitStatus() const;

    /** Blocks until the process exits, timeoutMs elapses (< 0 waits indefinitely), or cancelWait() is called. */
    bool waitForExit(int timeoutMs);
    void cancelWait() noexcept;

    /** Constructs a GraphicsDeadEpochProof only when the pinned process has exited. */
    [[nodiscard]] std::optional<GraphicsDeadEpochProof> buildDeadEpochProof() const;

private:
    struct Impl;
    explicit GraphicsPeerProcess(std::uint64_t osProcessId, std::unique_ptr<Impl> impl) noexcept;
    bool pollExitLocked() const;
#ifdef Q_OS_MACOS
    bool applyExitEventLocked(const struct kevent& event) const;
#endif

    std::uint64_t m_osProcessId = 0;
    mutable std::mutex m_stateMutex;
    mutable GraphicsPeerExitStatus m_status;
    std::unique_ptr<Impl> m_impl;
};

} // namespace GraphicsFramePlane
