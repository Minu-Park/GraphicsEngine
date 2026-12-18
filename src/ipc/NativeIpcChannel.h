#pragma once

#include "ipc/IpcTransportTypes.h"

#ifdef GRAPHICSENGINE_NATIVE_IPC_TARGET
#include "GraphicsEngineNativeIpcExport.h"
#define GE_NATIVE_CHANNEL_EXPORT GRAPHICSENGINENATIVEIPC_EXPORT
#else
#define GE_NATIVE_CHANNEL_EXPORT
#endif

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace Ipc { class IpcChannel; }

namespace Ipc::native
{
class DuplexEvents
{
public:
    constexpr DuplexEvents(DuplexEvent event = DuplexEvent::None) noexcept
        : _bits(static_cast<std::uint32_t>(event)) {}
    [[nodiscard]] constexpr std::uint32_t bits() const noexcept { return _bits; }
    [[nodiscard]] constexpr bool testFlag(DuplexEvent event) const noexcept
    {
        const auto mask = static_cast<std::uint32_t>(event);
        return mask ? (_bits & mask) == mask : _bits == 0;
    }
    constexpr DuplexEvents& operator|=(DuplexEvent event) noexcept
    {
        _bits |= static_cast<std::uint32_t>(event);
        return *this;
    }
    friend constexpr DuplexEvents operator|(DuplexEvents events, DuplexEvent event) noexcept
    {
        return events |= event;
    }
    friend constexpr bool operator!=(DuplexEvents a, DuplexEvent b) noexcept
    {
        return a._bits != static_cast<std::uint32_t>(b);
    }

private:
    std::uint32_t _bits;
};

[[nodiscard]] constexpr DuplexEvents operator|(DuplexEvent a, DuplexEvent b) noexcept
{
    return DuplexEvents(a) | b;
}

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
class GE_NATIVE_CHANNEL_EXPORT IpcChannel final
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
        std::string payload;
        /** Present only when the sender attached a region descriptor. */
        std::optional<RegionDescriptor> descriptor;
    };

    using RxFrameView = Ipc::RxFrameView;
    using DuplexEvent = Ipc::DuplexEvent;
    using DuplexEvents = Ipc::native::DuplexEvents;
    using DuplexDeadline = Ipc::DuplexDeadline;
    using IpcFailure = Ipc::IpcFailure;
    using TxSlice = Ipc::TxSlice;
    using TxCursor = Ipc::TxCursor;
    static constexpr std::size_t maxTxSlices = TxCursor::maxSlices;

    /** Prepare bounded receive storage and attach the channel to a duplex driver. */
    bool beginDuplex(std::string* error);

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
    static constexpr std::int64_t maximumPayloadBytes = 16LL * 1024 * 1024;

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
    static std::unique_ptr<IpcChannel> createHost(std::string* error);

    /** @brief Connects the child endpoint named by the Host. */
    static std::unique_ptr<IpcChannel> connectChild(std::string_view endpoint, std::string* error);

    /** @brief Opaque endpoint text passed to the child process as an argument. */
    [[nodiscard]] std::string childEndpoint() const;

    /**
     * @brief Returns the pre-exec hook that hands the child end to a spawned process.
     * @details POSIX closes the Host end in the child and keeps the child end out of
     *  close-on-exec. Windows has no hook; the peer opens the named pipe itself.
     *  Callers that also need their own child setup must chain it after this hook
     *  instead of replacing their child process modifier.
     */
    bool childProcessSetup(std::function<void()>* setup, std::string* error);

    /**
     * @brief Waits until the spawned peer has connected.
     * @param peerProcessId Expected peer process id. Windows verifies the
     *  connecting client against it, disconnects any other client without
     *  writing a frame, and keeps the pipe available for the real peer. A
     *  client that connects and closes immediately is reset, not fatal.
     *  Ignored on POSIX.
     */
    bool waitForPeer(std::int64_t peerProcessId, int timeoutMs, std::string* error);

    /**
     * @brief Sends one complete message.
     * @details A failed or timed-out frame write closes the channel, so a
     *  truncated frame is never followed by the next frame's header. Each OS
     *  write is bounded by a 30-second timeout on Windows and POSIX.
     */
    bool send(std::string_view payload, std::string* error);

    /**
     * @brief Sends one message and hands a duplicate of the region to the peer.
     * @details On Windows only the Host may attach a descriptor; the worker
     *  endpoint has no peer process to duplicate into. The Windows Host endpoint
     *  rejects a received descriptor message as a protocol error, so a worker
     *  cannot make it adopt or close an arbitrary handle. POSIX passes
     *  descriptors with `SCM_RIGHTS` in either direction.
     */
    bool sendWithDescriptor(std::string_view payload, const RegionDescriptor& descriptor, std::string* error);

    /**
     * @brief Sends one message with a read-only restricted region descriptor.
     * @details Windows duplicates the handle with `FILE_MAP_READ` only (never
     *  `DUPLICATE_SAME_ACCESS`). POSIX verifies that `descriptor` is `O_RDONLY`
     *  with `fstat` size at least `descriptor.sizeBytes()` before transfer.
     */
    bool sendReadOnlyDescriptor(std::string_view payload, const RegionDescriptor& descriptor, std::string* error);

    /**
     * @brief Receives one complete message within the deadline.
     * @details `Closed` means the peer ended the channel; `Timeout` leaves the
     *  channel usable. On Windows, a read completing during timeout cancellation
     *  still delivers its bytes. `Error` leaves it closed.
     */
    ReceiveStatus receive(Message* message, int timeoutMs, std::string* error);

    [[nodiscard]] bool isClosed() const;
    void close();

private:
    friend class Ipc::IpcChannel;
#ifdef _WIN32
    // The existing Qt façade can forward its original UTF-16 path directly.
    static std::unique_ptr<IpcChannel> connectChildWide(const std::wstring& pipeName, std::string* error);
    void setReadTimeoutHookForTest(std::function<void(void*)> hook);
    void setDuplexCloseCancelHookForTest(std::function<void()> hook);
    /** Creates the host pipe with explicit kernel quotas; createHost() uses 64 KiB each way. */
    static std::unique_ptr<IpcChannel> createHostWithPipeQuota(
        std::uint32_t outBytes, std::uint32_t inBytes, std::string* error);
#else
    bool setSocketBufferSizesForTest(int sndBufBytes, int rcvBufBytes,
                                     int* actualSndBuf, int* actualRcvBuf, std::string* error);
    bool getSocketBufferSizesForTest(int* actualSndBuf, int* actualRcvBuf, std::string* error) const;
#endif
    [[nodiscard]] ChannelSize bufferedReceiveBytesForTest() const noexcept;
    void setDuplexReadSuppressedForTest(bool suppressed) noexcept;
    [[nodiscard]] bool hasPendingDuplexWriteForTest() const noexcept;
    [[nodiscard]] bool isWaitingInDuplexPumpForTest() const noexcept;
    void setWriteNoProgressTimeoutForTest(int timeoutMs) noexcept;
    struct Impl;
    explicit IpcChannel(std::unique_ptr<Impl> impl);
    bool sendInternal(std::string_view payload, const RegionDescriptor* descriptor,
                      bool readOnlyDescriptor, std::string* error);

    std::unique_ptr<Impl> _impl;
};
}

#undef GE_NATIVE_CHANNEL_EXPORT
