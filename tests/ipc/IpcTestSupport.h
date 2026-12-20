#pragma once

#include "ipc/NativeIpcChannel.h"
#include "ipc/RegionDescriptor.h"
#include "ipc/NativeMessageFramer.h"

#include <QByteArray>
#include <QDeadlineTimer>
#include <QDebug>
#include <QDir>
#include <QProcess>

#include <algorithm>
#include <cstring>
#include <functional>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef Q_OS_MACOS
#include <libproc.h>
#endif
#endif

namespace IpcTestSupport
{
inline std::string_view bytes(const QByteArray& payload)
{
    return {payload.constData(), static_cast<std::size_t>(payload.size())};
}

inline QByteArray qtBytes(std::string_view payload)
{
    return QByteArray(payload.data(), static_cast<qsizetype>(payload.size()));
}

inline QByteArray encodeForQt(std::string_view payload)
{
    return qtBytes(Ipc::native::encodeMessageFrame(payload));
}

inline constexpr int cleanupTimeoutMs = 30000;

/** @brief Configures QProcess child inheritance using IpcChannel::childProcessSetup. */
inline bool configureChildProcess(Ipc::native::IpcChannel& channel, QProcess& process, std::string* error)
{
#ifndef Q_OS_WIN
    if (process.state() != QProcess::NotRunning) {
        if (error) *error = QStringLiteral("Child inheritance must be configured before start.").toStdString();
        return false;
    }
#endif
    std::function<void()> setup;
    if (!channel.childProcessSetup(&setup, error)) return false;
#ifndef Q_OS_WIN
    if (setup) process.setChildProcessModifier(std::move(setup));
#else
    Q_UNUSED(process);
#endif
    return true;
}

/** @brief Observes process exit in bounded turns. */
inline bool waitForProcessExit(QProcess& process, int timeoutMs)
{
    QDeadlineTimer deadline(timeoutMs);
    process.waitForFinished(0);
    while (process.state() != QProcess::NotRunning && !deadline.hasExpired())
        process.waitForFinished(int(std::min<qint64>(20, deadline.remainingTime())));
    return process.state() == QProcess::NotRunning;
}

/** @brief Kills a lingering test child process and waits within a bounded limit. */
inline bool killAndWait(QProcess& process)
{
    if (process.state() == QProcess::NotRunning) return true;
    process.kill();
    if (waitForProcessExit(process, cleanupTimeoutMs)) return true;
    qWarning() << "IPC test child did not exit within the 30-second cleanup limit; pid="
               << process.processId();
    return false;
}

/** @brief Number of open OS handles/fds, used as a leak probe on both endpoints. */
inline quint64 openHandleCount()
{
#ifdef Q_OS_WIN
    DWORD count = 0;
    return GetProcessHandleCount(GetCurrentProcess(), &count) ? quint64(count) : 0;
#elif defined(Q_OS_MACOS)
    // /dev/fd omits sockets and pipes, so count every descriptor type through
    // PROC_PIDLISTFDS; the probes must see the channel's socket as well.
    const int bytes = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, nullptr, 0);
    if (bytes <= 0) return 0;
    QByteArray buffer(bytes, 0);
    const int filled = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, buffer.data(), bytes);
    return filled > 0 ? quint64(filled / PROC_PIDLISTFD_SIZE) : 0;
#else
    return quint64(QDir(QStringLiteral("/proc/self/fd"))
        .entryList(QDir::NoDotAndDotDot | QDir::AllEntries).size());
#endif
}

/** @brief Number of open OS handles/fds of another process; zero when it cannot be observed. */
inline quint64 openHandleCountForProcess(quint64 processId)
{
#ifdef Q_OS_WIN
    if (processId == 0 || processId > MAXDWORD) return 0;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(processId));
    if (!process) return 0;
    DWORD count = 0;
    const bool read = GetProcessHandleCount(process, &count) != FALSE;
    CloseHandle(process);
    return read ? quint64(count) : 0;
#elif defined(Q_OS_MACOS)
    if (processId == 0) return 0;
    const int bytes = proc_pidinfo(int(processId), PROC_PIDLISTFDS, 0, nullptr, 0);
    if (bytes <= 0) return 0;
    QByteArray buffer(bytes, 0);
    const int filled = proc_pidinfo(int(processId), PROC_PIDLISTFDS, 0, buffer.data(), bytes);
    return filled > 0 ? quint64(filled / PROC_PIDLISTFD_SIZE) : 0;
#else
    if (processId == 0) return 0;
    return quint64(QDir(QStringLiteral("/proc/%1/fd").arg(processId))
        .entryList(QDir::NoDotAndDotDot | QDir::AllEntries).size());
#endif
}

inline void closeNative(Ipc::RegionDescriptor::NativeHandle handle)
{
#ifdef Q_OS_WIN
    if (handle) CloseHandle(handle);
#else
    if (handle >= 0) ::close(handle);
#endif
}

/**
 * @brief Creates one writable shared region and fills it with `contents`.
 * @details The Windows region is unnamed; the POSIX name is unlinked before the
 *  descriptor is returned, so only descriptor holders can reach the bytes.
 */
inline Ipc::RegionDescriptor createRegion(const QByteArray& contents, quint64 sizeBytes)
{
    if (sizeBytes < quint64(contents.size())) return {};
#ifdef Q_OS_WIN
    HANDLE handle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, DWORD(sizeBytes), nullptr);
    if (!handle) return {};
    void* view = MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, SIZE_T(sizeBytes));
    if (!view) {
        CloseHandle(handle);
        return {};
    }
    std::memcpy(view, contents.constData(), size_t(contents.size()));
    UnmapViewOfFile(view);
    return Ipc::RegionDescriptor::adopt(handle, sizeBytes);
#else
    // Darwin rejects POSIX shm names of PSHMNAMLEN (31) bytes or more and only
    // accepts ftruncate on the first open of a fresh object. A short per-process
    // name, unlinked before creation, keeps both rules satisfied; the pid keeps
    // concurrent test processes from reusing a name.
    for (int attempt = 0; attempt < 8; ++attempt) {
        const auto name = QByteArrayLiteral("/pg-")
            + QByteArray::number(qint64(::getpid())) + '-'
            + QByteArray::number(attempt);
        ::shm_unlink(name.constData());
        const int fd = ::shm_open(name.constData(), O_CREAT | O_EXCL | O_RDWR, 0600);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            return {};
        }
        if (::ftruncate(fd, off_t(sizeBytes)) != 0) {
            ::close(fd);
            ::shm_unlink(name.constData());
            return {};
        }
        void* view = ::mmap(nullptr, size_t(sizeBytes), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (view == MAP_FAILED) {
            ::close(fd);
            ::shm_unlink(name.constData());
            return {};
        }
        // Remove the name before the descriptor is handed out, so only
        // descriptor holders can reach the bytes.
        ::shm_unlink(name.constData());
        std::memcpy(view, contents.constData(), size_t(contents.size()));
        ::munmap(view, size_t(sizeBytes));
        return Ipc::RegionDescriptor::adopt(fd, sizeBytes);
    }
    return {};
#endif
}

/** @brief Maps a received descriptor read-only for pattern verification. */
inline void* mapRegion(const Ipc::RegionDescriptor& region)
{
    if (!region.valid() || region.sizeBytes() == 0) return nullptr;
#ifdef Q_OS_WIN
    return MapViewOfFile(region.native(), FILE_MAP_READ, 0, 0, SIZE_T(region.sizeBytes()));
#else
    void* view = ::mmap(nullptr, size_t(region.sizeBytes()), PROT_READ, MAP_SHARED, region.native(), 0);
    return view == MAP_FAILED ? nullptr : view;
#endif
}

inline void unmapRegion(void* view, quint64 sizeBytes)
{
    if (!view) return;
#ifdef Q_OS_WIN
    Q_UNUSED(sizeBytes);
    UnmapViewOfFile(view);
#else
    ::munmap(view, size_t(sizeBytes));
#endif
}
}
