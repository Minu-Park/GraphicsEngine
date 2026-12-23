#include "ipc/NativeIpcChannel.h"

#include "ipc/IpcEnvelope.h"
#include "ipc/NativeMessageFramer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <limits>
#include <system_error>
#include <vector>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>
#include <unordered_map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace
{
using Ipc::ChannelSize;

// A fixed caller deadline; retries cannot reset the timeout budget.
class Deadline final
{
public:
    explicit Deadline(std::int64_t milliseconds)
        : _infinite(milliseconds < 0),
          _until(std::chrono::steady_clock::now() + std::chrono::milliseconds((std::max)(milliseconds, std::int64_t{0})))
    {
    }

    [[nodiscard]] bool hasExpired() const noexcept
    {
        return !_infinite && std::chrono::steady_clock::now() >= _until;
    }

    [[nodiscard]] std::int64_t remainingTime() const noexcept
    {
        if (_infinite) return -1;
        const auto left = _until - std::chrono::steady_clock::now();
        return left <= std::chrono::steady_clock::duration::zero() ? 0
            : std::chrono::ceil<std::chrono::milliseconds>(left).count();
    }

private:
    const bool _infinite;
    const std::chrono::steady_clock::time_point _until;
};
#ifdef _WIN32
std::wstring fromUtf8(std::string_view text)
{
    if (text.empty() || text.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return {};
    const auto size = static_cast<int>(text.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (length <= 0) return {};
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, result.data(), length) != length)
        return {};
    return result;
}
#else
int parseDescriptor(std::string_view text) noexcept
{
    constexpr std::string_view whitespace = " \t\r\n\v\f";
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return -1;
    text = text.substr(first, text.find_last_not_of(whitespace) - first + 1);
    if (text.front() == '+') {
        text.remove_prefix(1);
        if (text.empty() || text.front() < '0' || text.front() > '9') return -1;
    }
    int fd = -1;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), fd);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() ? fd : -1;
}
#endif
constexpr std::uint8_t kDescriptorFlag = 0x01;
// One read must fit the framer's bound for an incomplete frame plus one chunk.
constexpr int kReadChunkBytes = int(Ipc::native::MessageFramer::readChunkBytes);
constexpr ChannelSize kSendChunkBytes = 32 * 1024;
// Retry interval after macOS refuses a descriptor attachment for lack of receive room (EMSGSIZE).
constexpr std::int64_t kDescriptorRoomRetryMs = 1;
constexpr std::int64_t kSendTimeoutMs = 30000;
constexpr int kPeerConnectTimeoutMs = 10000;

std::string closedError()
{
    return "The IPC peer closed the channel.";
}

std::string systemError(const std::string& operation)
{
#ifdef _WIN32
    const auto code = GetLastError();
    return operation + " failed (" + std::to_string(code) + ").";
#else
    const auto code = errno;
    return operation + " failed: " + std::strerror(code) + ".";
#endif
}

#ifdef _WIN32
std::string win32Error(const std::string& operation, DWORD code)
{
    return operation + " failed (" + std::to_string(code) + ").";
}

/**
 * @brief Builds the pipe DACL that admits only the current user and SYSTEM.
 * @details Everyone and anonymous clients are deliberately absent. The caller
 *  frees the returned descriptor with `LocalFree` after `CreateNamedPipe`.
 */
bool currentUserSecurityDescriptor(PSECURITY_DESCRIPTOR* descriptor, std::string* error)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (error) *error = systemError("OpenProcessToken");
        return false;
    }
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<unsigned char> buffer(bytes);
    const bool read = bytes != 0
        && GetTokenInformation(token, TokenUser, buffer.data(), bytes, &bytes);
    const auto queryError = GetLastError();
    CloseHandle(token);
    if (!read) {
        if (error) *error = win32Error("GetTokenInformation", queryError);
        return false;
    }
    const PSID user = reinterpret_cast<const TOKEN_USER*>(buffer.data())->User.Sid;
    LPWSTR userText = nullptr;
    if (!ConvertSidToStringSidW(user, &userText)) {
        if (error) *error = systemError("ConvertSidToStringSid");
        return false;
    }
    const std::wstring sid(userText);
    const std::wstring sddl = L"O:" + sid + L"D:P(A;;GA;;;" + sid + L")(A;;GA;;;SY)";
    LocalFree(userText);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, descriptor, nullptr)) {
        if (error) *error = systemError(
            "ConvertStringSecurityDescriptorToSecurityDescriptor");
        return false;
    }
    return true;
}
#endif

void appendLittleEndian64(std::string& bytes, std::uint64_t value)
{
    std::array<char, 8> little;
    Ipc::detail::writeLittleEndian64(little.data(), value);
    bytes.append(little.data(), little.size());
}

std::uint64_t readLittleEndian64(const std::string& bytes, ChannelSize offset)
{
    return Ipc::detail::readLittleEndian64(bytes.data() + offset);
}

#ifdef _WIN32
bool brokenPipe(DWORD code)
{
    return code == ERROR_BROKEN_PIPE || code == ERROR_PIPE_NOT_CONNECTED || code == ERROR_NO_DATA;
}

int readPipeSome(HANDLE pipe, HANDLE readEvent, HANDLE closeEvent,
                 const std::atomic<bool>& closed, Ipc::native::MessageFramer& framer,
                 DWORD timeoutMs, std::string* error,
                 const std::function<void(void*)>& timeoutHook)
{
    char buffer[kReadChunkBytes];
    ResetEvent(readEvent);
    OVERLAPPED overlapped{};
    overlapped.hEvent = readEvent;
    DWORD received = 0;
    BOOL ok = ReadFile(pipe, buffer, sizeof(buffer), nullptr, &overlapped);
    DWORD code = ok ? ERROR_SUCCESS : GetLastError();
    bool timedOut = false;
    if (!ok && code == ERROR_IO_PENDING) {
        HANDLE events[2] = {readEvent, closeEvent};
        const DWORD wait = WaitForMultipleObjects(2, events, FALSE, timeoutMs);
        timedOut = (wait == WAIT_TIMEOUT);
        if (timedOut && timeoutHook) timeoutHook(overlapped.hEvent);
        if (wait == WAIT_OBJECT_0 + 1) {
            CancelIoEx(pipe, &overlapped);
            GetOverlappedResult(pipe, &overlapped, &received, TRUE);
            return -1;
        }
        if (wait != WAIT_OBJECT_0) {
            const std::string waitError = timedOut ? std::string{} : systemError("WaitForMultipleObjects");
            CancelIoEx(pipe, &overlapped);
            // The operation may have completed before cancellation. Always drain it
            // before the stack buffer, OVERLAPPED and event leave scope.
            ok = GetOverlappedResult(pipe, &overlapped, &received, TRUE);
            code = ok ? ERROR_SUCCESS : GetLastError();
            if (!timedOut) {
                if (closed.load(std::memory_order_acquire)) return -1;
                if (error) *error = waitError;
                return -2;
            }
        } else {
            ok = GetOverlappedResult(pipe, &overlapped, &received, FALSE);
            code = ok ? ERROR_SUCCESS : GetLastError();
        }
    } else if (ok) {
        ok = GetOverlappedResult(pipe, &overlapped, &received, FALSE);
        code = ok ? ERROR_SUCCESS : GetLastError();
    }
    if (closed.load(std::memory_order_acquire)) return -1;
    if (!ok) {
        if (timedOut && code == ERROR_OPERATION_ABORTED) return 0;
        if (brokenPipe(code)) return -1;
        SetLastError(code);
        if (error) *error = systemError("ReadFile");
        return -2;
    }
    if (received == 0) return -1;
    if (!framer.append(std::string_view(buffer, received), error)) return -2;
    return 1;
}

bool writePipeBytes(HANDLE pipe, HANDLE writeEvent, HANDLE closeEvent,
                    const std::atomic<bool>& closed, const std::string& bytes, std::string* error)
{
    std::int64_t offset = 0;
    while (offset < bytes.size()) {
        if (closed.load(std::memory_order_acquire)) {
            if (error) *error = closedError();
            return false;
        }
        ResetEvent(writeEvent);
        OVERLAPPED overlapped{};
        overlapped.hEvent = writeEvent;
        const DWORD chunk = DWORD(std::min<std::int64_t>(bytes.size() - offset, 1024 * 1024));
        DWORD written = 0;
        BOOL ok = WriteFile(pipe, bytes.data() + offset, chunk, nullptr, &overlapped);
        DWORD code = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && code == ERROR_IO_PENDING) {
            HANDLE events[2] = {writeEvent, closeEvent};
            const DWORD wait = WaitForMultipleObjects(2, events, FALSE, DWORD(kSendTimeoutMs));
            if (wait == WAIT_OBJECT_0 + 1) {
                CancelIoEx(pipe, &overlapped);
                GetOverlappedResult(pipe, &overlapped, &written, TRUE);
                if (error) *error = closedError();
                return false;
            }
            if (wait == WAIT_TIMEOUT) {
                CancelIoEx(pipe, &overlapped);
                GetOverlappedResult(pipe, &overlapped, &written, TRUE);
                if (error) *error = "The IPC channel write timed out.";
                return false;
            }
            if (wait != WAIT_OBJECT_0) {
                if (error) *error = systemError("WaitForMultipleObjects");
                CancelIoEx(pipe, &overlapped);
                GetOverlappedResult(pipe, &overlapped, &written, TRUE);
                return false;
            }
            ok = TRUE;
        }
        if (ok) {
            ok = GetOverlappedResult(pipe, &overlapped, &written, FALSE);
            code = ok ? ERROR_SUCCESS : GetLastError();
        }
        if (!ok) {
            if (closed.load(std::memory_order_acquire) || brokenPipe(code)
                || code == ERROR_OPERATION_ABORTED) {
                if (error) *error = closedError();
                return false;
            }
            SetLastError(code);
            if (error) *error = systemError("WriteFile");
            return false;
        }
        if (written == 0) {
            if (error) *error = "The IPC channel wrote no bytes.";
            return false;
        }
        offset += written;
    }
    return true;
}
#else
bool setSendTimeout(int fd)
{
    struct timeval timeout{};
    timeout.tv_sec = time_t(kSendTimeoutMs / 1000);
    timeout.tv_usec = suseconds_t((kSendTimeoutMs % 1000) * 1000);
    return ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0;
}

bool setFdNonBlockCloexec(int fd, std::string* error)
{
    const int fdFlags = ::fcntl(fd, F_GETFD);
    if (fdFlags < 0 || ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC) != 0) {
        if (error) *error = systemError("fcntl");
        return false;
    }
    const int statusFlags = ::fcntl(fd, F_GETFL);
    if (statusFlags < 0 || ::fcntl(fd, F_SETFL, statusFlags | O_NONBLOCK) != 0) {
        if (error) *error = systemError("fcntl");
        return false;
    }
    return true;
}

bool createNonBlockCloexecPipe(int pipeFds[2], std::string* error)
{
#if defined(__linux__) && (defined(_GNU_SOURCE) || defined(__USE_GNU))
    if (::pipe2(pipeFds, O_NONBLOCK | O_CLOEXEC) != 0) {
        if (error) *error = systemError("pipe2");
        return false;
    }
    return true;
#else
    if (::pipe(pipeFds) != 0) {
        if (error) *error = systemError("pipe");
        return false;
    }
    if (!setFdNonBlockCloexec(pipeFds[0], error) || !setFdNonBlockCloexec(pipeFds[1], error)) {
        ::close(pipeFds[0]);
        ::close(pipeFds[1]);
        pipeFds[0] = -1;
        pipeFds[1] = -1;
        return false;
    }
    return true;
#endif
}

bool sendSocketFrame(int fd, const std::atomic<bool>& closed, const std::string& frame,
                     int descriptor, std::string* error)
{
    // SIGPIPE would terminate the Host; suppress it per call on Linux and per
    // socket (SO_NOSIGPIPE) on macOS.
#ifdef __linux__
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    ChannelSize offset = 0;
    while (offset < frame.size()) {
        if (closed.load(std::memory_order_acquire)) {
            if (error) *error = closedError();
            return false;
        }
        const ChannelSize chunkBytes = std::min<ChannelSize>(kSendChunkBytes, frame.size() - offset);
        struct iovec iov{};
        iov.iov_base = const_cast<char*>(frame.data() + offset);
        iov.iov_len = size_t(chunkBytes);
        struct msghdr message{};
        message.msg_iov = &iov;
        message.msg_iovlen = 1;
        char control[CMSG_SPACE(sizeof(int))];
        if (descriptor >= 0 && offset == 0) {
            std::memset(control, 0, sizeof(control));
            message.msg_control = control;
            message.msg_controllen = sizeof(control);
            auto* header = CMSG_FIRSTHDR(&message);
            header->cmsg_level = SOL_SOCKET;
            header->cmsg_type = SCM_RIGHTS;
            header->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(header), &descriptor, sizeof(descriptor));
        }
        const ssize_t sent = ::sendmsg(fd, &message, flags);
        if (sent < 0) {
            if (errno == EINTR) continue;
            const int code = errno;
            if (error) {
                if (closed.load(std::memory_order_acquire)
                    || code == EPIPE || code == ECONNRESET || code == ESHUTDOWN || code == EBADF)
                    *error = closedError();
                else if (code == EAGAIN || code == EWOULDBLOCK)
                    *error = "The IPC channel write timed out.";
                else
                    *error = systemError("sendmsg");
            }
            return false;
        }
        if (sent == 0) {
            if (error) *error = closedError();
            return false;
        }
        offset += sent;
    }
    return true;
}

struct PendingDescriptorRing
{
    static constexpr size_t capacity = 256;
    std::array<int, capacity> fds{};
    size_t head = 0;
    size_t count = 0;

    [[nodiscard]] bool empty() const noexcept { return count == 0; }

    [[nodiscard]] bool push(int fd) noexcept
    {
        if (count >= capacity) return false;
        fds[(head + count) % capacity] = fd;
        ++count;
        return true;
    }

    [[nodiscard]] bool pop(int* fd) noexcept
    {
        if (count == 0) return false;
        *fd = fds[head];
        head = (head + 1) % capacity;
        --count;
        return true;
    }

    void closeAll() noexcept
    {
        while (count > 0) {
            const int fd = fds[head];
            head = (head + 1) % capacity;
            --count;
            if (fd >= 0) ::close(fd);
        }
        head = 0;
    }
};

void closeControlDescriptors(struct msghdr& message) noexcept
{
    for (auto* header = CMSG_FIRSTHDR(&message); header;
         header = CMSG_NXTHDR(&message, header)) {
        if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS) continue;
        if (header->cmsg_len < CMSG_LEN(0)) continue;
        const auto payloadBytes = size_t(header->cmsg_len - CMSG_LEN(0));
        const size_t count = payloadBytes / sizeof(int);
        const auto* base = reinterpret_cast<const char*>(CMSG_DATA(header));
        for (size_t index = 0; index < count; ++index) {
            int fd = -1;
            std::memcpy(&fd, base + index * sizeof(int), sizeof(fd));
            if (fd >= 0) ::close(fd);
        }
    }
}

bool adoptControlDescriptors(struct msghdr& message, PendingDescriptorRing& pendingDescriptors,
                             const char** errorReason) noexcept
{
    if (message.msg_flags & MSG_CTRUNC) {
        closeControlDescriptors(message);
        if (errorReason) *errorReason = "The IPC descriptor control data was truncated.";
        return false;
    }
    for (auto* header = CMSG_FIRSTHDR(&message); header;
         header = CMSG_NXTHDR(&message, header)) {
        if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS) continue;
        if (header->cmsg_len < CMSG_LEN(0)) continue;
        const auto payloadBytes = size_t(header->cmsg_len - CMSG_LEN(0));
        const size_t count = payloadBytes / sizeof(int);
        const auto* base = reinterpret_cast<const char*>(CMSG_DATA(header));
        for (size_t index = 0; index < count; ++index) {
            int receivedFd = -1;
            std::memcpy(&receivedFd, base + index * sizeof(int), sizeof(receivedFd));
            if (receivedFd < 0) continue;
#ifndef MSG_CMSG_CLOEXEC
            const int flags = ::fcntl(receivedFd, F_GETFD);
            if (flags >= 0) ::fcntl(receivedFd, F_SETFD, flags | FD_CLOEXEC);
#endif
            if (!pendingDescriptors.push(receivedFd)) {
                ::close(receivedFd);
                for (size_t rem = index + 1; rem < count; ++rem) {
                    int extraFd = -1;
                    std::memcpy(&extraFd, base + rem * sizeof(int), sizeof(extraFd));
                    if (extraFd >= 0) ::close(extraFd);
                }
                for (auto* next = CMSG_NXTHDR(&message, header); next;
                     next = CMSG_NXTHDR(&message, next)) {
                    if (next->cmsg_level != SOL_SOCKET || next->cmsg_type != SCM_RIGHTS) continue;
                    if (next->cmsg_len < CMSG_LEN(0)) continue;
                    const auto nextBytes = size_t(next->cmsg_len - CMSG_LEN(0));
                    const size_t nextCount = nextBytes / sizeof(int);
                    const auto* nextBase = reinterpret_cast<const char*>(CMSG_DATA(next));
                    for (size_t j = 0; j < nextCount; ++j) {
                        int extraFd = -1;
                        std::memcpy(&extraFd, nextBase + j * sizeof(int), sizeof(extraFd));
                        if (extraFd >= 0) ::close(extraFd);
                    }
                }
                if (errorReason) *errorReason = "Too many pending IPC descriptors.";
                return false;
            }
        }
    }
    return true;
}

bool parseSocketBody(const std::string& body, Ipc::native::IpcChannel::Message* message,
                     PendingDescriptorRing* pendingDescriptors, std::string* error)
{
    if (body.empty()) {
        if (error) *error = "The IPC message has no flags.";
        return false;
    }
    const std::uint8_t flags = std::uint8_t(body.at(0));
    if ((flags & ~kDescriptorFlag) != 0) {
        if (error) *error = "The IPC message has unknown flags.";
        return false;
    }
    ChannelSize offset = 1;
    std::uint64_t sizeBytes = 0;
    if (flags & kDescriptorFlag) {
        if (body.size() < offset + 8) {
            if (error) *error = "The IPC descriptor header is truncated.";
            return false;
        }
        sizeBytes = readLittleEndian64(body, offset);
        offset += 8;
        if (pendingDescriptors->empty()) {
            if (error) *error = "The IPC descriptor is missing.";
            return false;
        }
    }
    if (body.size() - offset > size_t(Ipc::native::IpcChannel::maximumPayloadBytes)) {
        if (error) *error = "The IPC payload exceeds the 16 MiB limit.";
        return false;
    }
    message->payload = body.substr(offset);
    if (flags & kDescriptorFlag) {
        int fd = -1;
        if (!pendingDescriptors->pop(&fd)) {
            if (error) *error = "The IPC descriptor is missing.";
            return false;
        }
        message->descriptor.emplace(Ipc::RegionDescriptor::adopt(fd, sizeBytes));
    }
    return true;
}
#endif
} // namespace

namespace Ipc::native
{
struct IpcChannel::Impl
{
#ifndef _WIN32
    // Registry of host channels by the child's socket fd. Lock order: hostChildMutex() before stateMutex.
    // It lives in Impl because the type is private to IpcChannel.
    static std::mutex& hostChildMutex() noexcept
    {
        static auto* const mutex = new std::mutex();
        return *mutex;
    }
    static std::unordered_map<int, Impl*>& hostChildFds() noexcept
    {
        static auto* const fds = new std::unordered_map<int, Impl*>();
        return *fds;
    }
#endif

    std::string endpoint;
    std::atomic<bool> closed{false};
    std::mutex stateMutex;
    std::mutex sendMutex;
    std::condition_variable handleIdleCv;
    int activeIoUsers = 0;
    MessageFramer framer{maximumPayloadBytes + 64};
    // The duplex reader owns this storage for its entire attached lifetime.
    static constexpr size_t duplexReceiveCapacity = size_t(maximumPayloadBytes + 64
        + MessageFramer::headerBytes + MessageFramer::readChunkBytes);
    std::unique_ptr<char[]> duplexReceiveStorage;
    size_t duplexReceiveSize = 0;
    size_t duplexConsumed = 0;
    bool duplex = false;

    // Called only by the duplex owner after invalidating the previous view.
    void compactDuplexReceive() noexcept
    {
        if (!duplexConsumed) return;
        duplexReceiveSize -= duplexConsumed;
        std::memmove(duplexReceiveStorage.get(),
                     duplexReceiveStorage.get() + duplexConsumed, duplexReceiveSize);
        duplexConsumed = 0;
    }

    using DuplexFrameState = detail::EnvelopeState;
    static_assert(MessageFramer::defaultMagic == detail::envelopeMagic
        && MessageFramer::defaultVersion == detail::envelopeVersion
        && MessageFramer::headerBytes == detail::envelopeBytes);

    [[nodiscard]] DuplexFrameState inspectDuplexFrame(size_t& size) const noexcept
    {
        return detail::inspectEnvelope(duplexReceiveStorage.get(), duplexReceiveSize,
            maximumPayloadBytes + 64, detail::envelopeMagic, detail::envelopeVersion, size);
    }

    /** True when a frame that was not delivered yet is complete. */
    [[nodiscard]] bool hasCompleteDuplexFrame() const noexcept
    {
        size_t size = 0;
        return detail::inspectEnvelope(duplexReceiveStorage.get() + duplexConsumed, duplexReceiveSize - duplexConsumed,
            maximumPayloadBytes + 64, detail::envelopeMagic, detail::envelopeVersion, size) == DuplexFrameState::Complete;
    }

    DuplexFrameState peekDuplexFrame(const char** body, size_t* size) noexcept
    {
        const auto state = inspectDuplexFrame(*size);
        if (state == DuplexFrameState::Complete) {
            *body = duplexReceiveStorage.get() + detail::envelopeBytes;
            duplexConsumed = detail::envelopeBytes + *size;
        }
        return state;
    }

    DuplexFrameState extractBufferedDuplexFrame(RxFrameView* rx, IpcFailure* failure) noexcept
    {
        const char* body = nullptr;
        size_t bodySize = 0;
        const auto state = peekDuplexFrame(&body, &bodySize);
        if (state == DuplexFrameState::Incomplete) return DuplexFrameState::Incomplete;
        if (state == DuplexFrameState::Invalid) {
            duplexReceiveSize = 0;
            duplexConsumed = 0;
            if (failure) {
                *failure = {IpcFailure::Kind::ProtocolError, 0, "Invalid IPC message header."};
            }
            return DuplexFrameState::Invalid;
        }
        if (bodySize == 0) {
            if (failure) {
                *failure = {IpcFailure::Kind::ProtocolError, 0, "The IPC message has no flags."};
            }
            return DuplexFrameState::Invalid;
        }
        const std::uint8_t flags = std::uint8_t(body[0]);
        if ((flags & ~kDescriptorFlag) != 0) {
            if (failure) {
                *failure = {IpcFailure::Kind::ProtocolError, 0, "The IPC message has unknown flags."};
            }
            return DuplexFrameState::Invalid;
        }
        size_t offset = 1;
        std::uint64_t sizeBytes = 0;
        if (flags & kDescriptorFlag) {
#ifdef _WIN32
            if (host) {
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "The IPC Host endpoint does not accept region descriptors."};
                }
                return DuplexFrameState::Invalid;
            }
            if (bodySize < offset + 8) {
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "The IPC descriptor header is truncated."};
                }
                return DuplexFrameState::Invalid;
            }
            sizeBytes = Ipc::detail::readLittleEndian64(body + offset);
            offset += 8;
            if (bodySize < offset + 8) {
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "The IPC descriptor handle is truncated."};
                }
                return DuplexFrameState::Invalid;
            }
            const std::uint64_t value = Ipc::detail::readLittleEndian64(
                body + offset);
            offset += 8;
            const auto handle = reinterpret_cast<HANDLE>(std::uintptr_t(value));
            if (handle == RegionDescriptor::invalidHandle) {
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "The IPC descriptor handle is invalid."};
                }
                return DuplexFrameState::Invalid;
            }
            rx->descriptor.emplace(RegionDescriptor::adopt(handle, sizeBytes));
#else
            if (bodySize < offset + 8) {
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "The IPC descriptor header is truncated."};
                }
                return DuplexFrameState::Invalid;
            }
            sizeBytes = Ipc::detail::readLittleEndian64(body + offset);
            offset += 8;
            int fd = -1;
            if (!pendingDescriptors.pop(&fd)) {
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "The IPC descriptor is missing."};
                }
                return DuplexFrameState::Invalid;
            }
            rx->descriptor.emplace(RegionDescriptor::adopt(fd, sizeBytes));
#endif
        }
        const size_t payloadSize = bodySize - offset;
        if (payloadSize > size_t(maximumPayloadBytes)) {
            rx->descriptor.reset();
            if (failure) {
                *failure = {IpcFailure::Kind::ProtocolError, 0,
                    "The IPC payload exceeds the 16 MiB limit."};
            }
            return DuplexFrameState::Invalid;
        }
        rx->data = body + offset;
        rx->size = ChannelSize(payloadSize);
        return DuplexFrameState::Complete;
    }

    bool eofObserved = false;
    std::uint32_t eofFailureCode = 0;
    const char* eofFailureOp = "eof";
    bool localCloseDrained = false;
    bool hasPumpThreadId = false;
    std::thread::id pumpThreadId{};
    std::atomic<bool> duplexReady{false};
    std::atomic<bool> readSuppressedForTest{false};
    std::atomic<bool> writePendingForTest{false};
    std::atomic<bool> waitingInDuplexPumpForTest{false};
    bool preferWriteFirst = false;
    bool writeNoProgressActive = false;
    std::chrono::steady_clock::time_point writeNoProgressDeadline{};
    int writeNoProgressTimeoutMs = int(kSendTimeoutMs);
    static constexpr size_t duplexWriteChunkBytes = 64 * 1024;
#ifndef _WIN32
    alignas(cmsghdr) char duplexAncillary[CMSG_SPACE(sizeof(int) * 32)]{};
#endif
#ifdef _WIN32
    HANDLE pipe = nullptr;
    HANDLE peerProcess = nullptr;
    HANDLE readEvent = nullptr;
    HANDLE writeEvent = nullptr;
    HANDLE workEvent = nullptr;
    HANDLE closeEvent = nullptr;
    std::unique_ptr<char[]> duplexWriteBuffer;
    OVERLAPPED readOverlapped{};
    bool readPending = false;
    OVERLAPPED writeOverlapped{};
    bool writePending = false;
    std::function<void(void*)> readTimeoutHook;
    std::function<void()> duplexCloseCancelHook;
    bool host = false;
    bool peerVerified = false;
#else
    int fd = -1;
    int childFd = -1;
    int closePipe[2] = {-1, -1};
    int workPipe[2] = {-1, -1};
    bool childConfigured = false;
    bool seqpacket = false;
    PendingDescriptorRing pendingDescriptors;
#endif

    ~Impl()
    {
        close();
        std::unique_lock<std::mutex> lock(stateMutex);
        handleIdleCv.wait(lock, [this] { return activeIoUsers == 0; });
#ifdef _WIN32
        if (readEvent) {
            CloseHandle(readEvent);
            readEvent = nullptr;
        }
        if (writeEvent) {
            CloseHandle(writeEvent);
            writeEvent = nullptr;
        }
        if (workEvent) {
            CloseHandle(workEvent);
            workEvent = nullptr;
        }
        if (closeEvent) {
            CloseHandle(closeEvent);
            closeEvent = nullptr;
        }
#else
        pendingDescriptors.closeAll();
        if (closePipe[0] >= 0) {
            ::close(closePipe[0]);
            closePipe[0] = -1;
        }
        if (closePipe[1] >= 0) {
            ::close(closePipe[1]);
            closePipe[1] = -1;
        }
        if (workPipe[0] >= 0) {
            ::close(workPipe[0]);
            workPipe[0] = -1;
        }
        if (workPipe[1] >= 0) {
            ::close(workPipe[1]);
            workPipe[1] = -1;
        }
#endif
        framer.clear();
    }

    bool initEvents(std::string* error)
    {
#ifdef _WIN32
        readEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        writeEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        workEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        closeEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!readEvent || !writeEvent || !workEvent || !closeEvent) {
            if (error) *error = systemError("CreateEvent");
            return false;
        }
        return true;
#else
        if (!createNonBlockCloexecPipe(closePipe, error)) {
            return false;
        }
        if (!createNonBlockCloexecPipe(workPipe, error)) {
            ::close(closePipe[0]);
            ::close(closePipe[1]);
            closePipe[0] = -1;
            closePipe[1] = -1;
            return false;
        }
        return true;
#endif
    }

#ifdef _WIN32
    void reapWindowsDuplex(HANDLE targetPipe, const std::function<void()>* hook = nullptr) noexcept
    {
        if (!targetPipe) return;
        if ((readPending || writePending) && hook && *hook) {
            (*hook)();
        } else if ((readPending || writePending) && !hook && duplexCloseCancelHook) {
            duplexCloseCancelHook();
        }
        if (readPending) {
            CancelIoEx(targetPipe, &readOverlapped);
            DWORD received = 0;
            const BOOL ok = GetOverlappedResult(targetPipe, &readOverlapped, &received, TRUE);
            readPending = false;
            if (readEvent) ResetEvent(readEvent);
            if (ok && received > 0) {
                duplexReceiveSize += size_t(received);
            }
        }
        if (writePending) {
            CancelIoEx(targetPipe, &writeOverlapped);
            DWORD written = 0;
            GetOverlappedResult(targetPipe, &writeOverlapped, &written, TRUE);
            writePending = false;
            writePendingForTest.store(false, std::memory_order_release);
            if (writeEvent) ResetEvent(writeEvent);
        }
    }
#endif

    void closeHandlesLocked()
    {
#ifdef _WIN32
        reapWindowsDuplex(pipe);
        if (pipe) {
            CloseHandle(pipe);
            pipe = nullptr;
        }
        if (peerProcess) {
            CloseHandle(peerProcess);
            peerProcess = nullptr;
        }
#else
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
        if (!duplex || !hasCompleteDuplexFrame()) {
            pendingDescriptors.closeAll();
        }
#endif
    }

    struct IoGuard
    {
        Impl* impl = nullptr;
#ifdef _WIN32
        HANDLE pipe = nullptr;
        HANDLE peerProcess = nullptr;
        bool peerVerified = false;
#else
        int fd = -1;
        int wakeFd = -1;
#endif
        bool active = false;

        /** Leaves the I/O section early; the last user out of a closed channel frees the handles. */
        void release()
        {
            if (!active || !impl) return;
            active = false;
            std::lock_guard<std::mutex> lock(impl->stateMutex);
            --impl->activeIoUsers;
            if (impl->activeIoUsers == 0) {
                if (impl->closed.load(std::memory_order_acquire)) {
                    impl->closeHandlesLocked();
                }
                impl->handleIdleCv.notify_all();
            }
        }

        ~IoGuard() { release(); }
    };

    bool acquireIo(IoGuard& guard, bool* duplexRefused = nullptr)
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        if (duplexRefused && duplex) {
            *duplexRefused = true;
            return false;
        }
#ifdef _WIN32
        if (closed.load(std::memory_order_acquire) || !pipe) return false;
        guard.pipe = pipe;
        guard.peerProcess = peerProcess;
        guard.peerVerified = peerVerified;
#else
        if (closed.load(std::memory_order_acquire) || fd < 0) return false;
        guard.fd = fd;
        guard.wakeFd = closePipe[0];
#endif
        ++activeIoUsers;
        guard.impl = this;
        guard.active = true;
        return true;
    }

    bool acquireDuplexIo(IoGuard& guard)
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        if (!duplex || closed.load(std::memory_order_acquire)) return false;
#ifdef _WIN32
        if (!pipe) return false;
        guard.pipe = pipe;
        guard.peerProcess = peerProcess;
        guard.peerVerified = peerVerified;
#else
        if (fd < 0) return false;
        guard.fd = fd;
        guard.wakeFd = closePipe[0];
#endif
        ++activeIoUsers;
        guard.impl = this;
        guard.active = true;
        return true;
    }

    void close();
};

#ifdef _WIN32
void IpcChannel::setReadTimeoutHookForTest(std::function<void(void*)> hook)
{
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    _impl->readTimeoutHook = std::move(hook);
}

void IpcChannel::setDuplexCloseCancelHookForTest(std::function<void()> hook)
{
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    _impl->duplexCloseCancelHook = std::move(hook);
}
#endif

void IpcChannel::Impl::close()
{
#ifndef _WIN32
    std::lock_guard<std::mutex> registryLock(Impl::hostChildMutex());
#endif
    std::lock_guard<std::mutex> lock(stateMutex);
    const bool alreadyClosed = closed.exchange(true, std::memory_order_acq_rel);
#ifdef _WIN32
    if (!alreadyClosed) {
        if (closeEvent) SetEvent(closeEvent);
        if (!duplex && pipe) CancelIoEx(pipe, nullptr);
    }
    if (activeIoUsers == 0) {
        reapWindowsDuplex(pipe);
        closeHandlesLocked();
    }
#else
    if (!alreadyClosed) {
        if (closePipe[1] >= 0) {
            const char byte = 1;
            for (;;) {
                const ssize_t wrote = ::write(closePipe[1], &byte, 1);
                if (wrote < 0 && errno == EINTR) continue;
                break;
            }
        }
        if (fd >= 0) {
            ::shutdown(fd, SHUT_RDWR);
        }
        if (childFd >= 0) {
            Impl::hostChildFds().erase(childFd);
            ::close(childFd);
            childFd = -1;
        }
    }
    if (activeIoUsers == 0) {
        closeHandlesLocked();
    }
#endif
}

IpcChannel::IpcChannel(std::unique_ptr<Impl> impl)
    : _impl(std::move(impl))
{
}

IpcChannel::~IpcChannel()
{
    close();
}

std::unique_ptr<IpcChannel> IpcChannel::createHost(std::string* error)
{
#ifdef _WIN32
    return createHostWithPipeQuota(64 * 1024, 64 * 1024, error);
#else
    auto impl = std::make_unique<Impl>();
    if (!impl->initEvents(error)) return {};
#ifdef __APPLE__
    // Darwin's AF_UNIX implementation does not provide SOCK_SEQPACKET, so the
    // channel uses SOCK_STREAM and relies on the shared length-prefixed framer
    // for message boundaries. Linux uses SOCK_SEQPACKET.
    constexpr int socketType = SOCK_STREAM;
    constexpr int socketFlags = 0;
#elif defined(__linux__)
    constexpr int socketType = SOCK_SEQPACKET;
    constexpr int socketFlags = SOCK_CLOEXEC;
#else
    constexpr int socketType = SOCK_SEQPACKET;
    constexpr int socketFlags = 0;
#endif
    // Unlike a named pipe, an unnamed socket pair has no name another process
    // can resolve and no listening endpoint it can connect to; only the peer
    // that inherits the child end before exec can use the channel.
    int descriptors[2] = {-1, -1};
    if (::socketpair(AF_UNIX, socketType | socketFlags, 0, descriptors) != 0) {
        if (error) *error = systemError("socketpair");
        return {};
    }
#if !defined(__linux__)
    // Darwin and other POSIX systems have no SOCK_CLOEXEC. Mark both ends
    // before returning so no concurrent exec can inherit either of them; the
    // child modifier clears the flag on the child end before its own exec.
    for (const int descriptor : descriptors) {
        const int flags = ::fcntl(descriptor, F_GETFD);
        if (flags < 0 || ::fcntl(descriptor, F_SETFD, flags | FD_CLOEXEC) != 0) {
            const auto markError = systemError("fcntl");
            ::close(descriptors[0]);
            ::close(descriptors[1]);
            if (error) *error = markError;
            return {};
        }
    }
#endif
    if (!setSendTimeout(descriptors[0]) || !setSendTimeout(descriptors[1])) {
        const auto timeoutError = systemError("setsockopt");
        ::close(descriptors[0]);
        ::close(descriptors[1]);
        if (error) *error = timeoutError;
        return {};
    }
    impl->fd = descriptors[0];
    impl->childFd = descriptors[1];
    impl->seqpacket = (socketType == SOCK_SEQPACKET);
#ifdef __APPLE__
    const int enabled = 1;
    ::setsockopt(impl->fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
    ::setsockopt(impl->childFd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
    impl->endpoint = std::to_string(impl->childFd);
    {
        std::lock_guard<std::mutex> registryLock(Impl::hostChildMutex());
        Impl::hostChildFds()[impl->childFd] = impl.get();
    }
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::move(impl)));
#endif
}

std::unique_ptr<IpcChannel> IpcChannel::connectChild(std::string_view endpoint, std::string* error)
{
#ifdef _WIN32
    const auto wide = fromUtf8(endpoint);
    if (wide.empty()) {
        if (error) *error = "The IPC child endpoint is invalid.";
        return {};
    }
    auto channel = connectChildWide(wide, error);
    if (channel) channel->_impl->endpoint = endpoint;
    return channel;
#else
    auto impl = std::make_unique<Impl>();
    if (!impl->initEvents(error)) return {};
    const int fd = parseDescriptor(endpoint);
    if (fd < 0) {
        if (error) *error = "The IPC child endpoint is invalid.";
        return {};
    }
    {
        std::lock_guard<std::mutex> registryLock(Impl::hostChildMutex());
        const auto it = Impl::hostChildFds().find(fd);
        if (it != Impl::hostChildFds().end()) {
            Impl* const owner = it->second;
            std::lock_guard<std::mutex> ownerLock(owner->stateMutex);
            if (owner->closed.load(std::memory_order_acquire) || owner->childFd != fd) {
                if (error) *error = closedError();
                return {};
            }
            owner->childFd = -1;
            Impl::hostChildFds().erase(it);
        }
    }
    int type = 0;
    socklen_t typeBytes = sizeof(type);
    if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &typeBytes) != 0) {
        if (error) *error = systemError("getsockopt");
        return {};
    }
#ifdef __APPLE__
    const int enabled = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
    if (!setSendTimeout(fd)) {
        const auto timeoutError = systemError("setsockopt");
        ::close(fd);
        if (error) *error = timeoutError;
        return {};
    }
    impl->fd = fd;
    impl->seqpacket = (type == SOCK_SEQPACKET);
    impl->endpoint = endpoint;
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::move(impl)));
#endif
}

#ifdef _WIN32
std::unique_ptr<IpcChannel> IpcChannel::connectChildWide(const std::wstring& pipeName, std::string* error)
{
    auto impl = std::make_unique<Impl>();
    if (!impl->initEvents(error)) return {};
    // A refused squatter can briefly hold the single Host instance. Wait for
    // the Host to free it instead of failing the intended child, which closes
    // the denial-of-service window a name guess alone would otherwise open.
    Deadline deadline(kPeerConnectTimeoutMs);
    while (true) {
        impl->pipe = CreateFileW(pipeName.c_str(),
            GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (impl->pipe != INVALID_HANDLE_VALUE) break;
        const DWORD code = GetLastError();
        const std::int64_t remaining = deadline.remainingTime();
        if (code != ERROR_PIPE_BUSY || remaining <= 0) {
            impl->pipe = nullptr;
            if (error) *error = win32Error("CreateFile", code);
            return {};
        }
        if (!WaitNamedPipeW(pipeName.c_str(),
                DWORD(std::min<std::int64_t>(remaining, 0x7fffffff)))) {
            const DWORD waitCode = GetLastError();
            impl->pipe = nullptr;
            if (error) *error = win32Error("WaitNamedPipe", waitCode);
            return {};
        }
    }
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::move(impl)));
}
#endif

std::string IpcChannel::childEndpoint() const
{
    return _impl->endpoint;
}

bool IpcChannel::childProcessSetup(std::function<void()>* setup, std::string* error)
{
    if (!setup) {
        if (error) *error = "The IPC child setup target is null.";
        return false;
    }
    if (*setup) {
        if (error) *error = "The IPC child setup target is already set.";
        return false;
    }
#ifdef _WIN32
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (error) *error = closedError();
        return false;
    }
    if (error) error->clear();
    return true;
#else
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    if (_impl->closed.load(std::memory_order_acquire) || _impl->childFd < 0) {
        if (error) *error = "The IPC child endpoint is unavailable.";
        return false;
    }
    {
        const int parentFd = _impl->fd;
        const int childFd = _impl->childFd;
        // Runs in the forked child before exec: close the Host end so the child
        // alone sees its own end close, and keep the child end out of close-on-exec.
        *setup = [parentFd, childFd] {
            ::close(parentFd);
            const int flags = ::fcntl(childFd, F_GETFD);
            if (flags >= 0) ::fcntl(childFd, F_SETFD, flags & ~FD_CLOEXEC);
        };
    }
    _impl->childConfigured = true;
    if (error) error->clear();
    return true;
#endif
}

bool IpcChannel::waitForPeer(std::int64_t peerProcessId, int timeoutMs, std::string* error)
{
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (error) *error = closedError();
        return false;
    }
#ifdef _WIN32
    if (peerProcessId <= 0 || std::uint64_t(peerProcessId) > MAXDWORD) {
        if (error) *error = "The IPC peer process id is invalid.";
        return false;
    }
    Impl::IoGuard io;
    if (!_impl->acquireIo(io)) {
        if (error) *error = closedError();
        return false;
    }
    const DWORD expectedProcessId = DWORD(peerProcessId);
    Deadline deadline(std::max(0, timeoutMs));
    DWORD rejectedProcessId = 0;
    while (true) {
        if (_impl->closed.load(std::memory_order_acquire)) {
            if (error) *error = closedError();
            return false;
        }
        const std::int64_t remaining = deadline.remainingTime();
        if (remaining <= 0) {
            if (error) {
                *error = rejectedProcessId
                    ? "The IPC peer did not connect in time (rejected client process "
                        + std::to_string(rejectedProcessId) + ", expected process "
                        + std::to_string(expectedProcessId) + ")."
                    : "The IPC peer did not connect in time.";
            }
            return false;
        }
        OVERLAPPED overlapped{};
        overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!overlapped.hEvent) {
            if (error) *error = systemError("CreateEvent");
            return false;
        }
        BOOL connected = ConnectNamedPipe(io.pipe, &overlapped);
        DWORD code = connected ? ERROR_SUCCESS : GetLastError();
        if (!connected && code == ERROR_IO_PENDING) {
            HANDLE events[2] = {overlapped.hEvent, _impl->closeEvent};
            const DWORD wait = WaitForMultipleObjects(2, events, FALSE,
                DWORD(std::min<std::int64_t>(remaining, 0x7fffffff)));
            if (wait == WAIT_OBJECT_0 + 1) {
                CancelIoEx(io.pipe, &overlapped);
                DWORD transferred = 0;
                GetOverlappedResult(io.pipe, &overlapped, &transferred, TRUE);
                CloseHandle(overlapped.hEvent);
                if (error) *error = closedError();
                return false;
            }
            if (wait == WAIT_TIMEOUT) {
                CancelIoEx(io.pipe, &overlapped);
                DWORD transferred = 0;
                GetOverlappedResult(io.pipe, &overlapped, &transferred, TRUE);
                CloseHandle(overlapped.hEvent);
                if (error) *error = "The IPC peer did not connect in time.";
                return false;
            }
            if (wait != WAIT_OBJECT_0) {
                const auto waitErr = systemError("WaitForMultipleObjects");
                CancelIoEx(io.pipe, &overlapped);
                DWORD transferred = 0;
                GetOverlappedResult(io.pipe, &overlapped, &transferred, TRUE);
                CloseHandle(overlapped.hEvent);
                if (error) *error = waitErr;
                return false;
            }
            DWORD transferred = 0;
            connected = GetOverlappedResult(io.pipe, &overlapped, &transferred, FALSE);
            code = connected ? ERROR_SUCCESS : GetLastError();
        }
        CloseHandle(overlapped.hEvent);
        DWORD clientProcessId = 0;
        if (!connected && code == ERROR_NO_DATA) {
            // A client connected and closed before the connect call. If a new
            // client already attached, verify it below; otherwise reset the
            // stale instance and keep waiting instead of failing the peer.
            if (!GetNamedPipeClientProcessId(io.pipe, &clientProcessId)) {
                DisconnectNamedPipe(io.pipe);
                continue;
            }
        } else {
            if (!connected && code != ERROR_PIPE_CONNECTED) {
                if (error) *error = systemError("ConnectNamedPipe");
                return false;
            }
            if (!GetNamedPipeClientProcessId(io.pipe, &clientProcessId)) {
                const auto verifyError = systemError("GetNamedPipeClientProcessId");
                // An unverified client must never receive a frame.
                io.release();
                _impl->close();
                if (error) *error = verifyError;
                return false;
            }
        }
        if (clientProcessId == expectedProcessId) break;
        // A process of the same user connected first. Refuse it without
        // writing anything and free the instance for the intended child.
        rejectedProcessId = clientProcessId;
        if (!DisconnectNamedPipe(io.pipe)) {
            const DWORD disconnectCode = GetLastError();
            // The refused client may have closed first; the instance is then
            // already free for the next connect attempt.
            if (disconnectCode == ERROR_PIPE_NOT_CONNECTED) continue;
            const auto disconnectError = systemError("DisconnectNamedPipe");
            io.release();
            _impl->close();
            if (error) *error = disconnectError;
            return false;
        }
    }
    HANDLE peerHandle = OpenProcess(PROCESS_DUP_HANDLE, FALSE, expectedProcessId);
    if (!peerHandle) {
        if (error) *error = systemError("OpenProcess");
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        if (_impl->closed.load(std::memory_order_acquire)) {
            CloseHandle(peerHandle);
            if (error) *error = closedError();
            return false;
        }
        _impl->peerProcess = peerHandle;
        _impl->peerVerified = true;
    }
    if (error) error->clear();
    return true;
#else
    (void)timeoutMs;
    const bool sameProcess = (peerProcessId == std::int64_t(::getpid()));
    if (!sameProcess) {
        std::lock_guard<std::mutex> registryLock(Impl::hostChildMutex());
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        // The peer inherited its end before exec; the Host no longer needs it.
        if (_impl->childFd >= 0) {
            Impl::hostChildFds().erase(_impl->childFd);
            ::close(_impl->childFd);
            _impl->childFd = -1;
        }
    }
    if (error) error->clear();
    return true;
#endif
}

#ifdef _WIN32
std::unique_ptr<IpcChannel> IpcChannel::createHostWithPipeQuota(
    std::uint32_t outBytes, std::uint32_t inBytes, std::string* error)
{
    auto impl = std::make_unique<Impl>();
    if (!impl->initEvents(error)) return {};
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!currentUserSecurityDescriptor(&descriptor, error)) return {};
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;
    // nMaxInstances=1 already refuses to join a pipe another process created.
    // FILE_FLAG_FIRST_PIPE_INSTANCE keeps creation create-only if that limit
    // ever changes, so a squatter's instance can never be reused.
    std::array<unsigned char, 16> id{};
    const auto status = BCryptGenRandom(nullptr, id.data(), static_cast<ULONG>(id.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status != 0) {
        LocalFree(descriptor);
        if (error) *error = "BCryptGenRandom failed (" + std::to_string(status) + ").";
        return {};
    }
    std::string endpoint = "\\\\.\\pipe\\pg-ipc-";
    constexpr char hex[] = "0123456789abcdef";
    for (const auto byte : id) {
        endpoint.push_back(hex[byte >> 4u]);
        endpoint.push_back(hex[byte & 0xfu]);
    }
    const auto pipeName = fromUtf8(endpoint);
    impl->pipe = CreateNamedPipeW(pipeName.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, outBytes, inBytes, 0, &attributes);
    const DWORD code = GetLastError();
    LocalFree(descriptor);
    if (impl->pipe == INVALID_HANDLE_VALUE) {
        impl->pipe = nullptr;
        if (error) *error = win32Error("CreateNamedPipe", code);
        return {};
    }
    impl->host = true;
    impl->endpoint = endpoint;
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::move(impl)));
}
#else
bool IpcChannel::setSocketBufferSizesForTest(int sndBufBytes, int rcvBufBytes,
                                             int* actualSndBuf, int* actualRcvBuf, std::string* error)
{
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    if (_impl->closed.load(std::memory_order_acquire) || _impl->fd < 0) {
        if (error) *error = closedError();
        return false;
    }
    if (::setsockopt(_impl->fd, SOL_SOCKET, SO_SNDBUF, &sndBufBytes, sizeof(sndBufBytes)) != 0
        || ::setsockopt(_impl->fd, SOL_SOCKET, SO_RCVBUF, &rcvBufBytes, sizeof(rcvBufBytes)) != 0) {
        if (error) *error = systemError("setsockopt");
        return false;
    }
    int outSnd = 0;
    int outRcv = 0;
    socklen_t sndLen = sizeof(outSnd);
    socklen_t rcvLen = sizeof(outRcv);
    if (::getsockopt(_impl->fd, SOL_SOCKET, SO_SNDBUF, &outSnd, &sndLen) != 0
        || ::getsockopt(_impl->fd, SOL_SOCKET, SO_RCVBUF, &outRcv, &rcvLen) != 0) {
        if (error) *error = systemError("getsockopt");
        return false;
    }
    if (actualSndBuf) *actualSndBuf = outSnd;
    if (actualRcvBuf) *actualRcvBuf = outRcv;
    if (error) error->clear();
    return true;
}

bool IpcChannel::getSocketBufferSizesForTest(int* actualSndBuf, int* actualRcvBuf,
                                             std::string* error) const
{
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    if (_impl->closed.load(std::memory_order_acquire) || _impl->fd < 0) {
        if (error) *error = closedError();
        return false;
    }
    int outSnd = 0;
    int outRcv = 0;
    socklen_t sndLen = sizeof(outSnd);
    socklen_t rcvLen = sizeof(outRcv);
    if (::getsockopt(_impl->fd, SOL_SOCKET, SO_SNDBUF, &outSnd, &sndLen) != 0
        || ::getsockopt(_impl->fd, SOL_SOCKET, SO_RCVBUF, &outRcv, &rcvLen) != 0) {
        if (error) *error = systemError("getsockopt");
        return false;
    }
    if (actualSndBuf) *actualSndBuf = outSnd;
    if (actualRcvBuf) *actualRcvBuf = outRcv;
    if (error) error->clear();
    return true;
}
#endif

ChannelSize IpcChannel::bufferedReceiveBytesForTest() const noexcept
{
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    if (_impl->duplex) {
        return ChannelSize(_impl->duplexReceiveSize - _impl->duplexConsumed);
    }
    return ChannelSize(_impl->framer.bufferedBytes());
}

void IpcChannel::setDuplexReadSuppressedForTest(bool suppressed) noexcept
{
    _impl->readSuppressedForTest.store(suppressed, std::memory_order_release);
}

bool IpcChannel::hasPendingDuplexWriteForTest() const noexcept
{
    return _impl->writePendingForTest.load(std::memory_order_acquire);
}

bool IpcChannel::isWaitingInDuplexPumpForTest() const noexcept
{
    return _impl->waitingInDuplexPumpForTest.load(std::memory_order_acquire);
}

void IpcChannel::setWriteNoProgressTimeoutForTest(int timeoutMs) noexcept
{
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    _impl->writeNoProgressTimeoutMs = timeoutMs > 0 ? timeoutMs : 1;
}

void IpcChannel::wakeDuplex() noexcept
{
    if (!_impl || !_impl->duplexReady.load(std::memory_order_acquire)
        || _impl->closed.load(std::memory_order_acquire)) {
        return;
    }
#ifdef _WIN32
    if (_impl->workEvent) {
        SetEvent(_impl->workEvent);
    }
#else
    const int writeFd = _impl->workPipe[1];
    if (writeFd < 0) return;
    for (;;) {
        const char byte = 1;
        const ssize_t written = ::write(writeFd, &byte, 1);
        if (written == 1) break;
        if (written < 0 && errno == EINTR) continue;
        // EAGAIN/EWOULDBLOCK means a wake byte is already queued in the self-pipe.
        break;
    }
#endif
}

namespace
{
#ifdef _WIN32
bool prepareTxCursor(IpcChannel::TxCursor* tx, HANDLE peerProcess, bool peerVerified,
                     bool isHost, IpcChannel::IpcFailure* failure) noexcept
#else
bool prepareTxCursor(IpcChannel::TxCursor* tx, IpcChannel::IpcFailure* failure) noexcept
#endif
{
    if (tx->prepared) return true;
    if (tx->sliceCount > IpcChannel::maxTxSlices) {
        if (failure) {
            *failure = {IpcChannel::IpcFailure::Kind::InvalidArgument, 0,
                "Invalid IPC TX slice count."};
        }
        return false;
    }
    size_t payloadBytes = 0;
    for (size_t index = 0; index < tx->sliceCount; ++index) {
        const auto& slice = tx->slices[index];
        if (slice.size > 0 && !slice.data) {
            if (failure) {
                *failure = {IpcChannel::IpcFailure::Kind::InvalidArgument, 0,
                    "Null IPC TX slice."};
            }
            return false;
        }
        if (slice.size > size_t(IpcChannel::maximumPayloadBytes) - payloadBytes) {
            if (failure) {
                *failure = {IpcChannel::IpcFailure::Kind::InvalidArgument, 0,
                    "The IPC payload exceeds the 16 MiB limit."};
            }
            return false;
        }
        payloadBytes += slice.size;
    }

    const bool hasDescriptor = tx->descriptor.valid();
    size_t winHandleBytes = 0;
    if (hasDescriptor) {
#ifdef _WIN32
        if (isHost && !peerVerified) {
            if (failure) {
                *failure = {IpcChannel::IpcFailure::Kind::InvalidArgument, 0,
                    "The IPC peer has not been verified."};
            }
            return false;
        }
        if (!peerProcess) {
            if (failure) {
                *failure = {IpcChannel::IpcFailure::Kind::InvalidArgument, 0,
                    "The IPC peer process is unknown."};
            }
            return false;
        }
        if (!tx->descriptorDuplicated) {
            HANDLE remote = nullptr;
            const DWORD desiredAccess = tx->readOnlyDescriptor ? FILE_MAP_READ : 0;
            const DWORD duplicateOptions = tx->readOnlyDescriptor ? 0 : DUPLICATE_SAME_ACCESS;
            if (!DuplicateHandle(GetCurrentProcess(), tx->descriptor.native(), peerProcess,
                    &remote, desiredAccess, FALSE, duplicateOptions)) {
                if (failure) {
                    *failure = {IpcChannel::IpcFailure::Kind::SystemError,
                        GetLastError(), "DuplicateHandle"};
                }
                return false;
            }
            tx->descriptorDuplicated = true;
            tx->duplicatedRemoteHandle = std::uint64_t(reinterpret_cast<std::uintptr_t>(remote));
        }
        winHandleBytes = 8;
#else
        if (tx->readOnlyDescriptor) {
            const int statusFlags = ::fcntl(tx->descriptor.native(), F_GETFL);
            if (statusFlags < 0) {
                if (failure) {
                    *failure = {IpcChannel::IpcFailure::Kind::SystemError,
                        std::uint32_t(errno), "fcntl"};
                }
                return false;
            }
            if ((statusFlags & O_ACCMODE) != O_RDONLY) {
                if (failure) {
                    *failure = {IpcChannel::IpcFailure::Kind::InvalidArgument, 0,
                        "A read-only IPC export requires an O_RDONLY descriptor."};
                }
                return false;
            }
            struct stat info{};
            if (::fstat(tx->descriptor.native(), &info) != 0) {
                if (failure) {
                    *failure = {IpcChannel::IpcFailure::Kind::SystemError,
                        std::uint32_t(errno), "fstat"};
                }
                return false;
            }
            if (info.st_size < 0 || std::uint64_t(info.st_size) < tx->descriptor.sizeBytes()) {
                if (failure) {
                    *failure = {IpcChannel::IpcFailure::Kind::InvalidArgument, 0,
                        "The IPC region descriptor is smaller than its declared size."};
                }
                return false;
            }
        }
#endif
    } else {
#ifdef _WIN32
        (void)peerProcess;
        (void)peerVerified;
        (void)isHost;
#endif
    }

    const std::uint64_t bodyBytes = std::uint64_t(1) + std::uint64_t(hasDescriptor ? (8 + winHandleBytes) : 0)
        + std::uint64_t(payloadBytes);
    Ipc::detail::writeEnvelope(tx->envelopeHeader.data(), bodyBytes,
        Ipc::detail::envelopeMagic, Ipc::detail::envelopeVersion);
    tx->envelopeHeader[Ipc::detail::envelopeBytes] = hasDescriptor ? char(kDescriptorFlag) : char(0);
    size_t envPos = Ipc::detail::envelopeBytes + 1;
    if (hasDescriptor) {
        Ipc::detail::writeLittleEndian64(tx->envelopeHeader.data() + envPos, tx->descriptor.sizeBytes());
        envPos += 8;
#ifdef _WIN32
        Ipc::detail::writeLittleEndian64(tx->envelopeHeader.data() + envPos, tx->duplicatedRemoteHandle);
        envPos += 8;
#endif
    }
    tx->envelopeBytes = envPos;
    tx->totalBytes = envPos + payloadBytes;
    tx->bytesSent = 0;
    tx->prepared = true;
    return true;
}

#ifdef _WIN32
size_t stageWriteChunk(const IpcChannel::TxCursor& tx, char* dst, size_t maxBytes) noexcept
{
    size_t cursorPos = tx.bytesSent;
    size_t remainingBudget = std::min(maxBytes, tx.totalBytes - cursorPos);
    size_t staged = 0;
    size_t runningOffset = 0;
    auto copySegment = [&](const char* ptr, size_t segLen) {
        if (segLen == 0) return;
        if (cursorPos >= runningOffset + segLen) {
            runningOffset += segLen;
            return;
        }
        if (remainingBudget == 0) {
            runningOffset += segLen;
            return;
        }
        const size_t inSegOffset = (cursorPos > runningOffset) ? (cursorPos - runningOffset) : 0;
        const size_t take = std::min(segLen - inSegOffset, remainingBudget);
        if (take > 0) {
            std::memcpy(dst + staged, ptr + inSegOffset, take);
            staged += take;
            remainingBudget -= take;
            cursorPos += take;
        }
        runningOffset += segLen;
    };
    copySegment(tx.envelopeHeader.data(), tx.envelopeBytes);
    for (size_t index = 0; index < tx.sliceCount; ++index) {
        copySegment(tx.slices[index].data, tx.slices[index].size);
    }
    return staged;
}
#endif
} // namespace

IpcChannel::DuplexEvents IpcChannel::pumpDuplex(
    TxCursor* tx, RxFrameView* rx, DuplexDeadline deadline, IpcFailure* failure) noexcept
{
    if (failure) *failure = IpcFailure{};
    if (rx) {
        rx->data = nullptr;
        rx->size = 0;
        rx->descriptor.reset();
    }
    if (!rx) {
        if (failure) *failure = {IpcFailure::Kind::InvalidArgument, 0, "pumpDuplex"};
        return DuplexEvent::Error;
    }

    {
        const std::thread::id callerThread = std::this_thread::get_id();
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        if (_impl->duplex) {
            if (!_impl->hasPumpThreadId) {
                _impl->pumpThreadId = callerThread;
                _impl->hasPumpThreadId = true;
            } else if (_impl->pumpThreadId != callerThread) {
                if (failure) {
                    *failure = {
                        IpcFailure::Kind::InvalidArgument,
                        0,
                        "pumpDuplex called from a second thread",
                    };
                }
                return DuplexEvent::Error;
            }
        }
    }

    auto drainClosed = [this, rx, failure]() -> DuplexEvents {
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        if (_impl->duplex && !_impl->localCloseDrained) {
            _impl->compactDuplexReceive();
            const auto frameState = _impl->extractBufferedDuplexFrame(rx, failure);
            if (frameState == Impl::DuplexFrameState::Complete) {
                return DuplexEvent::ReadComplete;
            }
            _impl->localCloseDrained = true;
            if (frameState == Impl::DuplexFrameState::Invalid) {
                return DuplexEvent::Error;
            }
        }
        if (failure) {
            *failure = _impl->eofObserved
                ? IpcFailure{IpcFailure::Kind::PeerClosed, _impl->eofFailureCode,
                    _impl->eofFailureOp ? _impl->eofFailureOp : "eof"}
                : IpcFailure{IpcFailure::Kind::Closed, 0, "close"};
        }
        return DuplexEvent::Closed;
    };

    if (_impl->closed.load(std::memory_order_acquire)) {
        return drainClosed();
    }

    Impl::IoGuard io;
    if (!_impl->acquireDuplexIo(io)) {
        if (_impl->closed.load(std::memory_order_acquire)) {
            return drainClosed();
        }
        if (failure) *failure = {IpcFailure::Kind::InvalidArgument, 0, "pumpDuplex"};
        return DuplexEvent::Error;
    }

#ifdef _WIN32
    std::function<void()> closeCancelHook;
    int writeNoProgressTimeoutMs = int(kSendTimeoutMs);
    {
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        writeNoProgressTimeoutMs = _impl->writeNoProgressTimeoutMs;
        if (_impl->duplexCloseCancelHook) {
            closeCancelHook = _impl->duplexCloseCancelHook;
        }
    }

    const bool hasOutboundWork = (tx != nullptr && !tx->empty() && !tx->complete());
    if (_impl->writePending && (!tx || !tx->prepared)) {
        _impl->reapWindowsDuplex(io.pipe, &closeCancelHook);
        io.release();
        close();
        if (failure) {
            *failure = {IpcFailure::Kind::InvalidArgument, 0,
                "In-flight TxCursor changed while write pending."};
        }
        return DuplexEvent::Error;
    }
    if (!hasOutboundWork) {
        _impl->writeNoProgressActive = false;
    } else {
        if (!tx->prepared
            && !prepareTxCursor(tx, io.peerProcess, io.peerVerified, _impl->host, failure)) {
            _impl->reapWindowsDuplex(io.pipe, &closeCancelHook);
            io.release();
            close();
            return DuplexEvent::Error;
        }
        if (!_impl->writeNoProgressActive) {
            _impl->writeNoProgressActive = true;
            _impl->writeNoProgressDeadline = std::chrono::steady_clock::now()
                + std::chrono::milliseconds(writeNoProgressTimeoutMs);
        }
    }

    if (!_impl->readPending) {
        _impl->compactDuplexReceive();
    }

    enum class StepResult { Idle, Pending, PartialProgress, DidWork, PeerClosed, LocalClosed, FatalError };
    DuplexEvents eventsOut = DuplexEvent::None;
    Deadline callTimer(deadline.timeoutMs < 0 ? -1 : deadline.timeoutMs);

    auto finishClose = [&]() -> DuplexEvents {
        _impl->reapWindowsDuplex(io.pipe, &closeCancelHook);
        io.release();
        close();
        if (!_impl->readPending && !_impl->localCloseDrained) {
            _impl->compactDuplexReceive();
            const auto frameState = _impl->extractBufferedDuplexFrame(rx, failure);
            if (frameState == Impl::DuplexFrameState::Complete) {
                return DuplexEvent::ReadComplete;
            }
            _impl->localCloseDrained = true;
            if (frameState == Impl::DuplexFrameState::Invalid) {
                return DuplexEvent::Error;
            }
        }
        if (failure && failure->kind == IpcFailure::Kind::None) {
            *failure = {IpcFailure::Kind::Closed, 0, "close"};
        }
        return DuplexEvent::Closed;
    };

    auto finishPeerClosed = [&](DWORD code, const char* op) -> DuplexEvents {
        _impl->eofObserved = true;
        _impl->eofFailureCode = code;
        _impl->eofFailureOp = op;
        _impl->reapWindowsDuplex(io.pipe, &closeCancelHook);
        io.release();
        close();
        if (!_impl->readPending) {
            _impl->compactDuplexReceive();
            const auto frameState = _impl->extractBufferedDuplexFrame(rx, failure);
            if (frameState == Impl::DuplexFrameState::Complete) {
                if (failure) *failure = IpcFailure{};
                return DuplexEvent::ReadComplete;
            }
            _impl->localCloseDrained = true;
            if (frameState == Impl::DuplexFrameState::Invalid) {
                return DuplexEvent::Error;
            }
        }
        _impl->localCloseDrained = true;
        if (failure) *failure = {IpcFailure::Kind::PeerClosed, code, op};
        return DuplexEvent::Closed;
    };

    auto finishError = [&]() -> DuplexEvents {
        _impl->reapWindowsDuplex(io.pipe, &closeCancelHook);
        io.release();
        close();
        _impl->localCloseDrained = true;
        return DuplexEvent::Error;
    };

    auto tryReadStep = [&]() -> StepResult {
        if (_impl->hasCompleteDuplexFrame()) {
            const auto frameState = _impl->extractBufferedDuplexFrame(rx, failure);
            if (frameState == Impl::DuplexFrameState::Complete) {
                eventsOut |= DuplexEvent::ReadComplete;
                return StepResult::DidWork;
            }
            return StepResult::FatalError;
        }
        if (_impl->eofObserved) {
            return StepResult::PeerClosed;
        }
        if (_impl->readSuppressedForTest.load(std::memory_order_acquire)) {
            return _impl->readPending ? StepResult::Pending : StepResult::Idle;
        }
        DWORD received = 0;
        BOOL ok = FALSE;
        DWORD code = ERROR_SUCCESS;
        if (!_impl->readPending) {
            const size_t space = Impl::duplexReceiveCapacity - _impl->duplexReceiveSize;
            if (space == 0) {
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "IPC message buffer exceeded its bound."};
                }
                return StepResult::FatalError;
            }
            const size_t readCap = std::min<size_t>(size_t(kReadChunkBytes), space);
            ResetEvent(_impl->readEvent);
            _impl->readOverlapped = OVERLAPPED{};
            _impl->readOverlapped.hEvent = _impl->readEvent;
            ok = ReadFile(io.pipe, _impl->duplexReceiveStorage.get() + _impl->duplexReceiveSize,
                          DWORD(readCap), nullptr, &_impl->readOverlapped);
            code = ok ? ERROR_SUCCESS : GetLastError();
            if (!ok && code == ERROR_IO_PENDING) {
                _impl->readPending = true;
                return StepResult::Pending;
            }
            if (ok) {
                ok = GetOverlappedResult(io.pipe, &_impl->readOverlapped, &received, FALSE);
                code = ok ? ERROR_SUCCESS : GetLastError();
                ResetEvent(_impl->readEvent);
            }
        } else {
            if (WaitForSingleObject(_impl->readEvent, 0) != WAIT_OBJECT_0) {
                return StepResult::Pending;
            }
            _impl->readPending = false;
            ok = GetOverlappedResult(io.pipe, &_impl->readOverlapped, &received, FALSE);
            code = ok ? ERROR_SUCCESS : GetLastError();
            ResetEvent(_impl->readEvent);
        }
        if (!ok) {
            if (_impl->closed.load(std::memory_order_acquire)) {
                if (failure) *failure = {IpcFailure::Kind::Closed, code, "ReadFile"};
                return StepResult::LocalClosed;
            }
            if (brokenPipe(code)) {
                if (failure) *failure = {IpcFailure::Kind::PeerClosed, code, "ReadFile"};
                return StepResult::PeerClosed;
            }
            if (failure) *failure = {IpcFailure::Kind::SystemError, code, "ReadFile"};
            return StepResult::FatalError;
        }
        if (received == 0) {
            if (failure) *failure = {IpcFailure::Kind::PeerClosed, 0, "ReadFile"};
            return StepResult::PeerClosed;
        }
        _impl->duplexReceiveSize += size_t(received);
        const auto frameState = _impl->extractBufferedDuplexFrame(rx, failure);
        if (frameState == Impl::DuplexFrameState::Complete) {
            eventsOut |= DuplexEvent::ReadComplete;
            return StepResult::DidWork;
        }
        if (frameState == Impl::DuplexFrameState::Invalid) {
            return StepResult::FatalError;
        }
        return StepResult::PartialProgress;
    };

    auto tryWriteStep = [&]() -> StepResult {
        if (!hasOutboundWork || tx->complete()) {
            return StepResult::Idle;
        }
        DWORD written = 0;
        BOOL ok = FALSE;
        DWORD code = ERROR_SUCCESS;
        if (!_impl->writePending) {
            const DWORD chunkLen = DWORD(stageWriteChunk(
                *tx, _impl->duplexWriteBuffer.get(), Impl::duplexWriteChunkBytes));
            ResetEvent(_impl->writeEvent);
            _impl->writeOverlapped = OVERLAPPED{};
            _impl->writeOverlapped.hEvent = _impl->writeEvent;
            ok = WriteFile(io.pipe, _impl->duplexWriteBuffer.get(), chunkLen,
                           nullptr, &_impl->writeOverlapped);
            code = ok ? ERROR_SUCCESS : GetLastError();
            if (!ok && code == ERROR_IO_PENDING) {
                _impl->writePending = true;
                _impl->writePendingForTest.store(true, std::memory_order_release);
                return StepResult::Pending;
            }
            if (ok) {
                ok = GetOverlappedResult(io.pipe, &_impl->writeOverlapped, &written, FALSE);
                code = ok ? ERROR_SUCCESS : GetLastError();
                ResetEvent(_impl->writeEvent);
            }
        } else {
            if (WaitForSingleObject(_impl->writeEvent, 0) != WAIT_OBJECT_0) {
                return StepResult::Pending;
            }
            _impl->writePending = false;
            _impl->writePendingForTest.store(false, std::memory_order_release);
            ok = GetOverlappedResult(io.pipe, &_impl->writeOverlapped, &written, FALSE);
            code = ok ? ERROR_SUCCESS : GetLastError();
            ResetEvent(_impl->writeEvent);
        }
        if (!ok) {
            if (_impl->closed.load(std::memory_order_acquire)) {
                if (failure) *failure = {IpcFailure::Kind::Closed, code, "WriteFile"};
                return StepResult::LocalClosed;
            }
            if (brokenPipe(code)) {
                if (failure) *failure = {IpcFailure::Kind::PeerClosed, code, "WriteFile"};
                return StepResult::PeerClosed;
            }
            if (failure) *failure = {IpcFailure::Kind::SystemError, code, "WriteFile"};
            return StepResult::FatalError;
        }
        if (written == 0) {
            if (failure) {
                *failure = {IpcFailure::Kind::SystemError, 0, "The IPC channel wrote no bytes."};
            }
            return StepResult::FatalError;
        }
        tx->bytesSent += size_t(written);
        _impl->writeNoProgressDeadline = std::chrono::steady_clock::now()
            + std::chrono::milliseconds(writeNoProgressTimeoutMs);
        if (tx->complete()) {
            _impl->writeNoProgressActive = false;
            eventsOut |= DuplexEvent::WriteComplete;
            return StepResult::DidWork;
        }
        return StepResult::PartialProgress;
    };

    while (true) {
        if (_impl->closed.load(std::memory_order_acquire)) {
            return finishClose();
        }
        if (_impl->writeNoProgressActive && hasOutboundWork
            && std::chrono::steady_clock::now() >= _impl->writeNoProgressDeadline) {
            if (failure) {
                *failure = {IpcFailure::Kind::Timeout, 0, "The IPC channel write timed out."};
            }
            return finishError();
        }

        const bool runWriteFirst = _impl->preferWriteFirst;
        StepResult readRes = StepResult::Idle;
        StepResult writeRes = StepResult::Idle;

        auto handleStepTerminal = [&](StepResult res, const char* op) -> std::optional<DuplexEvents> {
            if (res == StepResult::FatalError) return finishError();
            if (res == StepResult::LocalClosed) {
                if (eventsOut.testFlag(DuplexEvent::ReadComplete)) {
                    _impl->reapWindowsDuplex(io.pipe, &closeCancelHook);
                    io.release();
                    close();
                    if (failure) *failure = IpcFailure{};
                    return eventsOut;
                }
                return finishClose();
            }
            if (res == StepResult::PeerClosed) {
                if (eventsOut.testFlag(DuplexEvent::ReadComplete)
                    || eventsOut.testFlag(DuplexEvent::WriteComplete)) {
                    _impl->eofObserved = true;
                    _impl->eofFailureCode = failure ? failure->nativeCode : 0;
                    _impl->eofFailureOp = op;
                    if (failure) *failure = IpcFailure{};
                    return eventsOut;
                }
                return finishPeerClosed(
                    (failure && failure->nativeCode != 0) ? failure->nativeCode : _impl->eofFailureCode,
                    _impl->eofFailureOp ? _impl->eofFailureOp : op);
            }
            return std::nullopt;
        };

        if (runWriteFirst) {
            writeRes = tryWriteStep();
            if (auto terminal = handleStepTerminal(writeRes, "WriteFile")) return *terminal;
            if (!eventsOut.testFlag(DuplexEvent::ReadComplete)) {
                readRes = tryReadStep();
                if (auto terminal = handleStepTerminal(readRes, "ReadFile")) return *terminal;
            }
        } else {
            if (!eventsOut.testFlag(DuplexEvent::ReadComplete)) {
                readRes = tryReadStep();
                if (auto terminal = handleStepTerminal(readRes, "ReadFile")) return *terminal;
            }
            writeRes = tryWriteStep();
            if (auto terminal = handleStepTerminal(writeRes, "WriteFile")) return *terminal;
        }

        if (eventsOut.testFlag(DuplexEvent::ReadComplete)
            || eventsOut.testFlag(DuplexEvent::WriteComplete)) {
            if (eventsOut.testFlag(DuplexEvent::ReadComplete)
                && eventsOut.testFlag(DuplexEvent::WriteComplete)) {
                _impl->preferWriteFirst = !runWriteFirst;
            } else if (eventsOut.testFlag(DuplexEvent::ReadComplete)) {
                _impl->preferWriteFirst = true;
            } else {
                _impl->preferWriteFirst = false;
            }
            return eventsOut;
        }

        if (eventsOut != DuplexEvent::None) {
            return eventsOut;
        }

        if (readRes == StepResult::PartialProgress || writeRes == StepResult::PartialProgress) {
            continue;
        }

        const std::int64_t callerRemaining = deadline.timeoutMs < 0
            ? -1
            : std::max<std::int64_t>(0, callTimer.remainingTime());
        std::int64_t waitMs = callerRemaining;
        if (_impl->writeNoProgressActive && hasOutboundWork) {
            const auto remainingNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                _impl->writeNoProgressDeadline - std::chrono::steady_clock::now()).count();
            if (remainingNs <= 0) {
                if (failure) {
                    *failure = {IpcFailure::Kind::Timeout, 0, "The IPC channel write timed out."};
                }
                return finishError();
            }
            const std::int64_t boundedNoProg = std::max<std::int64_t>(1, (remainingNs + 999'999) / 1'000'000);
            waitMs = (waitMs < 0) ? boundedNoProg : std::min(waitMs, boundedNoProg);
        }

        HANDLE events[4]{};
        DWORD count = 0;
        events[count++] = _impl->closeEvent;
        events[count++] = _impl->workEvent;
        if (_impl->readPending && !_impl->readSuppressedForTest.load(std::memory_order_acquire)) {
            events[count++] = _impl->readEvent;
        }
        if (_impl->writePending) {
            events[count++] = _impl->writeEvent;
        }

        _impl->waitingInDuplexPumpForTest.store(true, std::memory_order_release);
        const DWORD wait = WaitForMultipleObjects(count, events, FALSE,
            waitMs < 0 ? INFINITE : DWORD(std::min<std::int64_t>(waitMs, 0x7fffffff)));
        _impl->waitingInDuplexPumpForTest.store(false, std::memory_order_release);

        if (wait == WAIT_OBJECT_0) {
            return finishClose();
        }
        if (wait == WAIT_FAILED) {
            const DWORD waitCode = GetLastError();
            if (failure) *failure = {IpcFailure::Kind::SystemError, waitCode, "WaitForMultipleObjects"};
            return finishError();
        }
        if (wait == WAIT_TIMEOUT) {
            if (_impl->writeNoProgressActive && hasOutboundWork
                && std::chrono::steady_clock::now() >= _impl->writeNoProgressDeadline) {
                if (failure) {
                    *failure = {IpcFailure::Kind::Timeout, 0, "The IPC channel write timed out."};
                }
                return finishError();
            }
            if (deadline.timeoutMs >= 0 && callTimer.hasExpired()) {
                return DuplexEvent::Timeout;
            }
            continue;
        }
        if (WaitForSingleObject(_impl->workEvent, 0) == WAIT_OBJECT_0) {
            ResetEvent(_impl->workEvent);
            eventsOut |= DuplexEvent::Wake;
        }
    }
#else
    int writeNoProgressTimeoutMs = int(kSendTimeoutMs);
    {
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        writeNoProgressTimeoutMs = _impl->writeNoProgressTimeoutMs;
    }

    const bool hasOutboundWork = (tx != nullptr && !tx->empty() && !tx->complete());
    if (!hasOutboundWork) {
        _impl->writeNoProgressActive = false;
        _impl->writePendingForTest.store(false, std::memory_order_release);
    } else {
        if (!tx->prepared && !prepareTxCursor(tx, failure)) {
            io.release();
            close();
            return DuplexEvent::Error;
        }
        if (!_impl->writeNoProgressActive) {
            _impl->writeNoProgressActive = true;
            _impl->writeNoProgressDeadline = std::chrono::steady_clock::now()
                + std::chrono::milliseconds(writeNoProgressTimeoutMs);
        }
    }

    _impl->compactDuplexReceive();

    enum class StepResult { Idle, Pending, PartialProgress, DidWork, PeerClosed, LocalClosed, FatalError };
    DuplexEvents eventsOut = DuplexEvent::None;
    Deadline callTimer(deadline.timeoutMs < 0 ? -1 : deadline.timeoutMs);
    bool socketReadReady = true;
    bool socketWriteReady = true;
    bool descriptorRoomWait = false;

    auto finishClose = [&]() -> DuplexEvents {
        _impl->writePendingForTest.store(false, std::memory_order_release);
        io.release();
        close();
        _impl->localCloseDrained = true;
        if (failure && failure->kind == IpcFailure::Kind::None) {
            *failure = {IpcFailure::Kind::Closed, 0, "close"};
        }
        return DuplexEvent::Closed;
    };

    auto finishPeerClosed = [&](std::uint32_t code, const char* op) -> DuplexEvents {
        _impl->eofObserved = true;
        _impl->eofFailureCode = code;
        _impl->eofFailureOp = op;
        _impl->writePendingForTest.store(false, std::memory_order_release);
        io.release();
        close();
        if (!_impl->localCloseDrained) {
            _impl->compactDuplexReceive();
            const auto frameState = _impl->extractBufferedDuplexFrame(rx, failure);
            if (frameState == Impl::DuplexFrameState::Complete) {
                if (failure) *failure = IpcFailure{};
                return DuplexEvent::ReadComplete;
            }
            _impl->localCloseDrained = true;
            if (frameState == Impl::DuplexFrameState::Invalid) {
                return DuplexEvent::Error;
            }
        }
        _impl->localCloseDrained = true;
        if (failure) *failure = {IpcFailure::Kind::PeerClosed, code, op};
        return DuplexEvent::Closed;
    };

    auto finishError = [&]() -> DuplexEvents {
        _impl->writePendingForTest.store(false, std::memory_order_release);
        io.release();
        close();
        _impl->localCloseDrained = true;
        return DuplexEvent::Error;
    };

    auto tryReadStep = [&]() -> StepResult {
        if (_impl->hasCompleteDuplexFrame()) {
            const auto frameState = _impl->extractBufferedDuplexFrame(rx, failure);
            if (frameState == Impl::DuplexFrameState::Complete) {
                eventsOut |= DuplexEvent::ReadComplete;
                return StepResult::DidWork;
            }
            return StepResult::FatalError;
        }
        if (_impl->eofObserved) {
            return StepResult::PeerClosed;
        }
        if (_impl->readSuppressedForTest.load(std::memory_order_acquire)) {
            return StepResult::Idle;
        }
        if (!socketReadReady) {
            return StepResult::Pending;
        }
        for (;;) {
            const size_t space = Impl::duplexReceiveCapacity - _impl->duplexReceiveSize;
            if (space == 0) {
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "IPC message buffer exceeded its bound."};
                }
                return StepResult::FatalError;
            }
            const size_t readCap = std::min<size_t>(size_t(kReadChunkBytes), space);
            struct iovec iov{};
            iov.iov_base = _impl->duplexReceiveStorage.get() + _impl->duplexReceiveSize;
            iov.iov_len = readCap;
            struct msghdr controlMessage{};
            controlMessage.msg_iov = &iov;
            controlMessage.msg_iovlen = 1;
            controlMessage.msg_control = _impl->duplexAncillary;
            controlMessage.msg_controllen = static_cast<decltype(controlMessage.msg_controllen)>(
                sizeof(_impl->duplexAncillary));
#ifdef MSG_CMSG_CLOEXEC
            constexpr int recvFlags = MSG_DONTWAIT | MSG_CMSG_CLOEXEC;
#else
            constexpr int recvFlags = MSG_DONTWAIT;
#endif
            ssize_t received = -1;
            for (;;) {
                received = ::recvmsg(io.fd, &controlMessage, recvFlags);
                if (received < 0 && errno == EINTR) continue;
                break;
            }
            if (received < 0) {
                const int err = errno;
                if (err == EAGAIN || err == EWOULDBLOCK) {
                    socketReadReady = false;
                    return StepResult::Pending;
                }
                const bool peerClosed = _impl->closed.load(std::memory_order_acquire)
                    || err == ECONNRESET || err == EPIPE || err == ESHUTDOWN;
                if (failure) {
                    *failure = {
                        peerClosed ? IpcFailure::Kind::PeerClosed : IpcFailure::Kind::SystemError,
                        std::uint32_t(err),
                        "recvmsg"
                    };
                }
                return peerClosed ? StepResult::PeerClosed : StepResult::FatalError;
            }
            if (received == 0) {
                closeControlDescriptors(controlMessage);
                if (failure) *failure = {IpcFailure::Kind::PeerClosed, 0, "recvmsg"};
                return StepResult::PeerClosed;
            }
#ifdef MSG_TRUNC
            if (_impl->seqpacket && (controlMessage.msg_flags & MSG_TRUNC)) {
                closeControlDescriptors(controlMessage);
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "The IPC seqpacket message was truncated."};
                }
                return StepResult::FatalError;
            }
#endif
            const char* controlError = nullptr;
            if (!adoptControlDescriptors(controlMessage, _impl->pendingDescriptors, &controlError)) {
                if (failure) *failure = {IpcFailure::Kind::ProtocolError, 0, controlError};
                return StepResult::FatalError;
            }
            _impl->duplexReceiveSize += size_t(received);
            const auto frameState = _impl->extractBufferedDuplexFrame(rx, failure);
            if (frameState == Impl::DuplexFrameState::Complete) {
                eventsOut |= DuplexEvent::ReadComplete;
                return StepResult::DidWork;
            }
            if (frameState == Impl::DuplexFrameState::Invalid) {
                return StepResult::FatalError;
            }
        }
    };

    auto tryWriteStep = [&]() -> StepResult {
        if (!hasOutboundWork || tx->complete()) {
            _impl->writePendingForTest.store(false, std::memory_order_release);
            return StepResult::Idle;
        }
        if (!socketWriteReady) {
            return StepResult::Pending;
        }
        size_t cursorPos = tx->bytesSent;
        size_t remainingBudget = std::min<size_t>(size_t(kSendChunkBytes), tx->totalBytes - cursorPos);
        struct iovec iov[maxTxSlices + 1]{};
        int iovCount = 0;
        size_t scheduledBytes = 0;
        size_t runningOffset = 0;
        auto addSegment = [&](const char* ptr, size_t segLen) {
            if (segLen == 0) return;
            if (cursorPos >= runningOffset + segLen || remainingBudget == 0) {
                runningOffset += segLen;
                return;
            }
            const size_t inSegOffset = (cursorPos > runningOffset) ? (cursorPos - runningOffset) : 0;
            const size_t take = std::min(segLen - inSegOffset, remainingBudget);
            if (take > 0) {
                iov[iovCount].iov_base = const_cast<char*>(ptr + inSegOffset);
                iov[iovCount].iov_len = take;
                ++iovCount;
                remainingBudget -= take;
                scheduledBytes += take;
                cursorPos += take;
            }
            runningOffset += segLen;
        };
        addSegment(tx->envelopeHeader.data(), tx->envelopeBytes);
        for (size_t index = 0; index < tx->sliceCount; ++index) {
            addSegment(tx->slices[index].data, tx->slices[index].size);
        }

        struct msghdr msg{};
        msg.msg_iov = iov;
        msg.msg_iovlen = static_cast<decltype(msg.msg_iovlen)>(iovCount);
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
        // Attach SCM_RIGHTS until the first successful byte is sent.
        if (tx->descriptor.valid() && tx->bytesSent == 0) {
            const int exportFd = tx->descriptor.native();
            std::memset(control, 0, sizeof(control));
            msg.msg_control = control;
            msg.msg_controllen = static_cast<decltype(msg.msg_controllen)>(sizeof(control));
            auto* header = CMSG_FIRSTHDR(&msg);
            header->cmsg_level = SOL_SOCKET;
            header->cmsg_type = SCM_RIGHTS;
            header->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(header), &exportFd, sizeof(exportFd));
        }

#ifdef MSG_NOSIGNAL
        constexpr int sendFlags = MSG_DONTWAIT | MSG_NOSIGNAL;
#else
        constexpr int sendFlags = MSG_DONTWAIT;
#endif
        ssize_t sent = -1;
        for (;;) {
            sent = ::sendmsg(io.fd, &msg, sendFlags);
            if (sent < 0 && errno == EINTR) continue;
            break;
        }
        if (sent < 0) {
            const int err = errno;
            if (err == EAGAIN || err == EWOULDBLOCK) {
                socketWriteReady = false;
                _impl->writePendingForTest.store(true, std::memory_order_release);
                return StepResult::Pending;
            }
#ifdef __APPLE__
            // macOS reports EMSGSIZE instead of EAGAIN when the receive side has no room for a descriptor attachment.
            // Poll readiness cannot signal that room, so the retry waits a short fixed interval instead of POLLOUT.
            if (err == EMSGSIZE && msg.msg_control != nullptr) {
                socketWriteReady = false;
                descriptorRoomWait = true;
                _impl->writePendingForTest.store(true, std::memory_order_release);
                return StepResult::Pending;
            }
#endif
            _impl->writePendingForTest.store(false, std::memory_order_release);
            const bool peerClosed = _impl->closed.load(std::memory_order_acquire)
                || err == EPIPE || err == ECONNRESET || err == ESHUTDOWN || err == EBADF;
            if (failure) {
                *failure = {
                    peerClosed ? IpcFailure::Kind::PeerClosed : IpcFailure::Kind::SystemError,
                    std::uint32_t(err),
                    "sendmsg"
                };
            }
            return peerClosed ? StepResult::PeerClosed : StepResult::FatalError;
        }
        if (sent == 0) {
            _impl->writePendingForTest.store(false, std::memory_order_release);
            if (failure) *failure = {IpcFailure::Kind::PeerClosed, 0, "sendmsg"};
            return StepResult::PeerClosed;
        }
        if (_impl->seqpacket && size_t(sent) != scheduledBytes) {
            _impl->writePendingForTest.store(false, std::memory_order_release);
            if (failure) {
                *failure = {IpcFailure::Kind::ProtocolError, 0, "Short IPC seqpacket send."};
            }
            return StepResult::FatalError;
        }
        _impl->writePendingForTest.store(false, std::memory_order_release);
        tx->bytesSent += size_t(sent);
        _impl->writeNoProgressDeadline = std::chrono::steady_clock::now()
            + std::chrono::milliseconds(writeNoProgressTimeoutMs);
        if (tx->complete()) {
            _impl->writeNoProgressActive = false;
            eventsOut |= DuplexEvent::WriteComplete;
            return StepResult::DidWork;
        }
        return StepResult::PartialProgress;
    };

    while (true) {
        if (_impl->closed.load(std::memory_order_acquire)) {
            return finishClose();
        }
        if (_impl->writeNoProgressActive && hasOutboundWork
            && std::chrono::steady_clock::now() >= _impl->writeNoProgressDeadline) {
            if (failure) {
                *failure = {IpcFailure::Kind::Timeout, 0, "The IPC channel write timed out."};
            }
            return finishError();
        }

        const bool runWriteFirst = _impl->preferWriteFirst;
        StepResult writeRes = StepResult::Idle;

        auto handleStepTerminal = [&](StepResult res, const char* op) -> std::optional<DuplexEvents> {
            if (res == StepResult::FatalError) return finishError();
            if (res == StepResult::LocalClosed) {
                if (eventsOut.testFlag(DuplexEvent::ReadComplete)) {
                    io.release();
                    close();
                    if (failure) *failure = IpcFailure{};
                    return eventsOut;
                }
                return finishClose();
            }
            if (res == StepResult::PeerClosed) {
                if (eventsOut.testFlag(DuplexEvent::ReadComplete)
                    || eventsOut.testFlag(DuplexEvent::WriteComplete)) {
                    _impl->eofObserved = true;
                    _impl->eofFailureCode = failure ? failure->nativeCode : 0;
                    _impl->eofFailureOp = op;
                    if (failure) *failure = IpcFailure{};
                    return eventsOut;
                }
                return finishPeerClosed(
                    (failure && failure->nativeCode != 0) ? failure->nativeCode : _impl->eofFailureCode,
                    _impl->eofFailureOp ? _impl->eofFailureOp : op);
            }
            return std::nullopt;
        };

        if (runWriteFirst) {
            writeRes = tryWriteStep();
            if (auto terminal = handleStepTerminal(writeRes, "sendmsg")) return *terminal;
            if (!eventsOut.testFlag(DuplexEvent::ReadComplete)) {
                const auto readRes = tryReadStep();
                if (auto terminal = handleStepTerminal(readRes, "recvmsg")) return *terminal;
            }
        } else {
            if (!eventsOut.testFlag(DuplexEvent::ReadComplete)) {
                const auto readRes = tryReadStep();
                if (auto terminal = handleStepTerminal(readRes, "recvmsg")) return *terminal;
            }
            writeRes = tryWriteStep();
            if (auto terminal = handleStepTerminal(writeRes, "sendmsg")) return *terminal;
        }

        if (eventsOut.testFlag(DuplexEvent::ReadComplete)
            || eventsOut.testFlag(DuplexEvent::WriteComplete)) {
            if (eventsOut.testFlag(DuplexEvent::ReadComplete)
                && eventsOut.testFlag(DuplexEvent::WriteComplete)) {
                _impl->preferWriteFirst = !runWriteFirst;
            } else if (eventsOut.testFlag(DuplexEvent::ReadComplete)) {
                _impl->preferWriteFirst = true;
            } else {
                _impl->preferWriteFirst = false;
            }
            return eventsOut;
        }

        if (eventsOut != DuplexEvent::None) {
            return eventsOut;
        }

        if (writeRes == StepResult::PartialProgress && socketWriteReady) {
            if (!_impl->readSuppressedForTest.load(std::memory_order_acquire)
                && !_impl->eofObserved && !_impl->hasCompleteDuplexFrame()) {
                socketReadReady = true;
            }
            continue;
        }

        const std::int64_t callerRemaining = deadline.timeoutMs < 0
            ? -1
            : std::max<std::int64_t>(0, callTimer.remainingTime());
        std::int64_t waitMs = callerRemaining;
        if (_impl->writeNoProgressActive && hasOutboundWork) {
            const auto remainingNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                _impl->writeNoProgressDeadline - std::chrono::steady_clock::now()).count();
            if (remainingNs <= 0) {
                if (failure) {
                    *failure = {IpcFailure::Kind::Timeout, 0, "The IPC channel write timed out."};
                }
                return finishError();
            }
            const std::int64_t boundedNoProg = std::max<std::int64_t>(1, (remainingNs + 999'999) / 1'000'000);
            waitMs = (waitMs < 0) ? boundedNoProg : std::min(waitMs, boundedNoProg);
        }

        struct pollfd fds[3]{};
        fds[0] = {io.wakeFd, POLLIN, 0};
        fds[1] = {_impl->workPipe[0], POLLIN, 0};
        fds[2] = {io.fd, 0, 0};
        if (!_impl->readSuppressedForTest.load(std::memory_order_acquire)
            && !_impl->eofObserved && !_impl->hasCompleteDuplexFrame()) {
            fds[2].events |= POLLIN;
        }
        if (descriptorRoomWait) {
            waitMs = (waitMs < 0) ? kDescriptorRoomRetryMs : std::min<std::int64_t>(waitMs, kDescriptorRoomRetryMs);
        } else if (hasOutboundWork && !tx->complete()) {
            fds[2].events |= POLLOUT;
        }
        const nfds_t nfds = (fds[2].events != 0) ? 3 : 2;

        _impl->waitingInDuplexPumpForTest.store(true, std::memory_order_release);
        const int ready = ::poll(fds, nfds,
            waitMs < 0 ? -1 : int(std::min<std::int64_t>(waitMs, 0x7fffffff)));
        _impl->waitingInDuplexPumpForTest.store(false, std::memory_order_release);

        if (ready < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            if (failure) *failure = {IpcFailure::Kind::SystemError, std::uint32_t(err), "poll"};
            return finishError();
        }
        if (descriptorRoomWait) {
            descriptorRoomWait = false;
            socketWriteReady = true;
        }
        if (_impl->closed.load(std::memory_order_acquire) || (fds[0].revents != 0)) {
            return finishClose();
        }
        if ((fds[1].revents & POLLIN) != 0) {
            char wakeScratch[64];
            for (;;) {
                const ssize_t n = ::read(_impl->workPipe[0], wakeScratch, sizeof(wakeScratch));
                if (n > 0) continue;
                if (n < 0 && errno == EINTR) continue;
                break;
            }
            eventsOut |= DuplexEvent::Wake;
        }
        if (nfds == 3 && (fds[2].revents & POLLNVAL) != 0) {
            if (failure) *failure = {IpcFailure::Kind::SystemError, std::uint32_t(EBADF), "poll"};
            return finishError();
        }
        if (ready == 0) {
            if (_impl->writeNoProgressActive && hasOutboundWork
                && std::chrono::steady_clock::now() >= _impl->writeNoProgressDeadline) {
                if (failure) {
                    *failure = {IpcFailure::Kind::Timeout, 0, "The IPC channel write timed out."};
                }
                return finishError();
            }
            if (deadline.timeoutMs >= 0 && callTimer.hasExpired()) {
                return DuplexEvent::Timeout;
            }
            continue;
        }
        if (nfds == 3) {
            if ((fds[2].events & POLLIN) != 0
                && (fds[2].revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
                socketReadReady = true;
            }
            if ((fds[2].events & POLLOUT) != 0
                && (fds[2].revents & (POLLOUT | POLLERR | POLLHUP)) != 0) {
                socketWriteReady = true;
            }
        }
    }
#endif
}

bool IpcChannel::beginDuplex(std::string* error)
{
    std::lock_guard<std::mutex> sendLock(_impl->sendMutex);
    std::lock_guard<std::mutex> stateLock(_impl->stateMutex);
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (error) *error = closedError();
        return false;
    }
    if (_impl->duplex || _impl->activeIoUsers != 0) {
        if (error) *error = "The IPC channel is already in use.";
        return false;
    }
    std::unique_ptr<char[]> storage(new (std::nothrow) char[Impl::duplexReceiveCapacity]);
    if (!storage) {
        if (error) *error = "Cannot allocate IPC duplex receive storage.";
        return false;
    }
#ifdef _WIN32
    std::unique_ptr<char[]> writeStorage(new (std::nothrow) char[Impl::duplexWriteChunkBytes]);
    if (!writeStorage) {
        if (error) *error = "Cannot allocate IPC duplex write storage.";
        return false;
    }
    _impl->duplexWriteBuffer = std::move(writeStorage);
#else
    // Darwin can block sendmsg despite MSG_DONTWAIT on a blocking socket.
    // Duplex mode permanently owns the socket, so make its status nonblocking.
    if (!setFdNonBlockCloexec(_impl->fd, error)) return false;
#endif
    _impl->duplexReceiveSize = _impl->framer.takeBuffered(storage.get(), Impl::duplexReceiveCapacity);
    _impl->duplexReceiveStorage = std::move(storage);
    _impl->duplex = true;
    _impl->duplexReady.store(true, std::memory_order_release);
    if (error) error->clear();
    return true;
}

bool IpcChannel::send(std::string_view payload, std::string* error)
{
    return sendInternal(payload, nullptr, false, error);
}

bool IpcChannel::sendWithDescriptor(std::string_view payload, const RegionDescriptor& descriptor,
                                    std::string* error)
{
    return sendInternal(payload, &descriptor, false, error);
}

bool IpcChannel::sendReadOnlyDescriptor(std::string_view payload, const RegionDescriptor& descriptor,
                                        std::string* error)
{
    return sendInternal(payload, &descriptor, true, error);
}

bool IpcChannel::sendInternal(std::string_view payload, const RegionDescriptor* descriptor,
                              bool readOnlyDescriptor, std::string* error)
{
    std::lock_guard<std::mutex> sendLock(_impl->sendMutex);
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (error) *error = closedError();
        return false;
    }
    if (payload.size() > static_cast<std::size_t>(maximumPayloadBytes)) {
        if (error) *error = "The IPC payload exceeds the 16 MiB limit.";
        return false;
    }
    if (descriptor && !descriptor->valid()) {
        if (error) *error = "The IPC region descriptor is invalid.";
        return false;
    }

    Impl::IoGuard io;
    bool duplexRefused = false;
    if (!_impl->acquireIo(io, &duplexRefused)) {
        if (error) *error = duplexRefused
            ? "Synchronous IPC operations are unavailable in duplex mode." : closedError();
        return false;
    }

#ifdef _WIN32
    {
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        if (_impl->host && !_impl->peerVerified) {
            if (error) *error = "The IPC peer has not been verified.";
            return false;
        }
    }
#else
    if (descriptor && readOnlyDescriptor) {
        const int statusFlags = ::fcntl(descriptor->native(), F_GETFL);
        if (statusFlags < 0) {
            if (error) *error = systemError("fcntl");
            return false;
        }
        if ((statusFlags & O_ACCMODE) != O_RDONLY) {
            if (error) *error = "A read-only IPC export requires an O_RDONLY descriptor.";
            return false;
        }
        struct stat info{};
        if (::fstat(descriptor->native(), &info) != 0) {
            if (error) *error = systemError("fstat");
            return false;
        }
        if (info.st_size < 0 || std::uint64_t(info.st_size) < descriptor->sizeBytes()) {
            if (error) *error = "The IPC region descriptor is smaller than its declared size.";
            return false;
        }
    }
#endif
    std::string body;
    body.reserve(payload.size() + 17);
    body.push_back(descriptor ? char(kDescriptorFlag) : char(0));
    if (descriptor) appendLittleEndian64(body, descriptor->sizeBytes());
#ifdef _WIN32
    if (descriptor) {
        if (!io.peerProcess) {
            if (error) *error = "The IPC peer process is unknown.";
            return false;
        }
        HANDLE remote = nullptr;
        const DWORD desiredAccess = readOnlyDescriptor ? FILE_MAP_READ : 0;
        const DWORD duplicateOptions = readOnlyDescriptor ? 0 : DUPLICATE_SAME_ACCESS;
        if (!DuplicateHandle(GetCurrentProcess(), descriptor->native(), io.peerProcess,
                &remote, desiredAccess, FALSE, duplicateOptions)) {
            if (error) *error = systemError("DuplicateHandle");
            return false;
        }
        // The duplicate now belongs to the peer; a failed write cannot revoke it.
        appendLittleEndian64(body, std::uint64_t(reinterpret_cast<std::uintptr_t>(remote)));
    }
#endif
    if (!payload.empty()) body.append(payload.data(), payload.size());
    const auto frame = encodeMessageFrame(body);
#ifdef _WIN32
    if (!writePipeBytes(io.pipe, _impl->writeEvent, _impl->closeEvent, _impl->closed, frame, error)) {
        // A failed or timed-out write may leave a partial frame on the pipe.
        // Close so a later frame can never follow a truncated one.
        io.release();
        _impl->close();
        return false;
    }
#else
    if (!sendSocketFrame(io.fd, _impl->closed, frame, descriptor ? descriptor->native() : -1, error)) {
        // A partially written frame cannot be resumed; close the channel so
        // the peer never sees the next header glued to a truncated frame.
        io.release();
        _impl->close();
        return false;
    }
#endif
    if (error) error->clear();
    return true;
}

IpcChannel::ReceiveStatus IpcChannel::receive(Message* message, int timeoutMs, std::string* error)
{
    if (!message) {
        if (error) *error = "The IPC receive target is null.";
        return ReceiveStatus::Error;
    }
    message->payload.clear();
    message->descriptor.reset();
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (error) *error = closedError();
        return ReceiveStatus::Closed;
    }
    Impl::IoGuard io;
    bool duplexRefused = false;
    if (!_impl->acquireIo(io, &duplexRefused)) {
        if (error) *error = duplexRefused
            ? "Synchronous IPC operations are unavailable in duplex mode." : closedError();
        return duplexRefused ? ReceiveStatus::Error : ReceiveStatus::Closed;
    }
#ifdef _WIN32
    std::function<void(void*)> timeoutHook;
    {
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        timeoutHook = _impl->readTimeoutHook;
    }
#endif
    Deadline deadline(timeoutMs);
    while (true) {
        if (_impl->closed.load(std::memory_order_acquire)) {
            io.release();
            if (error) *error = closedError();
            return ReceiveStatus::Closed;
        }
        std::string frameError;
        if (auto body = _impl->framer.take(&frameError)) {
#ifdef _WIN32
            if (body->empty()) {
                io.release();
                close();
                if (error) *error = "The IPC message has no flags.";
                return ReceiveStatus::Error;
            }
            const std::uint8_t flags = std::uint8_t(body->at(0));
            if ((flags & ~kDescriptorFlag) != 0) {
                io.release();
                close();
                if (error) *error = "The IPC message has unknown flags.";
                return ReceiveStatus::Error;
            }
            if ((flags & kDescriptorFlag) && _impl->host) {
                // Only the Host may hand a region to the worker. Adopting a
                // worker-supplied 64-bit value would let the worker close an
                // arbitrary Host handle.
                io.release();
                close();
                if (error) *error = (
                    "The IPC Host endpoint does not accept region descriptors.");
                return ReceiveStatus::Error;
            }
            ChannelSize offset = 1;
            std::uint64_t sizeBytes = 0;
            if (flags & kDescriptorFlag) {
                if (body->size() < offset + 8) {
                    io.release();
                    close();
                    if (error) *error = "The IPC descriptor header is truncated.";
                    return ReceiveStatus::Error;
                }
                sizeBytes = readLittleEndian64(*body, offset);
                offset += 8;
                if (body->size() < offset + 8) {
                    io.release();
                    close();
                    if (error) *error = "The IPC descriptor handle is truncated.";
                    return ReceiveStatus::Error;
                }
                const std::uint64_t value = readLittleEndian64(*body, offset);
                offset += 8;
                message->descriptor.emplace(RegionDescriptor::adopt(
                    reinterpret_cast<HANDLE>(std::uintptr_t(value)), sizeBytes));
            }
            if (body->size() - offset > size_t(maximumPayloadBytes)) {
                message->descriptor.reset();
                io.release();
                close();
                if (error) *error = "The IPC payload exceeds the 16 MiB limit.";
                return ReceiveStatus::Error;
            }
            message->payload = body->substr(offset);
#else
            if (!parseSocketBody(*body, message, &_impl->pendingDescriptors, error)) {
                io.release();
                close();
                return ReceiveStatus::Error;
            }
#endif
            if (error) error->clear();
            return ReceiveStatus::Message;
        }
        if (!frameError.empty()) {
            io.release();
            close();
            if (error) *error = frameError;
            return ReceiveStatus::Error;
        }
        const std::int64_t remaining = deadline.remainingTime();
        if (remaining <= 0) {
            if (error) *error = "The IPC channel receive timed out.";
            return ReceiveStatus::Timeout;
        }
#ifdef _WIN32
        const int status = readPipeSome(io.pipe, _impl->readEvent, _impl->closeEvent,
            _impl->closed, _impl->framer, DWORD(std::min<std::int64_t>(remaining, 0x7fffffff)),
            error, timeoutHook);
        if (status == 1) continue;
        if (status == 0) {
            if (error) *error = "The IPC channel receive timed out.";
            return ReceiveStatus::Timeout;
        }
        const bool peerClosed = (status == -1);
        io.release();
        close();
        if (peerClosed) {
            if (error) *error = closedError();
            return ReceiveStatus::Closed;
        }
        return ReceiveStatus::Error;
#else
        struct pollfd descriptors[2] = {
            {io.fd, POLLIN, 0},
            {io.wakeFd, POLLIN, 0}
        };
        const int ready = ::poll(descriptors, 2, int(std::min<std::int64_t>(remaining, 0x7fffffff)));
        if (ready < 0) {
            if (errno == EINTR) continue;
            const auto pollError = systemError("poll");
            io.release();
            close();
            if (error) *error = pollError;
            return ReceiveStatus::Error;
        }
        if (_impl->closed.load(std::memory_order_acquire) || (descriptors[1].revents != 0)) {
            io.release();
            close();
            if (error) *error = closedError();
            return ReceiveStatus::Closed;
        }
        if (ready == 0) {
            if (error) *error = "The IPC channel receive timed out.";
            return ReceiveStatus::Timeout;
        }
        char data[kReadChunkBytes];
        char control[CMSG_SPACE(sizeof(int) * 8)];
        struct iovec iov{};
        iov.iov_base = data;
        iov.iov_len = sizeof(data);
        struct msghdr control_message{};
        control_message.msg_iov = &iov;
        control_message.msg_iovlen = 1;
        control_message.msg_control = control;
        control_message.msg_controllen = sizeof(control);
#ifdef MSG_CMSG_CLOEXEC
        constexpr int recvFlags = MSG_DONTWAIT | MSG_CMSG_CLOEXEC;
#else
        constexpr int recvFlags = MSG_DONTWAIT;
#endif
        const ssize_t received = ::recvmsg(io.fd, &control_message, recvFlags);
        if (received < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            const bool peerClosed = _impl->closed.load(std::memory_order_acquire)
                || errno == ECONNRESET || errno == EPIPE || errno == ESHUTDOWN;
            const auto receiveError = peerClosed ? closedError() : systemError("recvmsg");
            io.release();
            close();
            if (error) *error = receiveError;
            return peerClosed ? ReceiveStatus::Closed : ReceiveStatus::Error;
        }
        if (received == 0) {
            io.release();
            close();
            if (error) *error = closedError();
            return ReceiveStatus::Closed;
        }
        const char* controlError = nullptr;
        if (!adoptControlDescriptors(control_message, _impl->pendingDescriptors, &controlError)) {
            io.release();
            close();
            if (error) *error = std::string(controlError);
            return ReceiveStatus::Error;
        }
        if (!_impl->framer.append(std::string_view(data, static_cast<std::size_t>(received)), error)) {
            io.release();
            close();
            return ReceiveStatus::Error;
        }
#endif
    }
}

bool IpcChannel::isClosed() const
{
    return _impl->closed.load(std::memory_order_acquire);
}

void IpcChannel::close()
{
    if (_impl) _impl->close();
}
} // namespace Ipc
