#include "ipc/NativeSharedRegion.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <utility>

#ifdef _WIN32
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

namespace Ipc::native
{
namespace
{
void report(Error* error, const char* message) noexcept
{
    if (error) *error = {message};
}

void reportSystem(Error* error, const char* operation, unsigned long code) noexcept
{
    if (error) *error = {nullptr, operation, code};
}

// There is no fixed size cap: std::ptrdiff_t already bounds the size by the pointer width, and the OS
// mapping calls report what it cannot provide. POSIX additionally needs the size to fit off_t.
[[nodiscard]] bool regionSizeIsSupported(const std::ptrdiff_t sizeBytes) noexcept
{
    if (sizeBytes <= 0) return false;
#ifndef _WIN32
    if (std::uint64_t(sizeBytes) > std::uint64_t((std::numeric_limits<off_t>::max)())) return false;
#endif
    return true;
}

#ifdef _WIN32
void reportWindowsCreationError(CreateFailure* commitment, Error* error,
                                const char* operation, DWORD code) noexcept
{
    if (commitment) *commitment = classifyCommitmentError(code);
    reportSystem(error, operation, code);
}
#else
bool ensureCloseOnExec(int fd, Error* error)
{
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags < 0) {
        reportSystem(error, "fcntl", errno);
        return false;
    }
    if ((flags & FD_CLOEXEC) == 0 && ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) != 0) {
        reportSystem(error, "fcntl", errno);
        return false;
    }
    return true;
}

bool validatePosixDescriptor(int fd, std::ptrdiff_t sizeBytes, bool requireReadOnly,
                             bool requireWritable, Error* error)
{
    if (!ensureCloseOnExec(fd, error)) return false;
    struct stat info{};
    if (::fstat(fd, &info) != 0) {
        reportSystem(error, "fstat", errno);
        return false;
    }
    if (info.st_size < off_t(sizeBytes)) {
        report(error, "The shared region is smaller than its declared size.");
        return false;
    }
    const int statusFlags = ::fcntl(fd, F_GETFL);
    if (statusFlags < 0) {
        reportSystem(error, "fcntl", errno);
        return false;
    }
    const int accessMode = statusFlags & O_ACCMODE;
    if (requireReadOnly && accessMode != O_RDONLY) {
        report(error, "The shared region descriptor is not read-only.");
        return false;
    }
    if (requireWritable && accessMode != O_RDWR) {
        report(error, "The shared region descriptor is not writable.");
        return false;
    }
    if (!requireReadOnly && !requireWritable && accessMode == O_WRONLY) {
        report(error, "The shared region descriptor is write-only.");
        return false;
    }
    return true;
}

RegionDescriptor duplicatePosix(int sourceFd, std::ptrdiff_t sizeBytes, bool writable, Error* error)
{
    if (!validatePosixDescriptor(sourceFd, sizeBytes, !writable, writable, error)) return {};
#ifdef F_DUPFD_CLOEXEC
    const int duplicate = ::fcntl(sourceFd, F_DUPFD_CLOEXEC, 0);
    if (duplicate < 0) {
        reportSystem(error, "fcntl", errno);
        return {};
    }
#else
    const int duplicate = ::dup(sourceFd);
    if (duplicate < 0) {
        reportSystem(error, "dup", errno);
        return {};
    }
    if (!ensureCloseOnExec(duplicate, error)) {
        ::close(duplicate);
        return {};
    }
#endif
    return RegionDescriptor::adopt(duplicate, std::uint64_t(sizeBytes));
}
#endif
}

bool validateCreate(std::ptrdiff_t sizeBytes, bool committed, Error* error)
{
    if (!regionSizeIsSupported(sizeBytes)) {
        report(error, "The shared region size is outside the supported range.");
        return false;
    }
#if !defined(_WIN32) && !defined(__linux__)
    if (committed) {
        report(error, "This platform has no verified shared memory provisioning primitive.");
        return false;
    }
#else
    (void)committed;
#endif
    return true;
}

bool validateOpen(const RegionDescriptor& descriptor, std::ptrdiff_t sizeBytes, Error* error)
{
    if (!descriptor.valid() || !regionSizeIsSupported(sizeBytes)) {
        report(error, "The shared region descriptor is invalid.");
        return false;
    }
    if (descriptor.sizeBytes() != 0 && descriptor.sizeBytes() < std::uint64_t(sizeBytes)) {
        report(error, "The shared region descriptor is smaller than its declared size.");
        return false;
    }
    return true;
}

void* create(std::ptrdiff_t sizeBytes, CreateFailure* commitment,
             RegionDescriptor& writer, RegionDescriptor& reader, Error* error)
{
#ifdef _WIN32
    const DWORD high = DWORD(std::uint64_t(sizeBytes) >> 32);
    const DWORD low = DWORD(std::uint64_t(sizeBytes) & 0xffffffffu);
    HANDLE handle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, high, low, nullptr);
    if (!handle) {
        reportWindowsCreationError(commitment, error, "CreateFileMapping", GetLastError());
        return nullptr;
    }
    writer = RegionDescriptor::adopt(handle, std::uint64_t(sizeBytes));
    reader = duplicate(writer, sizeBytes, false, error);
    if (!reader.valid()) return nullptr;
    void* data = MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, SIZE_T(sizeBytes));
    if (!data) reportWindowsCreationError(commitment, error, "MapViewOfFile", GetLastError());
    return data;
#else
    int descriptor = -1;
    char name[48];
    static std::atomic<unsigned long long> counter{0};
    for (int attempt = 0; attempt < 16; ++attempt) {
        const auto value = counter.fetch_add(1, std::memory_order_relaxed);
        std::snprintf(name, sizeof(name), "/pgs%lld-%llu", static_cast<long long>(::getpid()), value);
        descriptor = ::shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
        if (descriptor >= 0) break;
        if (errno != EEXIST) break;
    }
    if (descriptor < 0) {
        reportSystem(error, "shm_open", errno);
        return {};
    }
    writer = RegionDescriptor::adopt(descriptor, std::uint64_t(sizeBytes));
    if (!ensureCloseOnExec(descriptor, error)) {
        ::shm_unlink(name);
        return {};
    }
    if (::ftruncate(descriptor, off_t(sizeBytes)) != 0) {
        reportSystem(error, "ftruncate", errno);
        ::shm_unlink(name);
        return {};
    }
#ifdef __linux__
    if (commitment) {
        int status;
        do {
            status = ::fallocate(descriptor, 0, 0, off_t(sizeBytes));
        } while (status != 0 && errno == EINTR);
        if (status != 0) {
            const auto code = errno;
            *commitment = classifyCommitmentError(code);
            reportSystem(error, "fallocate", code);
            ::shm_unlink(name);
            return {};
        }
    }
#endif
    // Open a separate read-only descriptor before unlinking the name so readers
    // never receive the writer's O_RDWR file description.
    const int readOnlyFd = ::shm_open(name, O_RDONLY, 0);
    if (readOnlyFd < 0) {
        reportSystem(error, "shm_open", errno);
        ::shm_unlink(name);
        return {};
    }
    reader = RegionDescriptor::adopt(readOnlyFd, std::uint64_t(sizeBytes));
    ::shm_unlink(name);
    if (!validatePosixDescriptor(readOnlyFd, sizeBytes, true, false, error)) return {};
    void* data = ::mmap(nullptr, std::size_t(sizeBytes), PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
    if (data == MAP_FAILED) {
        reportSystem(error, "mmap", errno);
        return nullptr;
    }
    return data;
#endif
}

void* open(RegionDescriptor descriptor, std::ptrdiff_t sizeBytes, bool writable,
           bool requireReadOnly, RegionDescriptor& reader, Error* error)
{
#ifdef _WIN32
    void* data = MapViewOfFile(descriptor.native(), writable ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, SIZE_T(sizeBytes));
    if (!data) {
        reportSystem(error, "MapViewOfFile", GetLastError());
        return nullptr;
    }
#else
    if (!validatePosixDescriptor(descriptor.native(), sizeBytes, requireReadOnly, writable, error)) return nullptr;
    void* data = ::mmap(nullptr, std::size_t(sizeBytes), writable ? PROT_READ | PROT_WRITE : PROT_READ,
                        MAP_SHARED, descriptor.native(), 0);
    if (data == MAP_FAILED) {
        reportSystem(error, "mmap", errno);
        return nullptr;
    }
#endif
    // The view itself pins the backing. Only a restricted reader keeps its
    // incoming descriptor, by move; the parameter closes owned writer handles.
    if (requireReadOnly) reader = std::move(descriptor);
    return data;
}

RegionDescriptor duplicate(const RegionDescriptor& source, std::ptrdiff_t sizeBytes, bool writable, Error* error)
{
    if (!source.valid()) {
        report(error, writable ? "A writable descriptor is unavailable for this shared region."
                               : "A read-only descriptor is unavailable for this shared region.");
        return {};
    }
#ifdef _WIN32
    HANDLE handle = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), source.native(), GetCurrentProcess(), &handle,
                         writable ? 0 : FILE_MAP_READ, FALSE, writable ? DUPLICATE_SAME_ACCESS : 0)) {
        reportSystem(error, "DuplicateHandle", GetLastError());
        return {};
    }
    return RegionDescriptor::adopt(handle, std::uint64_t(sizeBytes));
#else
    return duplicatePosix(source.native(), sizeBytes, writable, error);
#endif
}

void unmap(void* data, std::ptrdiff_t sizeBytes) noexcept
{
    if (!data) return;
#ifdef _WIN32
    (void)sizeBytes;
    UnmapViewOfFile(data);
#else
    ::munmap(data, std::size_t(sizeBytes));
#endif
}
} // namespace Ipc::native

#ifdef GRAPHICSENGINE_NATIVE_BACKING
namespace Ipc
{
std::shared_ptr<NativeSharedRegion> NativeSharedRegion::create(std::ptrdiff_t sizeBytes, native::Error* error)
{
    return createInternal(sizeBytes, nullptr, error);
}

std::shared_ptr<NativeSharedRegion> NativeSharedRegion::createCommitted(
    std::ptrdiff_t sizeBytes, CreateFailure& failure, native::Error* error)
{
    failure = CreateFailure::Platform;
    return createInternal(sizeBytes, &failure, error);
}

std::shared_ptr<NativeSharedRegion> NativeSharedRegion::createInternal(
    std::ptrdiff_t sizeBytes, CreateFailure* commitment, native::Error* error)
{
    if (!native::validateCreate(sizeBytes, commitment != nullptr, error)) return {};
    auto region = std::shared_ptr<NativeSharedRegion>(new NativeSharedRegion());
    region->_data = native::create(sizeBytes, commitment, region->_descriptor, region->_readOnlyDescriptor, error);
    if (!region->_data) return {};
    region->_size = sizeBytes;
    region->_writable = true;
    return region;
}

std::shared_ptr<NativeSharedRegion> NativeSharedRegion::open(
    RegionDescriptor descriptor, std::ptrdiff_t sizeBytes, bool writable, native::Error* error)
{
    return openInternal(std::move(descriptor), sizeBytes, writable, false, error);
}

std::shared_ptr<NativeSharedRegion> NativeSharedRegion::openReadOnly(
    RegionDescriptor descriptor, std::ptrdiff_t sizeBytes, native::Error* error)
{
    return openInternal(std::move(descriptor), sizeBytes, false, true, error);
}

std::shared_ptr<NativeSharedRegion> NativeSharedRegion::openInternal(
    RegionDescriptor descriptor, std::ptrdiff_t sizeBytes, bool writable, bool readOnly, native::Error* error)
{
    if (!native::validateOpen(descriptor, sizeBytes, error)) return {};
    auto region = std::shared_ptr<NativeSharedRegion>(new NativeSharedRegion());
    region->_data = native::open(std::move(descriptor), sizeBytes, writable, readOnly, region->_readOnlyDescriptor, error);
    if (!region->_data) return {};
    region->_size = sizeBytes;
    region->_writable = writable;
    return region;
}

RegionDescriptor NativeSharedRegion::exportWritableDescriptor(native::Error* error) const
{
    return native::duplicate(_descriptor, _size, true, error);
}

RegionDescriptor NativeSharedRegion::exportReadOnlyDescriptor(native::Error* error) const
{
    return native::duplicate(_readOnlyDescriptor, _size, false, error);
}

std::shared_ptr<NativeSharedRegion> NativeSharedRegion::mapReadOnly(native::Error* error) const
{
    auto descriptor = exportReadOnlyDescriptor(error);
    if (!descriptor.valid()) return {};
    return openReadOnly(std::move(descriptor), _size, error);
}

NativeSharedRegion::~NativeSharedRegion()
{
    native::unmap(_data, _size);
}
}
#endif
