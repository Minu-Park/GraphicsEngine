#pragma once

#include "GraphicsEngineLocalIpcExport.h"
#include "ipc/RegionDescriptor.h"

#include <QByteArray>
#include <QFlags>
#include <QString>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class IpcChannelTests;

namespace Ipc
{
/** A received payload borrowed from the duplex framer until the next `IpcChannel::pumpDuplex` call. */
struct RxFrameView
{
    const char* data = nullptr;
    qsizetype size = 0;
    std::optional<RegionDescriptor> descriptor;
};

enum class DuplexEvent : quint32
{
    None = 0,
    ReadComplete = 1u << 0,
    WriteComplete = 1u << 1,
    Wake = 1u << 2,
    Timeout = 1u << 3,
    Closed = 1u << 4,
    Error = 1u << 5,
};
Q_DECLARE_FLAGS(DuplexEvents, DuplexEvent)
Q_DECLARE_OPERATORS_FOR_FLAGS(DuplexEvents)

/** Caller wait budget for a single `IpcChannel::pumpDuplex` invocation (`< 0` waits until an event). */
struct DuplexDeadline
{
    int timeoutMs = -1;
};

/** Compact non-allocating failure details reported by `IpcChannel::pumpDuplex`. */
struct IpcFailure
{
    enum class Kind : quint8
    {
        None = 0,
        InvalidArgument,
        Closed,
        PeerClosed,
        Timeout,
        ProtocolError,
        SystemError,
    };

    Kind kind = Kind::None;
    quint32 nativeCode = 0;
    const char* operation = nullptr;
};

/** One contiguous payload slice referenced by an outbound `TxCursor`. */
struct TxSlice
{
    const char* data = nullptr;
    std::size_t size = 0;
};

/** Caller-held outbound message cursor advanced incrementally across `IpcChannel::pumpDuplex` calls. */
struct TxCursor
{
    static constexpr std::size_t maxSlices = 8;

    std::array<TxSlice, maxSlices> slices{};
    std::size_t sliceCount = 0;
    RegionDescriptor descriptor;
    bool readOnlyDescriptor = false;

    std::size_t bytesSent = 0;
    std::size_t totalBytes = 0;
    std::array<char, 33> envelopeHeader{};
    std::size_t envelopeBytes = 0;
    bool prepared = false;
    bool descriptorDuplicated = false;
    quint64 duplicatedRemoteHandle = 0;

    [[nodiscard]] bool empty() const noexcept
    {
        return !prepared && sliceCount == 0 && !descriptor.valid();
    }
    [[nodiscard]] bool complete() const noexcept
    {
        return prepared && bytesSent >= totalBytes;
    }
    void reset() noexcept
    {
        slices.fill({});
        sliceCount = 0;
        descriptor.reset();
        readOnlyDescriptor = false;
        bytesSent = 0;
        totalBytes = 0;
        envelopeHeader.fill(0);
        envelopeBytes = 0;
        prepared = false;
        descriptorDuplicated = false;
        duplicatedRemoteHandle = 0;
    }
};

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

    using RxFrameView = Ipc::RxFrameView;
    using DuplexEvent = Ipc::DuplexEvent;
    using DuplexEvents = Ipc::DuplexEvents;
    using DuplexDeadline = Ipc::DuplexDeadline;
    using IpcFailure = Ipc::IpcFailure;
    using TxSlice = Ipc::TxSlice;
    using TxCursor = Ipc::TxCursor;
    static constexpr std::size_t maxTxSlices = TxCursor::maxSlices;

    /** Prepare bounded receive storage and attach the channel to a duplex driver. */
    bool beginDuplex(QString* error);

    /** Signal a waiting `pumpDuplex` call from any thread without allocating. */
    void wakeDuplex() noexcept;

    /**
     * Advance duplex reads and optional outbound cursor on one owning pump thread without heap
     * allocation. The first call after `beginDuplex()` binds the calling thread; any subsequent
     * call from another thread fails with `IpcFailure::Kind::InvalidArgument` without altering
     * channel state. `wakeDuplex()` and `close()` remain callable from any thread.
     */
    [[nodiscard]] DuplexEvents pumpDuplex(TxCursor* tx, RxFrameView* rx,
                                          DuplexDeadline deadline = {},
                                          IpcFailure* failure = nullptr) noexcept;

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
    friend class ::IpcChannelTests;
#ifdef Q_OS_WIN
    void setReadTimeoutHookForTest(std::function<void(void*)> hook);
    void setDuplexCloseCancelHookForTest(std::function<void()> hook);
    static std::unique_ptr<IpcChannel> createHostWithPipeQuotaForTest(
        quint32 outBytes, quint32 inBytes, QString* error);
    /** Creates the host pipe with explicit kernel quotas; createHost() uses 64 KiB each way. */
    static std::unique_ptr<IpcChannel> createHostWithPipeQuota(
        quint32 outBytes, quint32 inBytes, QString* error);
#else
    bool setSocketBufferSizesForTest(int sndBufBytes, int rcvBufBytes,
                                     int* actualSndBuf, int* actualRcvBuf, QString* error);
    bool getSocketBufferSizesForTest(int* actualSndBuf, int* actualRcvBuf, QString* error) const;
#endif
    [[nodiscard]] qsizetype bufferedReceiveBytesForTest() const noexcept;
    void setDuplexReadSuppressedForTest(bool suppressed) noexcept;
    [[nodiscard]] bool hasPendingDuplexWriteForTest() const noexcept;
    [[nodiscard]] bool isWaitingInDuplexPumpForTest() const noexcept;
    void setWriteNoProgressTimeoutForTest(int timeoutMs) noexcept;
    struct Impl;
    explicit IpcChannel(std::unique_ptr<Impl> impl);
    bool sendInternal(const QByteArray& payload, const RegionDescriptor* descriptor,
                      bool readOnlyDescriptor, QString* error);

    std::unique_ptr<Impl> _impl;
};
}
