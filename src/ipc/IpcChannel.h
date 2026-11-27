#pragma once

#include "GraphicsEngineLocalIpcExport.h"
#include "ipc/RegionDescriptor.h"

#include <QByteArray>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

#ifdef Q_OS_WIN
class IpcChannelTests;
#endif

namespace Ipc
{
/**
 * @brief Bidirectional Host/worker message channel that can pass one region descriptor.
 *
 * Windows opens the Host side as a named pipe and duplicates a region handle
 * into the spawned peer process. POSIX uses an `AF_UNIX` socket pair created
 * before spawn and passes file descriptors with `SCM_RIGHTS`.
 *
 * The channel is full-duplex for one receiving thread and any number of sending
 * threads: sends are serialized internally so message frames never interleave.
 * `close()` is safe from any thread and wakes a blocked `receive()` promptly.
 * Every received message is one complete bounded frame from MessageFramer.
 */
class GRAPHICSENGINELOCALIPC_EXPORT IpcChannel final
{
public:
    enum class ReceiveStatus
    {
        Message,
        Timeout,
        Closed,
        Error,
    };

    struct Message
    {
        QByteArray payload;
        /** Present only when the sender attached a region descriptor. */
        std::optional<RegionDescriptor> descriptor;
    };

    /** A received payload borrowed from the duplex framer until the next pump. */
    struct RxFrameView
    {
        const char* data = nullptr;
        qsizetype size = 0;
        std::optional<RegionDescriptor> descriptor;
    };

    /** Prepare bounded receive storage and attach the channel to a duplex driver. */
    bool beginDuplex(QString* error);

    /** @brief Largest user payload accepted in one message. */
    static constexpr qint64 maximumPayloadBytes = 16LL * 1024 * 1024;

    ~IpcChannel();
    IpcChannel(const IpcChannel&) = delete;
    IpcChannel& operator=(const IpcChannel&) = delete;

    /**
     * @brief Creates the Host endpoint before the worker is spawned.
     * @details Windows creates an exclusive pipe (`FILE_FLAG_FIRST_PIPE_INSTANCE`)
     *  whose DACL admits only the current user and SYSTEM, so no other account
     *  can create or open it. The peer receives `childEndpoint()` and calls
     *  `connectChild`.
     */
    static std::unique_ptr<IpcChannel> createHost(QString* error);

    /** @brief Connects the child endpoint named by the Host. */
    static std::unique_ptr<IpcChannel> connectChild(const QString& endpoint, QString* error);

    /** @brief Opaque endpoint text passed to the child process as an argument. */
    [[nodiscard]] QString childEndpoint() const;

    /**
     * @brief Returns the pre-exec hook that hands the child end to a spawned process.
     * @details POSIX closes the Host end in the child and keeps the child end out of
     *  close-on-exec. Windows has no hook; the peer opens the named pipe itself.
     *  Callers that also need their own child setup must chain it after this hook
     *  instead of replacing their child process modifier.
     */
    bool childProcessSetup(std::function<void()>* setup, QString* error);

    /**
     * @brief Waits until the spawned peer has connected.
     * @param peerProcessId Expected peer process id. Windows verifies the
     *  connecting client against it, disconnects any other client without
     *  writing a frame, and keeps the pipe available for the real peer. A
     *  client that connects and closes immediately is reset, not fatal.
     *  Ignored on POSIX.
     */
    bool waitForPeer(qint64 peerProcessId, int timeoutMs, QString* error);

    /**
     * @brief Sends one complete message.
     * @details A failed or timed-out frame write closes the channel, so a
     *  truncated frame is never followed by the next frame's header. Each OS
     *  write is bounded by a 30-second timeout on Windows and POSIX.
     */
    bool send(const QByteArray& payload, QString* error);

    /**
     * @brief Sends one message and hands a duplicate of the region to the peer.
     * @details On Windows only the Host may attach a descriptor; the worker
     *  endpoint has no peer process to duplicate into. The Windows Host endpoint
     *  rejects a received descriptor message as a protocol error, so a worker
     *  cannot make it adopt or close an arbitrary handle. POSIX passes
     *  descriptors with `SCM_RIGHTS` in either direction.
     */
    bool sendWithDescriptor(const QByteArray& payload, const RegionDescriptor& descriptor, QString* error);

    /**
     * @brief Sends one message with a read-only restricted region descriptor.
     * @details Windows duplicates the handle with `FILE_MAP_READ` only (never
     *  `DUPLICATE_SAME_ACCESS`). POSIX verifies that `descriptor` is `O_RDONLY`
     *  with `fstat` size at least `descriptor.sizeBytes()` before transfer.
     */
    bool sendReadOnlyDescriptor(const QByteArray& payload, const RegionDescriptor& descriptor, QString* error);

    /**
     * @brief Receives one complete message within the deadline.
     * @details `Closed` means the peer ended the channel; `Timeout` leaves the
     *  channel usable. On Windows, a read completing during timeout cancellation
     *  still delivers its bytes. `Error` leaves it closed.
     */
    ReceiveStatus receive(Message* message, int timeoutMs, QString* error);

    [[nodiscard]] bool isClosed() const;
    void close();

private:
#ifdef Q_OS_WIN
    friend class ::IpcChannelTests;
    void setReadTimeoutHookForTest(std::function<void(void*)> hook);
#endif
    struct Impl;
    explicit IpcChannel(std::unique_ptr<Impl> impl);
    bool sendInternal(const QByteArray& payload, const RegionDescriptor* descriptor,
                      bool readOnlyDescriptor, QString* error);

    std::unique_ptr<Impl> _impl;
};
}
