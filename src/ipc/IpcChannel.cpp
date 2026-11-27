#include "ipc/IpcChannel.h"

#include "ipc/MessageFramer.h"

#include <QDeadlineTimer>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <unordered_map>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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
constexpr quint8 kDescriptorFlag = 0x01;
// One read must fit the framer's bound for an incomplete frame plus one chunk.
constexpr int kReadChunkBytes = int(Ipc::MessageFramer::readChunkBytes);
constexpr qsizetype kSendChunkBytes = 32 * 1024;
constexpr qint64 kSendTimeoutMs = 30000;
constexpr int kPeerConnectTimeoutMs = 10000;

QString closedError()
{
    return QStringLiteral("The IPC peer closed the channel.");
}

QString systemError(const QString& operation)
{
#ifdef Q_OS_WIN
    return QStringLiteral("%1 failed (%2).").arg(operation).arg(GetLastError());
#else
    return QStringLiteral("%1 failed: %2.").arg(operation,
        QString::fromLocal8Bit(std::strerror(errno)));
#endif
}

#ifdef Q_OS_WIN
QString win32Error(const QString& operation, DWORD code)
{
    return QStringLiteral("%1 failed (%2).").arg(operation).arg(code);
}

/**
 * @brief Builds the pipe DACL that admits only the current user and SYSTEM.
 * @details Everyone and anonymous clients are deliberately absent. The caller
 *  frees the returned descriptor with `LocalFree` after `CreateNamedPipe`.
 */
bool currentUserSecurityDescriptor(PSECURITY_DESCRIPTOR* descriptor, QString* error)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (error) *error = systemError(QStringLiteral("OpenProcessToken"));
        return false;
    }
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    QByteArray buffer(int(bytes), 0);
    const bool read = bytes != 0
        && GetTokenInformation(token, TokenUser, buffer.data(), bytes, &bytes);
    CloseHandle(token);
    if (!read) {
        if (error) *error = systemError(QStringLiteral("GetTokenInformation"));
        return false;
    }
    const PSID user = reinterpret_cast<const TOKEN_USER*>(buffer.constData())->User.Sid;
    LPWSTR userText = nullptr;
    if (!ConvertSidToStringSidW(user, &userText)) {
        if (error) *error = systemError(QStringLiteral("ConvertSidToStringSid"));
        return false;
    }
    const QString sddl = QStringLiteral("O:%1D:P(A;;GA;;;%1)(A;;GA;;;SY)")
        .arg(QString::fromWCharArray(userText));
    LocalFree(userText);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            reinterpret_cast<LPCWSTR>(sddl.utf16()), SDDL_REVISION_1, descriptor, nullptr)) {
        if (error) *error = systemError(
            QStringLiteral("ConvertStringSecurityDescriptorToSecurityDescriptor"));
        return false;
    }
    return true;
}
#endif

void appendLittleEndian64(QByteArray& bytes, quint64 value)
{
    const quint64 little = qToLittleEndian(value);
    bytes.append(reinterpret_cast<const char*>(&little), sizeof(little));
}

quint64 readLittleEndian64(const QByteArray& bytes, qsizetype offset)
{
    return qFromLittleEndian<quint64>(reinterpret_cast<const uchar*>(bytes.constData() + offset));
}

#ifdef Q_OS_WIN
bool brokenPipe(DWORD code)
{
    return code == ERROR_BROKEN_PIPE || code == ERROR_PIPE_NOT_CONNECTED || code == ERROR_NO_DATA;
}

int readPipeSome(HANDLE pipe, HANDLE readEvent, HANDLE closeEvent,
                 const std::atomic<bool>& closed, Ipc::MessageFramer& framer,
                 DWORD timeoutMs, QString* error,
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
            const QString waitError = timedOut ? QString() : systemError(QStringLiteral("WaitForMultipleObjects"));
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
        if (error) *error = systemError(QStringLiteral("ReadFile"));
        return -2;
    }
    if (received == 0) return -1;
    if (!framer.append(QByteArray(buffer, int(received)), error)) return -2;
    return 1;
}

bool writePipeBytes(HANDLE pipe, HANDLE writeEvent, HANDLE closeEvent,
                    const std::atomic<bool>& closed, const QByteArray& bytes, QString* error)
{
    qint64 offset = 0;
    while (offset < bytes.size()) {
        if (closed.load(std::memory_order_acquire)) {
            if (error) *error = closedError();
            return false;
        }
        ResetEvent(writeEvent);
        OVERLAPPED overlapped{};
        overlapped.hEvent = writeEvent;
        const DWORD chunk = DWORD(std::min<qint64>(bytes.size() - offset, 1024 * 1024));
        DWORD written = 0;
        BOOL ok = WriteFile(pipe, bytes.constData() + offset, chunk, nullptr, &overlapped);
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
                if (error) *error = QStringLiteral("The IPC channel write timed out.");
                return false;
            }
            if (wait != WAIT_OBJECT_0) {
                if (error) *error = systemError(QStringLiteral("WaitForMultipleObjects"));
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
            if (error) *error = systemError(QStringLiteral("WriteFile"));
            return false;
        }
        if (written == 0) {
            if (error) *error = QStringLiteral("The IPC channel wrote no bytes.");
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

bool setFdNonBlockCloexec(int fd, QString* error)
{
    const int fdFlags = ::fcntl(fd, F_GETFD);
    if (fdFlags < 0 || ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC) != 0) {
        if (error) *error = systemError(QStringLiteral("fcntl"));
        return false;
    }
    const int statusFlags = ::fcntl(fd, F_GETFL);
    if (statusFlags < 0 || ::fcntl(fd, F_SETFL, statusFlags | O_NONBLOCK) != 0) {
        if (error) *error = systemError(QStringLiteral("fcntl"));
        return false;
    }
    return true;
}

bool sendSocketFrame(int fd, const std::atomic<bool>& closed, const QByteArray& frame,
                     int descriptor, QString* error)
{
    // SIGPIPE would terminate the Host; suppress it per call on Linux and per
    // socket (SO_NOSIGPIPE) on macOS.
#ifdef Q_OS_LINUX
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    qsizetype offset = 0;
    while (offset < frame.size()) {
        if (closed.load(std::memory_order_acquire)) {
            if (error) *error = closedError();
            return false;
        }
        const qsizetype chunkBytes = std::min<qsizetype>(kSendChunkBytes, frame.size() - offset);
        struct iovec iov{};
        iov.iov_base = const_cast<char*>(frame.constData() + offset);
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
                    *error = QStringLiteral("The IPC channel write timed out.");
                else
                    *error = systemError(QStringLiteral("sendmsg"));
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

bool parseSocketBody(const QByteArray& body, Ipc::IpcChannel::Message* message,
                     PendingDescriptorRing* pendingDescriptors, QString* error)
{
    if (body.isEmpty()) {
        if (error) *error = QStringLiteral("The IPC message has no flags.");
        return false;
    }
    const quint8 flags = quint8(body.at(0));
    if ((flags & ~kDescriptorFlag) != 0) {
        if (error) *error = QStringLiteral("The IPC message has unknown flags.");
        return false;
    }
    qsizetype offset = 1;
    quint64 sizeBytes = 0;
    if (flags & kDescriptorFlag) {
        if (body.size() < offset + 8) {
            if (error) *error = QStringLiteral("The IPC descriptor header is truncated.");
            return false;
        }
        sizeBytes = readLittleEndian64(body, offset);
        offset += 8;
        if (pendingDescriptors->empty()) {
            if (error) *error = QStringLiteral("The IPC descriptor is missing.");
            return false;
        }
    }
    message->payload = body.mid(offset);
    if (flags & kDescriptorFlag) {
        int fd = -1;
        if (!pendingDescriptors->pop(&fd)) {
            if (error) *error = QStringLiteral("The IPC descriptor is missing.");
            return false;
        }
        message->descriptor.emplace(Ipc::RegionDescriptor::adopt(fd, sizeBytes));
    }
    return true;
}
#endif
} // namespace

namespace Ipc
{
struct IpcChannel::Impl
{
#ifndef Q_OS_WIN
    // Registry of host channels by the child's socket fd. Lock order: hostChildMutex() before stateMutex.
    // It lives in Impl because the type is private to IpcChannel.
    static std::mutex& hostChildMutex() noexcept
    {
        static std::mutex mutex;
        return mutex;
    }
    static std::unordered_map<int, Impl*>& hostChildFds() noexcept
    {
        static std::unordered_map<int, Impl*> fds;
        return fds;
    }
#endif

    QString endpoint;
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

    enum class DuplexFrameState { Incomplete, Complete, Invalid };
    [[nodiscard]] bool hasCompleteDuplexFrame() const noexcept
    {
        if (duplexReceiveSize < size_t(MessageFramer::headerBytes)) return false;
        const auto* bytes = reinterpret_cast<const uchar*>(duplexReceiveStorage.get());
        const quint64 identity = qFromLittleEndian<quint64>(bytes);
        const quint64 length = qFromLittleEndian<quint64>(bytes + 8);
        if (quint32(identity) != MessageFramer::defaultMagic
            || (identity >> 32) != MessageFramer::defaultVersion
            || length == 0 || length > quint64(maximumPayloadBytes + 64))
            return false;
        return duplexReceiveSize >= size_t(MessageFramer::headerBytes) + size_t(length);
    }

    DuplexFrameState peekDuplexFrame(const char** body, size_t* size) noexcept
    {
        if (duplexReceiveSize < size_t(MessageFramer::headerBytes))
            return DuplexFrameState::Incomplete;
        const auto* bytes = reinterpret_cast<const uchar*>(duplexReceiveStorage.get());
        const quint64 identity = qFromLittleEndian<quint64>(bytes);
        const quint64 length = qFromLittleEndian<quint64>(bytes + 8);
        if (quint32(identity) != MessageFramer::defaultMagic
            || (identity >> 32) != MessageFramer::defaultVersion
            || length == 0 || length > quint64(maximumPayloadBytes + 64))
            return DuplexFrameState::Invalid;
        const size_t frameSize = size_t(MessageFramer::headerBytes) + size_t(length);
        if (duplexReceiveSize < frameSize) return DuplexFrameState::Incomplete;
        *body = duplexReceiveStorage.get() + MessageFramer::headerBytes;
        *size = size_t(length);
        duplexConsumed = frameSize;
        return DuplexFrameState::Complete;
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
        const quint8 flags = quint8(body[0]);
        if ((flags & ~kDescriptorFlag) != 0) {
            if (failure) {
                *failure = {IpcFailure::Kind::ProtocolError, 0, "The IPC message has unknown flags."};
            }
            return DuplexFrameState::Invalid;
        }
        size_t offset = 1;
        quint64 sizeBytes = 0;
        if (flags & kDescriptorFlag) {
#ifdef Q_OS_WIN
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
            sizeBytes = qFromLittleEndian<quint64>(reinterpret_cast<const uchar*>(body + offset));
            offset += 8;
            if (bodySize < offset + 8) {
                if (failure) {
                    *failure = {IpcFailure::Kind::ProtocolError, 0,
                        "The IPC descriptor handle is truncated."};
                }
                return DuplexFrameState::Invalid;
            }
            const quint64 value = qFromLittleEndian<quint64>(
                reinterpret_cast<const uchar*>(body + offset));
            offset += 8;
            const auto handle = reinterpret_cast<HANDLE>(quintptr(value));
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
            sizeBytes = qFromLittleEndian<quint64>(reinterpret_cast<const uchar*>(body + offset));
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
        rx->size = qsizetype(payloadSize);
        return DuplexFrameState::Complete;
    }

    bool eofObserved = false;
#ifndef Q_OS_WIN
    alignas(cmsghdr) char duplexAncillary[CMSG_SPACE(sizeof(int) * 32)]{};
#endif
#ifdef Q_OS_WIN
    HANDLE pipe = nullptr;
    HANDLE peerProcess = nullptr;
    HANDLE readEvent = nullptr;
    HANDLE writeEvent = nullptr;
    HANDLE closeEvent = nullptr;
    std::function<void(void*)> readTimeoutHook;
    bool host = false;
    bool peerVerified = false;
#else
    int fd = -1;
    int childFd = -1;
    int closePipe[2] = {-1, -1};
    bool childConfigured = false;
    PendingDescriptorRing pendingDescriptors;
#endif

    ~Impl()
    {
        close();
        std::unique_lock<std::mutex> lock(stateMutex);
        handleIdleCv.wait(lock, [this] { return activeIoUsers == 0; });
#ifdef Q_OS_WIN
        if (readEvent) {
            CloseHandle(readEvent);
            readEvent = nullptr;
        }
        if (writeEvent) {
            CloseHandle(writeEvent);
            writeEvent = nullptr;
        }
        if (closeEvent) {
            CloseHandle(closeEvent);
            closeEvent = nullptr;
        }
#else
        pendingDescriptors.closeAll();
#endif
        framer.clear();
    }

    bool initEvents(QString* error)
    {
#ifdef Q_OS_WIN
        readEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        writeEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        closeEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!readEvent || !writeEvent || !closeEvent) {
            if (error) *error = systemError(QStringLiteral("CreateEvent"));
            return false;
        }
        return true;
#else
        if (::pipe(closePipe) != 0) {
            if (error) *error = systemError(QStringLiteral("pipe"));
            return false;
        }
        if (!setFdNonBlockCloexec(closePipe[0], error) || !setFdNonBlockCloexec(closePipe[1], error)) {
            ::close(closePipe[0]);
            ::close(closePipe[1]);
            closePipe[0] = -1;
            closePipe[1] = -1;
            return false;
        }
        return true;
#endif
    }

    void closeHandlesLocked()
    {
#ifdef Q_OS_WIN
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
        if (closePipe[0] >= 0) {
            ::close(closePipe[0]);
            closePipe[0] = -1;
        }
        if (closePipe[1] >= 0) {
            ::close(closePipe[1]);
            closePipe[1] = -1;
        }
#endif
    }

    struct IoGuard
    {
        Impl* impl = nullptr;
#ifdef Q_OS_WIN
        HANDLE pipe = nullptr;
        HANDLE peerProcess = nullptr;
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
#ifdef Q_OS_WIN
        if (closed.load(std::memory_order_acquire) || !pipe) return false;
        guard.pipe = pipe;
        guard.peerProcess = peerProcess;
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
#ifdef Q_OS_WIN
        if (!pipe) return false;
        guard.pipe = pipe;
        guard.peerProcess = peerProcess;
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

#ifdef Q_OS_WIN
void IpcChannel::setReadTimeoutHookForTest(std::function<void(void*)> hook)
{
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    _impl->readTimeoutHook = std::move(hook);
}
#endif

void IpcChannel::Impl::close()
{
#ifndef Q_OS_WIN
    std::lock_guard<std::mutex> registryLock(Impl::hostChildMutex());
#endif
    std::lock_guard<std::mutex> lock(stateMutex);
    const bool alreadyClosed = closed.exchange(true, std::memory_order_acq_rel);
#ifdef Q_OS_WIN
    if (!alreadyClosed) {
        if (closeEvent) SetEvent(closeEvent);
        if (pipe) CancelIoEx(pipe, nullptr);
    }
    if (activeIoUsers == 0) {
        closeHandlesLocked();
    }
#else
    if (!alreadyClosed) {
        if (closePipe[1] >= 0) {
            const char byte = 1;
            const ssize_t ignored = ::write(closePipe[1], &byte, 1);
            (void)ignored;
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

std::unique_ptr<IpcChannel> IpcChannel::createHost(QString* error)
{
#ifdef Q_OS_WIN
    return createHostWithPipeQuotaForTest(64 * 1024, 64 * 1024, error);
#else
    auto impl = std::make_unique<Impl>();
    if (!impl->initEvents(error)) return {};
#ifdef Q_OS_MACOS
    // Darwin's AF_UNIX implementation does not provide SOCK_SEQPACKET, so the
    // channel uses SOCK_STREAM and relies on the shared length-prefixed framer
    // for message boundaries. Linux uses SOCK_SEQPACKET.
    constexpr int socketType = SOCK_STREAM;
    constexpr int socketFlags = 0;
#elif defined(Q_OS_LINUX)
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
        if (error) *error = systemError(QStringLiteral("socketpair"));
        return {};
    }
#if !defined(Q_OS_LINUX)
    // Darwin and other POSIX systems have no SOCK_CLOEXEC. Mark both ends
    // before returning so no concurrent exec can inherit either of them; the
    // child modifier clears the flag on the child end before its own exec.
    for (const int descriptor : descriptors) {
        const int flags = ::fcntl(descriptor, F_GETFD);
        if (flags < 0 || ::fcntl(descriptor, F_SETFD, flags | FD_CLOEXEC) != 0) {
            const auto markError = systemError(QStringLiteral("fcntl"));
            ::close(descriptors[0]);
            ::close(descriptors[1]);
            if (error) *error = markError;
            return {};
        }
    }
#endif
    if (!setSendTimeout(descriptors[0]) || !setSendTimeout(descriptors[1])) {
        const auto timeoutError = systemError(QStringLiteral("setsockopt"));
        ::close(descriptors[0]);
        ::close(descriptors[1]);
        if (error) *error = timeoutError;
        return {};
    }
    impl->fd = descriptors[0];
    impl->childFd = descriptors[1];
#ifdef Q_OS_MACOS
    const int enabled = 1;
    ::setsockopt(impl->fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
    ::setsockopt(impl->childFd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
    impl->endpoint = QString::number(impl->childFd);
    {
        std::lock_guard<std::mutex> registryLock(Impl::hostChildMutex());
        Impl::hostChildFds()[impl->childFd] = impl.get();
    }
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::move(impl)));
#endif
}

std::unique_ptr<IpcChannel> IpcChannel::connectChild(const QString& endpoint, QString* error)
{
    auto impl = std::make_unique<Impl>();
    if (!impl->initEvents(error)) return {};
#ifdef Q_OS_WIN
    // A refused squatter can briefly hold the single Host instance. Wait for
    // the Host to free it instead of failing the intended child, which closes
    // the denial-of-service window a name guess alone would otherwise open.
    QDeadlineTimer deadline(kPeerConnectTimeoutMs);
    while (true) {
        impl->pipe = CreateFileW(reinterpret_cast<LPCWSTR>(endpoint.utf16()),
            GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (impl->pipe != INVALID_HANDLE_VALUE) break;
        const DWORD code = GetLastError();
        const qint64 remaining = deadline.remainingTime();
        if (code != ERROR_PIPE_BUSY || remaining <= 0) {
            impl->pipe = nullptr;
            if (error) *error = win32Error(QStringLiteral("CreateFile"), code);
            return {};
        }
        if (!WaitNamedPipeW(reinterpret_cast<LPCWSTR>(endpoint.utf16()),
                DWORD(std::min<qint64>(remaining, 0x7fffffff)))) {
            const DWORD waitCode = GetLastError();
            impl->pipe = nullptr;
            if (error) *error = win32Error(QStringLiteral("WaitNamedPipe"), waitCode);
            return {};
        }
    }
#else
    bool converted = false;
    const int fd = endpoint.toInt(&converted);
    if (!converted || fd < 0) {
        if (error) *error = QStringLiteral("The IPC child endpoint is invalid.");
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
        if (error) *error = systemError(QStringLiteral("getsockopt"));
        return {};
    }
#ifdef Q_OS_MACOS
    const int enabled = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
    if (!setSendTimeout(fd)) {
        const auto timeoutError = systemError(QStringLiteral("setsockopt"));
        ::close(fd);
        if (error) *error = timeoutError;
        return {};
    }
    impl->fd = fd;
#endif
    impl->endpoint = endpoint;
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::move(impl)));
}

QString IpcChannel::childEndpoint() const
{
    return _impl->endpoint;
}

bool IpcChannel::childProcessSetup(std::function<void()>* setup, QString* error)
{
    if (!setup) {
        if (error) *error = QStringLiteral("The IPC child setup target is null.");
        return false;
    }
    if (*setup) {
        if (error) *error = QStringLiteral("The IPC child setup target is already set.");
        return false;
    }
#ifdef Q_OS_WIN
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (error) *error = closedError();
        return false;
    }
    if (error) error->clear();
    return true;
#else
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    if (_impl->closed.load(std::memory_order_acquire) || _impl->childFd < 0) {
        if (error) *error = QStringLiteral("The IPC child endpoint is unavailable.");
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

bool IpcChannel::waitForPeer(qint64 peerProcessId, int timeoutMs, QString* error)
{
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (error) *error = closedError();
        return false;
    }
#ifdef Q_OS_WIN
    if (peerProcessId <= 0 || quint64(peerProcessId) > MAXDWORD) {
        if (error) *error = QStringLiteral("The IPC peer process id is invalid.");
        return false;
    }
    Impl::IoGuard io;
    if (!_impl->acquireIo(io)) {
        if (error) *error = closedError();
        return false;
    }
    const DWORD expectedProcessId = DWORD(peerProcessId);
    QDeadlineTimer deadline(std::max(0, timeoutMs));
    DWORD rejectedProcessId = 0;
    while (true) {
        if (_impl->closed.load(std::memory_order_acquire)) {
            if (error) *error = closedError();
            return false;
        }
        const qint64 remaining = deadline.remainingTime();
        if (remaining <= 0) {
            if (error) {
                *error = rejectedProcessId
                    ? QStringLiteral("The IPC peer did not connect in time "
                        "(rejected client process %1, expected process %2).")
                        .arg(rejectedProcessId).arg(expectedProcessId)
                    : QStringLiteral("The IPC peer did not connect in time.");
            }
            return false;
        }
        OVERLAPPED overlapped{};
        overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!overlapped.hEvent) {
            if (error) *error = systemError(QStringLiteral("CreateEvent"));
            return false;
        }
        BOOL connected = ConnectNamedPipe(io.pipe, &overlapped);
        DWORD code = connected ? ERROR_SUCCESS : GetLastError();
        if (!connected && code == ERROR_IO_PENDING) {
            HANDLE events[2] = {overlapped.hEvent, _impl->closeEvent};
            const DWORD wait = WaitForMultipleObjects(2, events, FALSE,
                DWORD(std::min<qint64>(remaining, 0x7fffffff)));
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
                if (error) *error = QStringLiteral("The IPC peer did not connect in time.");
                return false;
            }
            if (wait != WAIT_OBJECT_0) {
                const auto waitErr = systemError(QStringLiteral("WaitForMultipleObjects"));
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
                if (error) *error = systemError(QStringLiteral("ConnectNamedPipe"));
                return false;
            }
            if (!GetNamedPipeClientProcessId(io.pipe, &clientProcessId)) {
                const auto verifyError = systemError(QStringLiteral("GetNamedPipeClientProcessId"));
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
            const auto disconnectError = systemError(QStringLiteral("DisconnectNamedPipe"));
            io.release();
            _impl->close();
            if (error) *error = disconnectError;
            return false;
        }
    }
    HANDLE peerHandle = OpenProcess(PROCESS_DUP_HANDLE, FALSE, expectedProcessId);
    if (!peerHandle) {
        if (error) *error = systemError(QStringLiteral("OpenProcess"));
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
    Q_UNUSED(timeoutMs);
    const bool sameProcess = (peerProcessId == qint64(::getpid()));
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

#ifdef Q_OS_WIN
std::unique_ptr<IpcChannel> IpcChannel::createHostWithPipeQuotaForTest(
    quint32 outBytes, quint32 inBytes, QString* error)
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
    const auto endpoint = QStringLiteral("\\\\.\\pipe\\pg-ipc-")
        + QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'));
    impl->pipe = CreateNamedPipeW(reinterpret_cast<LPCWSTR>(endpoint.utf16()),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, outBytes, inBytes, 0, &attributes);
    const DWORD code = GetLastError();
    LocalFree(descriptor);
    if (impl->pipe == INVALID_HANDLE_VALUE) {
        impl->pipe = nullptr;
        if (error) *error = win32Error(QStringLiteral("CreateNamedPipe"), code);
        return {};
    }
    impl->host = true;
    impl->endpoint = endpoint;
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::move(impl)));
}
#endif

qsizetype IpcChannel::bufferedReceiveBytesForTest() const noexcept
{
    std::lock_guard<std::mutex> lock(_impl->stateMutex);
    if (_impl->duplex) {
        return qsizetype(_impl->duplexReceiveSize - _impl->duplexConsumed);
    }
    return qsizetype(_impl->framer.bufferedBytes());
}

void IpcChannel::wakeDuplex() noexcept
{
}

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
    if (tx && !tx->empty() && !tx->complete()) {
        if (failure) *failure = {IpcFailure::Kind::InvalidArgument, 0, "pumpDuplex"};
        return DuplexEvent::Error;
    }
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (failure) *failure = {IpcFailure::Kind::Closed, 0, "close"};
        return DuplexEvent::Closed;
    }
    Impl::IoGuard io;
    if (!_impl->acquireDuplexIo(io)) {
        const bool isClosed = _impl->closed.load(std::memory_order_acquire);
        if (failure) {
            *failure = isClosed
                ? IpcFailure{IpcFailure::Kind::Closed, 0, "close"}
                : IpcFailure{IpcFailure::Kind::InvalidArgument, 0, "pumpDuplex"};
        }
        return isClosed ? DuplexEvent::Closed : DuplexEvent::Error;
    }

    _impl->compactDuplexReceive();
    QDeadlineTimer waitTimer(deadline.timeoutMs < 0 ? -1 : deadline.timeoutMs);

    while (true) {
        if (_impl->closed.load(std::memory_order_acquire)) {
            io.release();
            if (failure) *failure = {IpcFailure::Kind::Closed, 0, "close"};
            return DuplexEvent::Closed;
        }
        const auto frameState = _impl->extractBufferedDuplexFrame(rx, failure);
        if (frameState == Impl::DuplexFrameState::Complete) {
            return DuplexEvent::ReadComplete;
        }
        if (frameState == Impl::DuplexFrameState::Invalid) {
            io.release();
            close();
            return DuplexEvent::Error;
        }
        if (_impl->eofObserved) {
            io.release();
            close();
            if (failure) *failure = {IpcFailure::Kind::PeerClosed, 0, "eof"};
            return DuplexEvent::Closed;
        }
        const qint64 remaining = deadline.timeoutMs < 0
            ? 0x7fffffff
            : waitTimer.remainingTime();
        if (deadline.timeoutMs >= 0 && remaining <= 0) {
            return DuplexEvent::Timeout;
        }
        const size_t space = Impl::duplexReceiveCapacity - _impl->duplexReceiveSize;
        if (space == 0) {
            io.release();
            close();
            if (failure) {
                *failure = {IpcFailure::Kind::ProtocolError, 0,
                    "IPC message buffer exceeded its bound."};
            }
            return DuplexEvent::Error;
        }
        const size_t readCap = std::min<size_t>(size_t(kReadChunkBytes), space);
#ifdef Q_OS_WIN
        ResetEvent(_impl->readEvent);
        OVERLAPPED overlapped{};
        overlapped.hEvent = _impl->readEvent;
        DWORD received = 0;
        BOOL ok = ReadFile(io.pipe, _impl->duplexReceiveStorage.get() + _impl->duplexReceiveSize,
                           DWORD(readCap), nullptr, &overlapped);
        DWORD code = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && code == ERROR_IO_PENDING) {
            HANDLE events[2] = {_impl->readEvent, _impl->closeEvent};
            const DWORD timeout = deadline.timeoutMs < 0
                ? INFINITE
                : DWORD(std::min<qint64>(remaining, 0x7fffffff));
            const DWORD wait = WaitForMultipleObjects(2, events, FALSE, timeout);
            if (wait == WAIT_OBJECT_0 + 1) {
                CancelIoEx(io.pipe, &overlapped);
                ok = GetOverlappedResult(io.pipe, &overlapped, &received, TRUE);
                code = ok ? ERROR_SUCCESS : GetLastError();
                if (ok && received > 0) {
                    _impl->duplexReceiveSize += size_t(received);
                    if (_impl->extractBufferedDuplexFrame(rx, failure)
                        == Impl::DuplexFrameState::Complete) {
                        return DuplexEvent::ReadComplete;
                    }
                }
                io.release();
                if (failure) *failure = {IpcFailure::Kind::Closed, 0, "close"};
                return DuplexEvent::Closed;
            }
            if (wait == WAIT_TIMEOUT) {
                CancelIoEx(io.pipe, &overlapped);
                ok = GetOverlappedResult(io.pipe, &overlapped, &received, TRUE);
                code = ok ? ERROR_SUCCESS : GetLastError();
                if (!ok && code == ERROR_OPERATION_ABORTED) {
                    return DuplexEvent::Timeout;
                }
            } else if (wait != WAIT_OBJECT_0) {
                const DWORD waitCode = GetLastError();
                CancelIoEx(io.pipe, &overlapped);
                GetOverlappedResult(io.pipe, &overlapped, &received, TRUE);
                io.release();
                close();
                if (failure) {
                    *failure = {IpcFailure::Kind::SystemError, waitCode, "WaitForMultipleObjects"};
                }
                return DuplexEvent::Error;
            } else {
                ok = GetOverlappedResult(io.pipe, &overlapped, &received, FALSE);
                code = ok ? ERROR_SUCCESS : GetLastError();
            }
        } else if (ok) {
            ok = GetOverlappedResult(io.pipe, &overlapped, &received, FALSE);
            code = ok ? ERROR_SUCCESS : GetLastError();
        }
        if (!ok) {
            if (_impl->closed.load(std::memory_order_acquire)) {
                io.release();
                if (failure) *failure = {IpcFailure::Kind::Closed, code, "ReadFile"};
                return DuplexEvent::Closed;
            }
            if (brokenPipe(code)) {
                _impl->eofObserved = true;
                io.release();
                close();
                if (failure) *failure = {IpcFailure::Kind::PeerClosed, code, "ReadFile"};
                return DuplexEvent::Closed;
            }
            io.release();
            close();
            if (failure) *failure = {IpcFailure::Kind::SystemError, code, "ReadFile"};
            return DuplexEvent::Error;
        }
        if (received == 0) {
            _impl->eofObserved = true;
            io.release();
            close();
            if (failure) *failure = {IpcFailure::Kind::PeerClosed, 0, "ReadFile"};
            return DuplexEvent::Closed;
        }
        _impl->duplexReceiveSize += size_t(received);
#else
        struct pollfd descriptors[2] = {
            {io.fd, POLLIN, 0},
            {io.wakeFd, POLLIN, 0}
        };
        const int pollMs = deadline.timeoutMs < 0
            ? -1
            : int(std::min<qint64>(remaining, 0x7fffffff));
        const int ready = ::poll(descriptors, 2, pollMs);
        if (ready < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            io.release();
            close();
            if (failure) *failure = {IpcFailure::Kind::SystemError, quint32(err), "poll"};
            return DuplexEvent::Error;
        }
        if (_impl->closed.load(std::memory_order_acquire) || (descriptors[1].revents != 0)) {
            io.release();
            close();
            if (failure) *failure = {IpcFailure::Kind::Closed, 0, "close"};
            return DuplexEvent::Closed;
        }
        if (ready == 0) {
            return DuplexEvent::Timeout;
        }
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
        const ssize_t received = ::recvmsg(io.fd, &controlMessage, recvFlags);
        if (received < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            const int err = errno;
            const bool peerClosed = _impl->closed.load(std::memory_order_acquire)
                || err == ECONNRESET || err == EPIPE || err == ESHUTDOWN;
            io.release();
            close();
            if (failure) {
                *failure = {
                    peerClosed ? IpcFailure::Kind::PeerClosed : IpcFailure::Kind::SystemError,
                    quint32(err),
                    "recvmsg"
                };
            }
            return peerClosed ? DuplexEvent::Closed : DuplexEvent::Error;
        }
        if (received == 0) {
            _impl->eofObserved = true;
            io.release();
            close();
            if (failure) *failure = {IpcFailure::Kind::PeerClosed, 0, "recvmsg"};
            return DuplexEvent::Closed;
        }
        const char* controlError = nullptr;
        if (!adoptControlDescriptors(controlMessage, _impl->pendingDescriptors, &controlError)) {
            io.release();
            close();
            if (failure) *failure = {IpcFailure::Kind::ProtocolError, 0, controlError};
            return DuplexEvent::Error;
        }
        _impl->duplexReceiveSize += size_t(received);
#endif
    }
}

bool IpcChannel::beginDuplex(QString* error)
{
    std::lock_guard<std::mutex> sendLock(_impl->sendMutex);
    std::lock_guard<std::mutex> stateLock(_impl->stateMutex);
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (error) *error = closedError();
        return false;
    }
    if (_impl->duplex || _impl->activeIoUsers != 0) {
        if (error) *error = QStringLiteral("The IPC channel is already in use.");
        return false;
    }
    std::unique_ptr<char[]> storage(new (std::nothrow) char[Impl::duplexReceiveCapacity]);
    if (!storage) {
        if (error) *error = QStringLiteral("Cannot allocate IPC duplex receive storage.");
        return false;
    }
    _impl->duplexReceiveSize = _impl->framer.takeBuffered(storage.get(), Impl::duplexReceiveCapacity);
    _impl->duplexReceiveStorage = std::move(storage);
    _impl->duplex = true;
    if (error) error->clear();
    return true;
}

bool IpcChannel::send(const QByteArray& payload, QString* error)
{
    return sendInternal(payload, nullptr, false, error);
}

bool IpcChannel::sendWithDescriptor(const QByteArray& payload, const RegionDescriptor& descriptor,
                                    QString* error)
{
    return sendInternal(payload, &descriptor, false, error);
}

bool IpcChannel::sendReadOnlyDescriptor(const QByteArray& payload, const RegionDescriptor& descriptor,
                                        QString* error)
{
    return sendInternal(payload, &descriptor, true, error);
}

bool IpcChannel::sendInternal(const QByteArray& payload, const RegionDescriptor* descriptor,
                              bool readOnlyDescriptor, QString* error)
{
    std::lock_guard<std::mutex> sendLock(_impl->sendMutex);
    if (_impl->closed.load(std::memory_order_acquire)) {
        if (error) *error = closedError();
        return false;
    }
    if (payload.size() > maximumPayloadBytes) {
        if (error) *error = QStringLiteral("The IPC payload exceeds the 16 MiB limit.");
        return false;
    }
    if (descriptor && !descriptor->valid()) {
        if (error) *error = QStringLiteral("The IPC region descriptor is invalid.");
        return false;
    }

    Impl::IoGuard io;
    bool duplexRefused = false;
    if (!_impl->acquireIo(io, &duplexRefused)) {
        if (error) *error = duplexRefused
            ? QStringLiteral("Synchronous IPC operations are unavailable in duplex mode.") : closedError();
        return false;
    }

#ifdef Q_OS_WIN
    {
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        if (_impl->host && !_impl->peerVerified) {
            if (error) *error = QStringLiteral("The IPC peer has not been verified.");
            return false;
        }
    }
#else
    if (descriptor && readOnlyDescriptor) {
        const int statusFlags = ::fcntl(descriptor->native(), F_GETFL);
        if (statusFlags < 0) {
            if (error) *error = systemError(QStringLiteral("fcntl"));
            return false;
        }
        if ((statusFlags & O_ACCMODE) != O_RDONLY) {
            if (error) *error = QStringLiteral("A read-only IPC export requires an O_RDONLY descriptor.");
            return false;
        }
        struct stat info{};
        if (::fstat(descriptor->native(), &info) != 0) {
            if (error) *error = systemError(QStringLiteral("fstat"));
            return false;
        }
        if (info.st_size < 0 || quint64(info.st_size) < descriptor->sizeBytes()) {
            if (error) *error = QStringLiteral("The IPC region descriptor is smaller than its declared size.");
            return false;
        }
    }
#endif
    QByteArray body;
    body.reserve(payload.size() + 17);
    body.append(descriptor ? char(kDescriptorFlag) : char(0));
    if (descriptor) appendLittleEndian64(body, descriptor->sizeBytes());
#ifdef Q_OS_WIN
    if (descriptor) {
        if (!io.peerProcess) {
            if (error) *error = QStringLiteral("The IPC peer process is unknown.");
            return false;
        }
        HANDLE remote = nullptr;
        const DWORD desiredAccess = readOnlyDescriptor ? FILE_MAP_READ : 0;
        const DWORD duplicateOptions = readOnlyDescriptor ? 0 : DUPLICATE_SAME_ACCESS;
        if (!DuplicateHandle(GetCurrentProcess(), descriptor->native(), io.peerProcess,
                &remote, desiredAccess, FALSE, duplicateOptions)) {
            if (error) *error = systemError(QStringLiteral("DuplicateHandle"));
            return false;
        }
        // The duplicate now belongs to the peer; a failed write cannot revoke it.
        appendLittleEndian64(body, quint64(reinterpret_cast<quintptr>(remote)));
    }
#endif
    body.append(payload);
    const auto frame = encodeMessageFrame(body);
#ifdef Q_OS_WIN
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

IpcChannel::ReceiveStatus IpcChannel::receive(Message* message, int timeoutMs, QString* error)
{
    if (!message) {
        if (error) *error = QStringLiteral("The IPC receive target is null.");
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
            ? QStringLiteral("Synchronous IPC operations are unavailable in duplex mode.") : closedError();
        return duplexRefused ? ReceiveStatus::Error : ReceiveStatus::Closed;
    }
#ifdef Q_OS_WIN
    std::function<void(void*)> timeoutHook;
    {
        std::lock_guard<std::mutex> lock(_impl->stateMutex);
        timeoutHook = _impl->readTimeoutHook;
    }
#endif
    QDeadlineTimer deadline(timeoutMs);
    while (true) {
        if (_impl->closed.load(std::memory_order_acquire)) {
            io.release();
            if (error) *error = closedError();
            return ReceiveStatus::Closed;
        }
        QString frameError;
        if (auto body = _impl->framer.take(&frameError)) {
#ifdef Q_OS_WIN
            if (body->isEmpty()) {
                io.release();
                close();
                if (error) *error = QStringLiteral("The IPC message has no flags.");
                return ReceiveStatus::Error;
            }
            const quint8 flags = quint8(body->at(0));
            if ((flags & ~kDescriptorFlag) != 0) {
                io.release();
                close();
                if (error) *error = QStringLiteral("The IPC message has unknown flags.");
                return ReceiveStatus::Error;
            }
            if ((flags & kDescriptorFlag) && _impl->host) {
                // Only the Host may hand a region to the worker. Adopting a
                // worker-supplied 64-bit value would let the worker close an
                // arbitrary Host handle.
                io.release();
                close();
                if (error) *error = QStringLiteral(
                    "The IPC Host endpoint does not accept region descriptors.");
                return ReceiveStatus::Error;
            }
            qsizetype offset = 1;
            quint64 sizeBytes = 0;
            if (flags & kDescriptorFlag) {
                if (body->size() < offset + 8) {
                    io.release();
                    close();
                    if (error) *error = QStringLiteral("The IPC descriptor header is truncated.");
                    return ReceiveStatus::Error;
                }
                sizeBytes = readLittleEndian64(*body, offset);
                offset += 8;
                if (body->size() < offset + 8) {
                    io.release();
                    close();
                    if (error) *error = QStringLiteral("The IPC descriptor handle is truncated.");
                    return ReceiveStatus::Error;
                }
                const quint64 value = readLittleEndian64(*body, offset);
                offset += 8;
                message->descriptor.emplace(RegionDescriptor::adopt(
                    reinterpret_cast<HANDLE>(quintptr(value)), sizeBytes));
            }
            message->payload = body->mid(offset);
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
        if (!frameError.isEmpty()) {
            io.release();
            close();
            if (error) *error = frameError;
            return ReceiveStatus::Error;
        }
        const qint64 remaining = deadline.remainingTime();
        if (remaining <= 0) {
            if (error) *error = QStringLiteral("The IPC channel receive timed out.");
            return ReceiveStatus::Timeout;
        }
#ifdef Q_OS_WIN
        const int status = readPipeSome(io.pipe, _impl->readEvent, _impl->closeEvent,
            _impl->closed, _impl->framer, DWORD(std::min<qint64>(remaining, 0x7fffffff)),
            error, timeoutHook);
        if (status == 1) continue;
        if (status == 0) {
            if (error) *error = QStringLiteral("The IPC channel receive timed out.");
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
        const int ready = ::poll(descriptors, 2, int(std::min<qint64>(remaining, 0x7fffffff)));
        if (ready < 0) {
            if (errno == EINTR) continue;
            const auto pollError = systemError(QStringLiteral("poll"));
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
            if (error) *error = QStringLiteral("The IPC channel receive timed out.");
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
            const auto receiveError = peerClosed ? closedError() : systemError(QStringLiteral("recvmsg"));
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
            if (error) *error = QString::fromLatin1(controlError);
            return ReceiveStatus::Error;
        }
        if (!_impl->framer.append(QByteArray(data, int(received)), error)) {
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
