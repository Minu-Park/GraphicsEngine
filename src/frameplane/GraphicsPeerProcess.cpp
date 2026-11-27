#include "frameplane/GraphicsPeerProcess.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(Q_OS_LINUX)
#include <sys/syscall.h>
#elif defined(Q_OS_MACOS)
#include <sys/event.h>
#include <sys/types.h>
#endif
#endif

namespace GraphicsFramePlane {

namespace {

#ifdef Q_OS_WIN
QString winErrorText(const QString& op, DWORD code)
{
    return QStringLiteral("%1 failed (%2).").arg(op).arg(code);
}
#else
#if defined(Q_OS_LINUX)
// P_PIDFD (Linux 5.4); older libc headers do not define it.
constexpr int kWaitIdPidfd = 3;
#endif

QString posixErrorText(const QString& op, int err)
{
    return QStringLiteral("%1 failed: %2.").arg(op, QString::fromLocal8Bit(std::strerror(err)));
}

bool setNonBlockCloexec(int fd, QString* error)
{
    const int fdFlags = ::fcntl(fd, F_GETFD);
    if (fdFlags < 0 || ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC) != 0) {
        if (error) *error = posixErrorText(QStringLiteral("fcntl(F_SETFD)"), errno);
        return false;
    }
    const int stFlags = ::fcntl(fd, F_GETFL);
    if (stFlags < 0 || ::fcntl(fd, F_SETFL, stFlags | O_NONBLOCK) != 0) {
        if (error) *error = posixErrorText(QStringLiteral("fcntl(F_SETFL)"), errno);
        return false;
    }
    return true;
}
#endif

} // namespace

struct GraphicsPeerProcess::Impl
{
    std::atomic<bool> cancelled{false};
#ifdef Q_OS_WIN
    HANDLE processHandle = nullptr;
    HANDLE cancelEvent = nullptr;
#else
    int waitFd = -1; // pidfd on Linux, kqueue fd on macOS
    int cancelPipe[2] = {-1, -1};
#endif

    ~Impl()
    {
#ifdef Q_OS_WIN
        if (processHandle) {
            CloseHandle(processHandle);
            processHandle = nullptr;
        }
        if (cancelEvent) {
            CloseHandle(cancelEvent);
            cancelEvent = nullptr;
        }
#else
        if (waitFd >= 0) {
            ::close(waitFd);
            waitFd = -1;
        }
        if (cancelPipe[0] >= 0) {
            ::close(cancelPipe[0]);
            cancelPipe[0] = -1;
        }
        if (cancelPipe[1] >= 0) {
            ::close(cancelPipe[1]);
            cancelPipe[1] = -1;
        }
#endif
    }
};

GraphicsPeerProcess::GraphicsPeerProcess(
    const std::uint64_t osProcessId,
    std::unique_ptr<Impl> impl) noexcept
    : m_osProcessId(osProcessId)
    , m_impl(std::move(impl))
{
}

GraphicsPeerProcess::~GraphicsPeerProcess() = default;

GraphicsResult<std::unique_ptr<GraphicsPeerProcess>> GraphicsPeerProcess::pin(
    const std::uint64_t osProcessId,
    QString* error)
{
    if (osProcessId == 0U) {
        if (error) *error = QStringLiteral("Peer OS process id cannot be zero.");
        return GraphicsFrameError::InvalidInput;
    }
    auto impl = std::make_unique<Impl>();

#ifdef Q_OS_WIN
    if (osProcessId > static_cast<std::uint64_t>((std::numeric_limits<DWORD>::max)())) {
        if (error) *error = QStringLiteral("Peer OS process id is out of Windows DWORD range.");
        return GraphicsFrameError::InvalidInput;
    }
    impl->cancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!impl->cancelEvent) {
        if (error) *error = winErrorText(QStringLiteral("CreateEvent"), GetLastError());
        return GraphicsFrameError::Allocation;
    }
    impl->processHandle = OpenProcess(
        SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
        FALSE,
        static_cast<DWORD>(osProcessId));
    if (!impl->processHandle) {
        const DWORD code = GetLastError();
        if (error) *error = winErrorText(QStringLiteral("OpenProcess"), code);
        return code == ERROR_INVALID_PARAMETER ? GraphicsFrameError::Disconnected : GraphicsFrameError::InvalidInput;
    }
#elif defined(Q_OS_LINUX)
    if (osProcessId > static_cast<std::uint64_t>((std::numeric_limits<pid_t>::max)())) {
        if (error) *error = QStringLiteral("Peer OS process id is out of pid_t range.");
        return GraphicsFrameError::InvalidInput;
    }
    if (::pipe(impl->cancelPipe) != 0) {
        if (error) *error = posixErrorText(QStringLiteral("pipe"), errno);
        return GraphicsFrameError::Allocation;
    }
    if (!setNonBlockCloexec(impl->cancelPipe[0], error) || !setNonBlockCloexec(impl->cancelPipe[1], error)) {
        return GraphicsFrameError::Allocation;
    }
    const long pidfd = ::syscall(SYS_pidfd_open, static_cast<pid_t>(osProcessId), 0U);
    if (pidfd < 0) {
        const int err = errno;
        if (error) *error = posixErrorText(QStringLiteral("pidfd_open"), err);
        return err == ESRCH ? GraphicsFrameError::Disconnected : GraphicsFrameError::InvalidInput;
    }
    impl->waitFd = static_cast<int>(pidfd);
#elif defined(Q_OS_MACOS)
    if (osProcessId > static_cast<std::uint64_t>((std::numeric_limits<pid_t>::max)())) {
        if (error) *error = QStringLiteral("Peer OS process id is out of pid_t range.");
        return GraphicsFrameError::InvalidInput;
    }
    if (::pipe(impl->cancelPipe) != 0) {
        if (error) *error = posixErrorText(QStringLiteral("pipe"), errno);
        return GraphicsFrameError::Allocation;
    }
    if (!setNonBlockCloexec(impl->cancelPipe[0], error) || !setNonBlockCloexec(impl->cancelPipe[1], error)) {
        return GraphicsFrameError::Allocation;
    }
    impl->waitFd = ::kqueue();
    if (impl->waitFd < 0) {
        if (error) *error = posixErrorText(QStringLiteral("kqueue"), errno);
        return GraphicsFrameError::Allocation;
    }
    const int kqFlags = ::fcntl(impl->waitFd, F_GETFD);
    if (kqFlags < 0 || ::fcntl(impl->waitFd, F_SETFD, kqFlags | FD_CLOEXEC) != 0) {
        if (error) *error = posixErrorText(QStringLiteral("fcntl(kqueue)"), errno);
        return GraphicsFrameError::Allocation;
    }
    struct kevent kev{};
#ifdef NOTE_EXITSTATUS
    const unsigned int fflags = NOTE_EXIT | NOTE_EXITSTATUS;
#else
    const unsigned int fflags = NOTE_EXIT;
#endif
    EV_SET(&kev, static_cast<uintptr_t>(osProcessId), EVFILT_PROC, EV_ADD | EV_ENABLE | EV_ONESHOT, fflags, 0, nullptr);
    while (::kevent(impl->waitFd, &kev, 1, nullptr, 0, nullptr) != 0) {
        if (errno == EINTR) continue;
        const int err = errno;
        if (error) *error = posixErrorText(QStringLiteral("kevent(EVFILT_PROC)"), err);
        return err == ESRCH ? GraphicsFrameError::Disconnected : GraphicsFrameError::InvalidInput;
    }
    // cancelWait() writes the cancel pipe, which wakes a blocked kevent in waitForExit().
    struct kevent cancelKev{};
    EV_SET(&cancelKev, static_cast<uintptr_t>(impl->cancelPipe[0]), EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, nullptr);
    while (::kevent(impl->waitFd, &cancelKev, 1, nullptr, 0, nullptr) != 0) {
        if (errno == EINTR) continue;
        if (error) *error = posixErrorText(QStringLiteral("kevent(EVFILT_READ)"), errno);
        return GraphicsFrameError::Allocation;
    }
#else
    if (error) *error = QStringLiteral("Process pinning is unsupported on this platform.");
    return GraphicsFrameError::InvalidInput;
#endif

    if (error) error->clear();
    return std::unique_ptr<GraphicsPeerProcess>(new GraphicsPeerProcess(osProcessId, std::move(impl)));
}

bool GraphicsPeerProcess::pollExitLocked() const
{
    if (m_status.exited) return true;
#ifdef Q_OS_WIN
    if (!m_impl || !m_impl->processHandle) return false;
    if (WaitForSingleObject(m_impl->processHandle, 0) != WAIT_OBJECT_0) {
        return false;
    }
    m_status.exited = true;
    DWORD code = 0;
    if (GetExitCodeProcess(m_impl->processHandle, &code)) {
        m_status.exitCode = static_cast<std::int64_t>(code);
    }
    return true;
#elif defined(Q_OS_LINUX)
    if (!m_impl || m_impl->waitFd < 0) return false;
    struct pollfd pfd{m_impl->waitFd, POLLIN, 0};
    int ready = 0;
    do {
        ready = ::poll(&pfd, 1, 0);
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0 || (pfd.revents & (POLLIN | POLLERR | POLLHUP)) == 0) {
        return false;
    }
    m_status.exited = true;
    // Not a child of this process (or already reaped): waitid fails and the exit code stays unknown.
    siginfo_t info{};
    if (::waitid(static_cast<idtype_t>(kWaitIdPidfd), static_cast<id_t>(m_impl->waitFd), &info,
                 WEXITED | WNOHANG | WNOWAIT) == 0
        && info.si_pid != 0) {
        if (info.si_code == CLD_EXITED) {
            m_status.terminated = false;
            m_status.exitCode = static_cast<std::int64_t>(info.si_status);
        } else {
            m_status.terminated = true;
            m_status.exitCode = static_cast<std::int64_t>(info.si_status);
        }
    }
    return true;
#elif defined(Q_OS_MACOS)
    if (!m_impl || m_impl->waitFd < 0) return false;
    struct kevent events[2]{};
    struct timespec zeroTimeout{0, 0};
    int ready = 0;
    do {
        ready = ::kevent(m_impl->waitFd, nullptr, 0, events, 2, &zeroTimeout);
    } while (ready < 0 && errno == EINTR);
    for (int index = 0; index < ready; ++index) {
        if (applyExitEventLocked(events[index])) return true;
    }
    return false;
#else
    return false;
#endif
}

#ifdef Q_OS_MACOS
bool GraphicsPeerProcess::applyExitEventLocked(const struct kevent& ev) const
{
    if (ev.filter != EVFILT_PROC || (ev.fflags & NOTE_EXIT) == 0U) return false;
    m_status.exited = true;
#ifdef NOTE_EXITSTATUS
    const int waitStatus = static_cast<int>(ev.data);
    if (WIFEXITED(waitStatus)) {
        m_status.terminated = false;
        m_status.exitCode = static_cast<std::int64_t>(WEXITSTATUS(waitStatus));
    } else if (WIFSIGNALED(waitStatus)) {
        m_status.terminated = true;
        m_status.exitCode = static_cast<std::int64_t>(WTERMSIG(waitStatus));
    }
#endif
    return true;
}
#endif

bool GraphicsPeerProcess::hasExited() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return pollExitLocked();
}

std::optional<GraphicsPeerExitStatus> GraphicsPeerProcess::exitStatus() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    if (!pollExitLocked()) return std::nullopt;
    return m_status;
}

bool GraphicsPeerProcess::waitForExit(const int timeoutMs)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if (pollExitLocked()) return true;
    }
    if (!m_impl || m_impl->cancelled.load(std::memory_order_acquire)) return false;

#ifdef Q_OS_WIN
    HANDLE handles[2] = {m_impl->processHandle, m_impl->cancelEvent};
    const DWORD waitTimeout = timeoutMs < 0 ? INFINITE : static_cast<DWORD>(timeoutMs);
    const DWORD wait = WaitForMultipleObjects(2, handles, FALSE, waitTimeout);
    if (wait == WAIT_OBJECT_0) {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        return pollExitLocked();
    }
    return false;
#elif defined(Q_OS_MACOS)
    struct kevent events[2]{};
    struct timespec timeout{};
    const struct timespec* timeoutPtr = nullptr;
    if (timeoutMs >= 0) {
        timeout.tv_sec = timeoutMs / 1000;
        timeout.tv_nsec = static_cast<long>(timeoutMs % 1000) * 1000000L;
        timeoutPtr = &timeout;
    }
    int ready = 0;
    do {
        ready = ::kevent(m_impl->waitFd, nullptr, 0, events, 2, timeoutPtr);
    } while (ready < 0 && errno == EINTR && !m_impl->cancelled.load(std::memory_order_acquire));
    std::lock_guard<std::mutex> lock(m_stateMutex);
    for (int index = 0; index < ready; ++index) {
        if (applyExitEventLocked(events[index])) return true;
    }
    return m_status.exited; // a cancelled wait still reports an exit that was already observed
#else
    struct pollfd pfds[2] = {
        {m_impl->waitFd, POLLIN, 0},
        {m_impl->cancelPipe[0], POLLIN, 0}
    };
    int ready = 0;
    do {
        ready = ::poll(pfds, 2, timeoutMs);
    } while (ready < 0 && errno == EINTR && !m_impl->cancelled.load(std::memory_order_acquire));
    if (ready <= 0 || m_impl->cancelled.load(std::memory_order_acquire) || pfds[1].revents != 0) {
        return false;
    }
    if ((pfds[0].revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        return pollExitLocked();
    }
    return false;
#endif
}

void GraphicsPeerProcess::cancelWait() noexcept
{
    if (!m_impl) return;
    if (m_impl->cancelled.exchange(true, std::memory_order_acq_rel)) return;
#ifdef Q_OS_WIN
    if (m_impl->cancelEvent) SetEvent(m_impl->cancelEvent);
#else
    if (m_impl->cancelPipe[1] >= 0) {
        const char byte = 1;
        const ssize_t ignored = ::write(m_impl->cancelPipe[1], &byte, 1);
        (void)ignored;
    }
#endif
}

std::optional<GraphicsDeadEpochProof> GraphicsPeerProcess::buildDeadEpochProof() const
{
    const auto status = exitStatus();
    if (!status || !status->exited || m_osProcessId == 0U) {
        return std::nullopt;
    }
    GraphicsDeadEpochProof proof;
    proof.reason = status->terminated
        ? GraphicsEpochDeathReason::ProcessTerminated
        : GraphicsEpochDeathReason::ProcessExited;
    proof.osProcessId = m_osProcessId;
    proof.exitCode = status->exitCode.value_or(-1);
    proof.verified = true;
    return proof;
}

} // namespace GraphicsFramePlane
