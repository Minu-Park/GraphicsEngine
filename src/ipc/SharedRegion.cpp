#include "ipc/SharedRegion.h"

#include <QByteArray>
#include <QString>

#include <atomic>
#include <cstring>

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
constexpr qsizetype kMaximumRegionBytes = 1024LL * 1024 * 1024;

#ifdef Q_OS_WIN
QString win32Error(const QString& operation, DWORD code)
{
    return QStringLiteral("%1 failed (%2).").arg(operation).arg(code);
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
#endif
}

std::shared_ptr<SharedRegion> SharedRegion::create(qsizetype sizeBytes, QString* error)
{
    if (sizeBytes <= 0 || sizeBytes > kMaximumRegionBytes) {
        if (error) *error = QStringLiteral("The shared region size is outside the supported range.");
        return {};
    }
    auto region = std::shared_ptr<SharedRegion>(new SharedRegion());
#ifdef Q_OS_WIN
    const DWORD high = DWORD(quint64(sizeBytes) >> 32);
    const DWORD low = DWORD(quint64(sizeBytes) & 0xffffffffu);
    region->_descriptor = RegionDescriptor::adopt(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr,
        PAGE_READWRITE, high, low, nullptr), quint64(sizeBytes));
    if (!region->_descriptor.valid()) {
        if (error) *error = win32Error(QStringLiteral("CreateFileMapping"), GetLastError());
        return {};
    }
    region->_data = MapViewOfFile(region->_descriptor.native(), FILE_MAP_WRITE, 0, 0, SIZE_T(sizeBytes));
    if (!region->_data) {
        if (error) *error = win32Error(QStringLiteral("MapViewOfFile"), GetLastError());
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
    if (::fcntl(descriptor, F_SETFD, FD_CLOEXEC) != 0) {
        const auto message = systemError(QStringLiteral("fcntl"));
        ::shm_unlink(name.constData());
        if (error) *error = message;
        return {};
    }
    if (::ftruncate(descriptor, off_t(sizeBytes)) != 0) {
        const auto message = systemError(QStringLiteral("ftruncate"));
        ::shm_unlink(name.constData());
        if (error) *error = message;
        return {};
    }
    ::shm_unlink(name.constData());
    region->_data = ::mmap(nullptr, size_t(sizeBytes), PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
    if (region->_data == MAP_FAILED) {
        region->_data = nullptr;
        if (error) *error = systemError(QStringLiteral("mmap"));
        return {};
    }
#endif
    region->_size = sizeBytes;
    return region;
}

std::shared_ptr<SharedRegion> SharedRegion::open(RegionDescriptor descriptor, qsizetype sizeBytes,
                                                 bool writable, QString* error)
{
    if (!descriptor.valid() || sizeBytes <= 0 || sizeBytes > kMaximumRegionBytes) {
        if (error) *error = QStringLiteral("The shared region descriptor is invalid.");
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
#else
    struct stat info{};
    if (::fstat(region->_descriptor.native(), &info) != 0) {
        if (error) *error = systemError(QStringLiteral("fstat"));
        return {};
    }
    if (info.st_size < off_t(sizeBytes)) {
        if (error) *error = QStringLiteral("The shared region is smaller than its declared size.");
        return {};
    }
    region->_data = ::mmap(nullptr, size_t(sizeBytes), writable ? PROT_READ | PROT_WRITE : PROT_READ,
        MAP_SHARED, region->_descriptor.native(), 0);
    if (region->_data == MAP_FAILED) {
        region->_data = nullptr;
        if (error) *error = systemError(QStringLiteral("mmap"));
        return {};
    }
#endif
    region->_size = sizeBytes;
    return region;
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
