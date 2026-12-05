#include "ipc/SharedRegion.h"

#include <QByteArray>
#include <QString>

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
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Ipc
{
namespace
{
// There is no fixed size cap: qsizetype already bounds the size by the pointer width, and the OS
// mapping calls report what it cannot provide. POSIX additionally needs the size to fit off_t.
[[nodiscard]] bool regionSizeIsSupported(const qsizetype sizeBytes) noexcept
{
    if (sizeBytes <= 0) return false;
#ifndef Q_OS_WIN
    if (quint64(sizeBytes) > quint64((std::numeric_limits<off_t>::max)())) return false;
#endif
    return true;
}

#ifdef Q_OS_WIN
QString win32Error(const QString& operation, DWORD code)
{
    return QStringLiteral("%1 failed (%2).").arg(operation).arg(code);
}

RegionDescriptor duplicateWindowsReadOnly(HANDLE source, quint64 sizeBytes, QString* error)
{
    HANDLE duplicate = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), &duplicate,
            FILE_MAP_READ, FALSE, 0)) {
        if (error) *error = win32Error(QStringLiteral("DuplicateHandle"), GetLastError());
        return {};
    }
    return RegionDescriptor::adopt(duplicate, sizeBytes);
}
#else
QString systemError(const QString& operation)
{
    return QStringLiteral("%1 failed: %2.").arg(operation,
        QString::fromLocal8Bit(std::strerror(errno)));
}

QString regionName()
{
    static std::atomic<quint64> counter{0};
    const auto value = counter.fetch_add(1, std::memory_order_relaxed);
    return QStringLiteral("/pgs%1-%2").arg(qint64(::getpid())).arg(value);
}

bool ensureCloseOnExec(int fd, QString* error)
{
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags < 0) {
        if (error) *error = systemError(QStringLiteral("fcntl"));
        return false;
    }
    if ((flags & FD_CLOEXEC) == 0 && ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) != 0) {
        if (error) *error = systemError(QStringLiteral("fcntl"));
        return false;
    }
    return true;
}

bool validatePosixDescriptor(int fd, qsizetype sizeBytes, bool requireReadOnly,
                             bool requireWritable, QString* error)
{
    if (!ensureCloseOnExec(fd, error)) return false;
    struct stat info{};
    if (::fstat(fd, &info) != 0) {
        if (error) *error = systemError(QStringLiteral("fstat"));
        return false;
    }
    if (info.st_size < off_t(sizeBytes)) {
        if (error) *error = QStringLiteral("The shared region is smaller than its declared size.");
        return false;
    }
    const int statusFlags = ::fcntl(fd, F_GETFL);
    if (statusFlags < 0) {
        if (error) *error = systemError(QStringLiteral("fcntl"));
        return false;
    }
    const int accessMode = statusFlags & O_ACCMODE;
    if (requireReadOnly && accessMode != O_RDONLY) {
        if (error) *error = QStringLiteral("The shared region descriptor is not read-only.");
        return false;
    }
    if (requireWritable && accessMode != O_RDWR) {
        if (error) *error = QStringLiteral("The shared region descriptor is not writable.");
        return false;
    }
    if (!requireReadOnly && !requireWritable && accessMode == O_WRONLY) {
        if (error) *error = QStringLiteral("The shared region descriptor is write-only.");
        return false;
    }
    return true;
}

RegionDescriptor duplicatePosixReadOnly(int sourceFd, qsizetype sizeBytes, QString* error)
{
    if (!validatePosixDescriptor(sourceFd, sizeBytes, true, false, error)) return {};
#ifdef F_DUPFD_CLOEXEC
    const int duplicate = ::fcntl(sourceFd, F_DUPFD_CLOEXEC, 0);
    if (duplicate < 0) {
        if (error) *error = systemError(QStringLiteral("fcntl"));
        return {};
    }
#else
    const int duplicate = ::dup(sourceFd);
    if (duplicate < 0) {
        if (error) *error = systemError(QStringLiteral("dup"));
        return {};
    }
    if (!ensureCloseOnExec(duplicate, error)) {
        ::close(duplicate);
        return {};
    }
#endif
    return RegionDescriptor::adopt(duplicate, quint64(sizeBytes));
}
#endif
}

std::shared_ptr<SharedRegion> SharedRegion::create(qsizetype sizeBytes, QString* error)
{
    return createInternal(sizeBytes, nullptr, error);
}

std::shared_ptr<SharedRegion> SharedRegion::createCommitted(
    qsizetype sizeBytes, CreateFailure& failure, QString* error)
{
    failure = CreateFailure::Platform;
    return createInternal(sizeBytes, &failure, error);
}

std::shared_ptr<SharedRegion> SharedRegion::createInternal(
    qsizetype sizeBytes, CreateFailure* commitment, QString* error)
{
    if (!regionSizeIsSupported(sizeBytes)) {
        if (error) *error = QStringLiteral("The shared region size is outside the supported range.");
        return {};
    }
#if !defined(Q_OS_WIN) && !defined(Q_OS_LINUX)
    if (commitment) {
        if (error) *error = QStringLiteral("This platform has no verified shared memory provisioning primitive.");
        return {};
    }
#endif
    auto region = std::shared_ptr<SharedRegion>(new SharedRegion());
#ifdef Q_OS_WIN
    const DWORD high = DWORD(quint64(sizeBytes) >> 32);
    const DWORD low = DWORD(quint64(sizeBytes) & 0xffffffffu);
    region->_descriptor = RegionDescriptor::adopt(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr,
        PAGE_READWRITE, high, low, nullptr), quint64(sizeBytes));
    if (!region->_descriptor.valid()) {
        const auto code = GetLastError();
        if (commitment && (code == ERROR_COMMITMENT_LIMIT || code == ERROR_NOT_ENOUGH_MEMORY
                           || code == ERROR_OUTOFMEMORY)) *commitment = CreateFailure::Capacity;
        if (error) *error = win32Error(QStringLiteral("CreateFileMapping"), code);
        return {};
    }
    region->_readOnlyDescriptor = duplicateWindowsReadOnly(region->_descriptor.native(),
        quint64(sizeBytes), error);
    if (!region->_readOnlyDescriptor.valid()) return {};
    region->_data = MapViewOfFile(region->_descriptor.native(), FILE_MAP_WRITE, 0, 0, SIZE_T(sizeBytes));
    if (!region->_data) {
        const auto code = GetLastError();
        if (commitment && (code == ERROR_COMMITMENT_LIMIT || code == ERROR_NOT_ENOUGH_MEMORY
                           || code == ERROR_OUTOFMEMORY)) *commitment = CreateFailure::Capacity;
        if (error) *error = win32Error(QStringLiteral("MapViewOfFile"), code);
        return {};
    }
#else
    int descriptor = -1;
    QByteArray name;
    for (int attempt = 0; attempt < 16; ++attempt) {
        name = regionName().toUtf8();
        descriptor = ::shm_open(name.constData(), O_CREAT | O_EXCL | O_RDWR, 0600);
        if (descriptor >= 0) break;
        if (errno != EEXIST) break;
    }
    if (descriptor < 0) {
        if (error) *error = systemError(QStringLiteral("shm_open"));
        return {};
    }
    region->_descriptor = RegionDescriptor::adopt(descriptor, quint64(sizeBytes));
    if (!ensureCloseOnExec(descriptor, error)) {
        ::shm_unlink(name.constData());
        return {};
    }
    if (::ftruncate(descriptor, off_t(sizeBytes)) != 0) {
        const auto message = systemError(QStringLiteral("ftruncate"));
        ::shm_unlink(name.constData());
        if (error) *error = message;
        return {};
    }
#ifdef Q_OS_LINUX
    if (commitment) {
        int status;
        do {
            status = ::fallocate(descriptor, 0, 0, off_t(sizeBytes));
        } while (status != 0 && errno == EINTR);
        if (status != 0) {
            const auto code = errno;
            if (code == ENOSPC || code == EDQUOT) *commitment = CreateFailure::BackingStoreCapacity;
            else if (code == ENOMEM) *commitment = CreateFailure::Capacity;
            const auto message = systemError(QStringLiteral("fallocate"));
            ::shm_unlink(name.constData());
            if (error) *error = message;
            return {};
        }
    }
#endif
    // Open a separate read-only descriptor before unlinking the name so readers
    // never receive the writer's O_RDWR file description.
    const int readOnlyFd = ::shm_open(name.constData(), O_RDONLY, 0);
    if (readOnlyFd < 0) {
        const auto message = systemError(QStringLiteral("shm_open"));
        ::shm_unlink(name.constData());
        if (error) *error = message;
        return {};
    }
    region->_readOnlyDescriptor = RegionDescriptor::adopt(readOnlyFd, quint64(sizeBytes));
    ::shm_unlink(name.constData());
    if (!validatePosixDescriptor(readOnlyFd, sizeBytes, true, false, error)) return {};
    region->_data = ::mmap(nullptr, size_t(sizeBytes), PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
    if (region->_data == MAP_FAILED) {
        region->_data = nullptr;
        if (error) *error = systemError(QStringLiteral("mmap"));
        return {};
    }
#endif
    region->_size = sizeBytes;
    region->_writable = true;
    return region;
}

std::shared_ptr<SharedRegion> SharedRegion::open(RegionDescriptor descriptor, qsizetype sizeBytes,
                                                 bool writable, QString* error)
{
    return openInternal(std::move(descriptor), sizeBytes, writable, false, error);
}

std::shared_ptr<SharedRegion> SharedRegion::openReadOnly(RegionDescriptor descriptor, qsizetype sizeBytes,
                                                         QString* error)
{
    return openInternal(std::move(descriptor), sizeBytes, false, true, error);
}

std::shared_ptr<SharedRegion> SharedRegion::openInternal(RegionDescriptor descriptor, qsizetype sizeBytes,
                                                         bool writable, bool requireReadOnlyDescriptor,
                                                         QString* error)
{
    if (!descriptor.valid() || !regionSizeIsSupported(sizeBytes)) {
        if (error) *error = QStringLiteral("The shared region descriptor is invalid.");
        return {};
    }
    if (descriptor.sizeBytes() != 0 && descriptor.sizeBytes() < quint64(sizeBytes)) {
        if (error) *error = QStringLiteral("The shared region descriptor is smaller than its declared size.");
        return {};
    }
    auto region = std::shared_ptr<SharedRegion>(new SharedRegion());
    region->_descriptor = std::move(descriptor);
#ifdef Q_OS_WIN
    region->_data = MapViewOfFile(region->_descriptor.native(),
        writable ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, SIZE_T(sizeBytes));
    if (!region->_data) {
        if (error) *error = win32Error(QStringLiteral("MapViewOfFile"), GetLastError());
        return {};
    }
    // The mapping pins the section object, so after the map exists a writable opened region
    // retains no handle (reset() closes owned handles only; a borrowed descriptor is unwrapped,
    // never closed under its owner). A read-only opened region instead keeps its received
    // handle as its read-only descriptor (moved, never duplicated): exactly one handle, so
    // readOnlyDescriptor() and re-export keep working for local reader views.
    if (requireReadOnlyDescriptor) {
        region->_readOnlyDescriptor = std::move(region->_descriptor);
    } else {
        region->_descriptor.reset();
    }
#else
    if (!validatePosixDescriptor(region->_descriptor.native(), sizeBytes,
            requireReadOnlyDescriptor, writable, error)) {
        return {};
    }
    region->_data = ::mmap(nullptr, size_t(sizeBytes), writable ? PROT_READ | PROT_WRITE : PROT_READ,
        MAP_SHARED, region->_descriptor.native(), 0);
    if (region->_data == MAP_FAILED) {
        region->_data = nullptr;
        if (error) *error = systemError(QStringLiteral("mmap"));
        return {};
    }
    // The mapping pins the shared-memory object, so after the map exists a writable opened
    // region retains no file descriptor (reset() closes owned descriptors only; a borrowed
    // descriptor is unwrapped, never closed under its owner). A read-only opened region instead
    // keeps its received descriptor as its read-only descriptor (moved, never duplicated):
    // exactly one descriptor, so readOnlyDescriptor() and re-export keep working for local
    // reader views.
    if (requireReadOnlyDescriptor) {
        region->_readOnlyDescriptor = std::move(region->_descriptor);
    } else {
        region->_descriptor.reset();
    }
#endif
    region->_size = sizeBytes;
    region->_writable = writable;
    return region;
}

RegionDescriptor SharedRegion::exportReadOnlyDescriptor(QString* error) const
{
    if (!_readOnlyDescriptor.valid()) {
        if (error) *error = QStringLiteral("A read-only descriptor is unavailable for this shared region.");
        return {};
    }
#ifdef Q_OS_WIN
    return duplicateWindowsReadOnly(_readOnlyDescriptor.native(), quint64(_size), error);
#else
    return duplicatePosixReadOnly(_readOnlyDescriptor.native(), _size, error);
#endif
}

RegionDescriptor SharedRegion::exportWritableDescriptor(QString* error) const
{
    if (!_writable || !_descriptor.valid()) {
        if (error) *error = QStringLiteral("A writable descriptor is unavailable for this shared region.");
        return {};
    }
#ifdef Q_OS_WIN
    HANDLE duplicate = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), _descriptor.native(), GetCurrentProcess(), &duplicate,
            0, FALSE, DUPLICATE_SAME_ACCESS)) {
        if (error) *error = win32Error(QStringLiteral("DuplicateHandle"), GetLastError());
        return {};
    }
    return RegionDescriptor::adopt(duplicate, quint64(_size));
#else
    if (!validatePosixDescriptor(_descriptor.native(), _size, false, true, error)) return {};
#ifdef F_DUPFD_CLOEXEC
    const int duplicate = ::fcntl(_descriptor.native(), F_DUPFD_CLOEXEC, 0);
    if (duplicate < 0) {
        if (error) *error = systemError(QStringLiteral("fcntl"));
        return {};
    }
#else
    const int duplicate = ::dup(_descriptor.native());
    if (duplicate < 0) {
        if (error) *error = systemError(QStringLiteral("dup"));
        return {};
    }
    if (!ensureCloseOnExec(duplicate, error)) {
        ::close(duplicate);
        return {};
    }
#endif
    return RegionDescriptor::adopt(duplicate, quint64(_size));
#endif
}

std::shared_ptr<SharedRegion> SharedRegion::mapReadOnly(QString* error) const
{
    auto descriptor = exportReadOnlyDescriptor(error);
    if (!descriptor.valid()) return {};
    return openReadOnly(std::move(descriptor), _size, error);
}

SharedRegion::~SharedRegion()
{
#ifdef Q_OS_WIN
    if (_data) UnmapViewOfFile(_data);
#else
    if (_data) ::munmap(_data, size_t(_size));
#endif
}
}
