#include "ipc/IpcChannel.h"

#include "ipc/MessageFramer.h"

#include <QDeadlineTimer>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <cstring>
#include <deque>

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

int readPipeSome(HANDLE pipe, Ipc::MessageFramer& framer, DWORD timeoutMs, QString* error,
                 const std::function<void(void*)>& timeoutHook)
{
    char buffer[kReadChunkBytes];
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!overlapped.hEvent) {
        if (error) *error = systemError(QStringLiteral("CreateEvent"));
        return -2;
    }
    DWORD received = 0;
    BOOL ok = ReadFile(pipe, buffer, sizeof(buffer), nullptr, &overlapped);
    DWORD code = ok ? ERROR_SUCCESS : GetLastError();
    bool timedOut = false;
    if (!ok && code == ERROR_IO_PENDING) {
        const DWORD wait = WaitForSingleObject(overlapped.hEvent, timeoutMs);
        timedOut = wait == WAIT_TIMEOUT;
        if (timedOut && timeoutHook) timeoutHook(overlapped.hEvent);
        if (wait != WAIT_OBJECT_0) {
            const QString waitError = timedOut ? QString() : systemError(QStringLiteral("WaitForSingleObject"));
            CancelIoEx(pipe, &overlapped);
            // The operation may have completed before cancellation. Always drain it
            // before the stack buffer, OVERLAPPED and event leave scope.
            ok = GetOverlappedResult(pipe, &overlapped, &received, TRUE);
            code = ok ? ERROR_SUCCESS : GetLastError();
            if (!timedOut) {
                CloseHandle(overlapped.hEvent);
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
    CloseHandle(overlapped.hEvent);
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

bool writePipeBytes(HANDLE pipe, const QByteArray& bytes, QString* error)
{
    qint64 offset = 0;
    while (offset < bytes.size()) {
        OVERLAPPED overlapped{};
        overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!overlapped.hEvent) {
            if (error) *error = systemError(QStringLiteral("CreateEvent"));
            return false;
        }
        const DWORD chunk = DWORD(std::min<qint64>(bytes.size() - offset, 1024 * 1024));
        DWORD written = 0;
        BOOL ok = WriteFile(pipe, bytes.constData() + offset, chunk, nullptr, &overlapped);
        DWORD code = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && code == ERROR_IO_PENDING) {
            const DWORD wait = WaitForSingleObject(overlapped.hEvent, DWORD(kSendTimeoutMs));
            if (wait == WAIT_TIMEOUT) {
                CancelIoEx(pipe, &overlapped);
                WaitForSingleObject(overlapped.hEvent, INFINITE);
                CloseHandle(overlapped.hEvent);
                if (error) *error = QStringLiteral("The IPC channel write timed out.");
                return false;
            }
            if (wait != WAIT_OBJECT_0) {
                if (error) *error = systemError(QStringLiteral("WaitForSingleObject"));
                CloseHandle(overlapped.hEvent);
                return false;
            }
            ok = TRUE;
        }
        if (ok) {
            ok = GetOverlappedResult(pipe, &overlapped, &written, FALSE);
            code = ok ? ERROR_SUCCESS : GetLastError();
        }
        CloseHandle(overlapped.hEvent);
        if (!ok) {
            if (brokenPipe(code)) {
                if (error) *error = closedError();
                return false;
            }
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

bool sendSocketFrame(int fd, const QByteArray& frame, int descriptor, QString* error)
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
                if (code == EPIPE || code == ECONNRESET)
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

bool parseSocketBody(const QByteArray& body, Ipc::IpcChannel::Message* message,
                     std::deque<int>* pendingDescriptors, QString* error)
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
        const int fd = pendingDescriptors->front();
        pendingDescriptors->pop_front();
        message->descriptor.emplace(Ipc::RegionDescriptor::adopt(fd, sizeBytes));
    }
    return true;
}
#endif
}

namespace Ipc
{
struct IpcChannel::Impl
{
    QString endpoint;
    bool closed = false;
    MessageFramer framer{maximumPayloadBytes + 64};
#ifdef Q_OS_WIN
    HANDLE pipe = nullptr;
    std::function<void(void*)> readTimeoutHook;
    HANDLE peerProcess = nullptr;
    bool host = false;
    bool peerVerified = false;
#else
    int fd = -1;
    int childFd = -1;
    bool childConfigured = false;
    std::deque<int> pendingDescriptors;
#endif

    void close();
};

#ifdef Q_OS_WIN
void IpcChannel::setReadTimeoutHookForTest(std::function<void(void*)> hook)
{
    _impl->readTimeoutHook = std::move(hook);
}
#endif

void IpcChannel::Impl::close()
{
    if (closed) return;
    closed = true;
#ifdef Q_OS_WIN
    if (pipe) {
        CancelIoEx(pipe, nullptr);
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
    if (childFd >= 0) {
        ::close(childFd);
        childFd = -1;
    }
    for (const int pending : pendingDescriptors) ::close(pending);
    pendingDescriptors.clear();
#endif
    framer.clear();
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
    auto impl = std::make_unique<Impl>();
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
        1, 64 * 1024, 64 * 1024, 0, &attributes);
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
#else
    auto impl = std::make_unique<Impl>();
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
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::move(impl)));
#endif
}

std::unique_ptr<IpcChannel> IpcChannel::connectChild(const QString& endpoint, QString* error)
{
    auto impl = std::make_unique<Impl>();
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
    if (_impl->closed) {
        if (error) *error = closedError();
        return false;
    }
    if (error) error->clear();
    return true;
#else
    if (_impl->closed || _impl->childFd < 0) {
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
    if (_impl->closed) {
        if (error) *error = closedError();
        return false;
    }
#ifdef Q_OS_WIN
    if (peerProcessId <= 0 || quint64(peerProcessId) > MAXDWORD) {
        if (error) *error = QStringLiteral("The IPC peer process id is invalid.");
        return false;
    }
    const DWORD expectedProcessId = DWORD(peerProcessId);
    QDeadlineTimer deadline(std::max(0, timeoutMs));
    DWORD rejectedProcessId = 0;
    while (true) {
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
        BOOL connected = ConnectNamedPipe(_impl->pipe, &overlapped);
        DWORD code = connected ? ERROR_SUCCESS : GetLastError();
        if (!connected && code == ERROR_IO_PENDING) {
            const DWORD wait = WaitForSingleObject(overlapped.hEvent,
                DWORD(std::min<qint64>(remaining, 0x7fffffff)));
            if (wait == WAIT_TIMEOUT) {
                CancelIoEx(_impl->pipe, &overlapped);
                WaitForSingleObject(overlapped.hEvent, INFINITE);
                CloseHandle(overlapped.hEvent);
                if (error) *error = QStringLiteral("The IPC peer did not connect in time.");
                return false;
            }
            if (wait != WAIT_OBJECT_0) {
                if (error) *error = systemError(QStringLiteral("WaitForSingleObject"));
                CloseHandle(overlapped.hEvent);
                return false;
            }
            DWORD transferred = 0;
            connected = GetOverlappedResult(_impl->pipe, &overlapped, &transferred, FALSE);
            code = connected ? ERROR_SUCCESS : GetLastError();
        }
        CloseHandle(overlapped.hEvent);
        DWORD clientProcessId = 0;
        if (!connected && code == ERROR_NO_DATA) {
            // A client connected and closed before the connect call. If a new
            // client already attached, verify it below; otherwise reset the
            // stale instance and keep waiting instead of failing the peer.
            if (!GetNamedPipeClientProcessId(_impl->pipe, &clientProcessId)) {
                DisconnectNamedPipe(_impl->pipe);
                continue;
            }
        } else {
            if (!connected && code != ERROR_PIPE_CONNECTED) {
                if (error) *error = systemError(QStringLiteral("ConnectNamedPipe"));
                return false;
            }
            if (!GetNamedPipeClientProcessId(_impl->pipe, &clientProcessId)) {
                const auto verifyError = systemError(QStringLiteral("GetNamedPipeClientProcessId"));
                // An unverified client must never receive a frame.
                _impl->close();
                if (error) *error = verifyError;
                return false;
            }
        }
        if (clientProcessId == expectedProcessId) break;
        // A process of the same user connected first. Refuse it without
        // writing anything and free the instance for the intended child.
        rejectedProcessId = clientProcessId;
        if (!DisconnectNamedPipe(_impl->pipe)) {
            const DWORD disconnectCode = GetLastError();
            // The refused client may have closed first; the instance is then
            // already free for the next connect attempt.
            if (disconnectCode == ERROR_PIPE_NOT_CONNECTED) continue;
            const auto disconnectError = systemError(QStringLiteral("DisconnectNamedPipe"));
            _impl->close();
            if (error) *error = disconnectError;
            return false;
        }
    }
    _impl->peerProcess = OpenProcess(PROCESS_DUP_HANDLE, FALSE, expectedProcessId);
    if (!_impl->peerProcess) {
        if (error) *error = systemError(QStringLiteral("OpenProcess"));
        return false;
    }
    _impl->peerVerified = true;
    if (error) error->clear();
    return true;
#else
    Q_UNUSED(peerProcessId);
    Q_UNUSED(timeoutMs);
    // The peer inherited its end before exec; the Host no longer needs it.
    if (_impl->childFd >= 0) {
        ::close(_impl->childFd);
        _impl->childFd = -1;
    }
    if (error) error->clear();
    return true;
#endif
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
    if (_impl->closed) {
        if (error) *error = closedError();
        return false;
    }
#ifdef Q_OS_WIN
    if (_impl->host && !_impl->peerVerified) {
        if (error) *error = QStringLiteral("The IPC peer has not been verified.");
        return false;
    }
#endif
    if (payload.size() > maximumPayloadBytes) {
        if (error) *error = QStringLiteral("The IPC payload exceeds the 16 MiB limit.");
        return false;
    }
    if (descriptor && !descriptor->valid()) {
        if (error) *error = QStringLiteral("The IPC region descriptor is invalid.");
        return false;
    }
#ifndef Q_OS_WIN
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
        if (!_impl->peerProcess) {
            if (error) *error = QStringLiteral("The IPC peer process is unknown.");
            return false;
        }
        HANDLE remote = nullptr;
        const DWORD desiredAccess = readOnlyDescriptor ? FILE_MAP_READ : 0;
        const DWORD duplicateOptions = readOnlyDescriptor ? 0 : DUPLICATE_SAME_ACCESS;
        if (!DuplicateHandle(GetCurrentProcess(), descriptor->native(), _impl->peerProcess,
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
    if (!writePipeBytes(_impl->pipe, frame, error)) {
        // A failed or timed-out write may leave a partial frame on the pipe.
        // Close so a later frame can never follow a truncated one.
        _impl->close();
        return false;
    }
#else
    if (!sendSocketFrame(_impl->fd, frame, descriptor ? descriptor->native() : -1, error)) {
        // A partially written frame cannot be resumed; close the channel so
        // the peer never sees the next header glued to a truncated frame.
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
    if (_impl->closed) {
        if (error) *error = closedError();
        return ReceiveStatus::Closed;
    }
    QDeadlineTimer deadline(timeoutMs);
    while (true) {
        QString frameError;
        if (auto body = _impl->framer.take(&frameError)) {
#ifdef Q_OS_WIN
            if (body->isEmpty()) {
                close();
                if (error) *error = QStringLiteral("The IPC message has no flags.");
                return ReceiveStatus::Error;
            }
            const quint8 flags = quint8(body->at(0));
            if ((flags & ~kDescriptorFlag) != 0) {
                close();
                if (error) *error = QStringLiteral("The IPC message has unknown flags.");
                return ReceiveStatus::Error;
            }
            if ((flags & kDescriptorFlag) && _impl->host) {
                // Only the Host may hand a region to the worker. Adopting a
                // worker-supplied 64-bit value would let the worker close an
                // arbitrary Host handle.
                close();
                if (error) *error = QStringLiteral(
                    "The IPC Host endpoint does not accept region descriptors.");
                return ReceiveStatus::Error;
            }
            qsizetype offset = 1;
            quint64 sizeBytes = 0;
            if (flags & kDescriptorFlag) {
                if (body->size() < offset + 8) {
                    close();
                    if (error) *error = QStringLiteral("The IPC descriptor header is truncated.");
                    return ReceiveStatus::Error;
                }
                sizeBytes = readLittleEndian64(*body, offset);
                offset += 8;
                if (body->size() < offset + 8) {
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
                close();
                return ReceiveStatus::Error;
            }
#endif
            if (error) error->clear();
            return ReceiveStatus::Message;
        }
        if (!frameError.isEmpty()) {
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
        const int status = readPipeSome(_impl->pipe, _impl->framer,
            DWORD(std::min<qint64>(remaining, 0x7fffffff)), error, _impl->readTimeoutHook);
        if (status == 1) continue;
        if (status == 0) {
            if (error) *error = QStringLiteral("The IPC channel receive timed out.");
            return ReceiveStatus::Timeout;
        }
        const bool peerClosed = status == -1;
        close();
        if (peerClosed) {
            if (error) *error = closedError();
            return ReceiveStatus::Closed;
        }
        return ReceiveStatus::Error;
#else
        struct pollfd descriptor{_impl->fd, POLLIN, 0};
        const int ready = ::poll(&descriptor, 1, int(std::min<qint64>(remaining, 0x7fffffff)));
        if (ready < 0) {
            if (errno == EINTR) continue;
            const auto pollError = systemError(QStringLiteral("poll"));
            close();
            if (error) *error = pollError;
            return ReceiveStatus::Error;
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
        const ssize_t received = ::recvmsg(_impl->fd, &control_message, recvFlags);
        if (received < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            const auto receiveError = systemError(QStringLiteral("recvmsg"));
            close();
            if (error) *error = receiveError;
            return ReceiveStatus::Error;
        }
        if (received == 0) {
            close();
            if (error) *error = closedError();
            return ReceiveStatus::Closed;
        }
        if (control_message.msg_flags & MSG_CTRUNC) {
            close();
            if (error) *error = QStringLiteral("The IPC descriptor control data was truncated.");
            return ReceiveStatus::Error;
        }
        for (auto* header = CMSG_FIRSTHDR(&control_message); header;
             header = CMSG_NXTHDR(&control_message, header)) {
            if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS) continue;
            if (header->cmsg_len < CMSG_LEN(0)) continue;
            const auto payloadBytes = header->cmsg_len - CMSG_LEN(0);
            const int count = int(payloadBytes / sizeof(int));
            const auto* descriptors = reinterpret_cast<const int*>(CMSG_DATA(header));
            for (int index = 0; index < count; ++index) {
                const int receivedFd = descriptors[index];
#ifndef MSG_CMSG_CLOEXEC
                const int flags = ::fcntl(receivedFd, F_GETFD);
                if (flags >= 0) ::fcntl(receivedFd, F_SETFD, flags | FD_CLOEXEC);
#endif
                _impl->pendingDescriptors.push_back(receivedFd);
            }
        }
        if (!_impl->framer.append(QByteArray(data, int(received)), error)) {
            close();
            return ReceiveStatus::Error;
        }
#endif
    }
}

bool IpcChannel::isClosed() const
{
    return _impl->closed;
}

void IpcChannel::close()
{
    if (_impl) _impl->close();
}
}
