// Native owner only. Exercise real mappings without a display, broker, or OS exhaustion.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "backend/GraphicsRegionBinding.h"

#include <cassert>
#include <cstring>
#include <type_traits>
#include <utility>

#ifndef _WIN32
#include <fcntl.h>
#endif

namespace
{
using Ipc::RegionDescriptor;
using Ipc::SharedRegion;
using Failure = SharedRegion::CreateFailure;
using Reason = Ipc::native::ContractError;

static_assert(!std::is_copy_constructible_v<RegionDescriptor>);
static_assert(std::is_nothrow_move_constructible_v<RegionDescriptor>);
#ifdef _WIN32
static_assert(Ipc::native::classifyCommitmentError(ERROR_COMMITMENT_LIMIT) == Failure::Capacity);
static_assert(Ipc::native::classifyCommitmentError(ERROR_ACCESS_DENIED) == Failure::Platform);
#elif defined(__linux__)
static_assert(Ipc::native::classifyCommitmentError(ENOSPC) == Failure::BackingStoreCapacity);
static_assert(Ipc::native::classifyCommitmentError(ENOMEM) == Failure::Capacity);
static_assert(Ipc::native::classifyCommitmentError(EINVAL) == Failure::Platform);
#endif

void assertClosed(RegionDescriptor::NativeHandle handle)
{
#ifdef _WIN32
    DWORD flags = 0;
    assert(!GetHandleInformation(handle, &flags) && GetLastError() == ERROR_INVALID_HANDLE);
#else
    assert(::fcntl(handle, F_GETFD) == -1 && errno == EBADF);
#endif
}
}

int main()
{
    constexpr std::ptrdiff_t extent = 4096;
    Ipc::native::Error error;
    Failure failure = Failure::Capacity;
    assert(!SharedRegion::createCommitted(-1, failure, &error));
    assert(failure == Failure::Platform && error.reason == Reason::UnsupportedSize && !error.code);
    assert(!SharedRegion::create(0));
    assert(!SharedRegion::open({}, extent, false, &error));
    assert(error.reason == Reason::InvalidDescriptor && !error.code);
#if defined(_WIN32) || defined(__linux__)
    auto owner = SharedRegion::createCommitted(extent, failure);
#else
    assert(!SharedRegion::createCommitted(extent, failure));
    assert(failure == Failure::Platform);
    auto owner = SharedRegion::create(extent);
#endif
    assert(owner && owner->isWritable() && owner->size() == extent);
    auto writer = owner->exportWritableDescriptor();
    assert(writer.valid() && writer.owned() && writer.sizeBytes() == extent);
    const auto writerHandle = writer.native();
    auto writable = SharedRegion::open(std::move(writer), extent, true);
    assert(!writer.valid() && writable && !writable->descriptor().valid());
    assert(!writable->readOnlyDescriptor().valid() && !writable->exportWritableDescriptor().valid());
    assertClosed(writerHandle);
    constexpr char marker[] = "retained";
    std::memcpy(writable->data(), marker, sizeof(marker));

    auto descriptor = owner->exportReadOnlyDescriptor();
    assert(descriptor.valid() && descriptor.owned());
    const auto readerHandle = descriptor.native();
    assert(!SharedRegion::openReadOnly(RegionDescriptor::borrow(readerHandle, extent), extent + 1));
    assert(!SharedRegion::open(RegionDescriptor::borrow(readerHandle, extent), extent, true, &error));
#ifdef _WIN32
    assert(error.operation && std::strcmp(error.operation, "MapViewOfFile") == 0 && error.code != 0);
#else
    assert(error.reason == Reason::DescriptorNotWritable && !error.code);
    const int flags = ::fcntl(readerHandle, F_GETFD);
    assert(flags >= 0 && (flags & FD_CLOEXEC));
    assert(!SharedRegion::openReadOnly(RegionDescriptor::borrow(owner->descriptor().native()), extent));
#endif
    auto plain = SharedRegion::open(owner->exportReadOnlyDescriptor(), extent, false);
    assert(plain && !plain->isWritable() && plain->readOnlyDescriptor().valid());
    assert(plain->mapReadOnly() && plain->exportReadOnlyDescriptor().valid());
    plain.reset();
    auto reader = SharedRegion::openReadOnly(std::move(descriptor), extent);
    assert(!descriptor.valid() && reader && !reader->isWritable() && !reader->data());
    assert(reader->readOnlyDescriptor().native() == readerHandle && reader->readOnlyDescriptor().owned());
    assert(!reader->exportWritableDescriptor().valid());
    auto retained = reader->mapReadOnly();
    owner.reset();
    writable.reset();
    reader.reset();
    assertClosed(readerHandle);
    assert(retained && std::memcmp(retained->constData(), marker, sizeof(marker)) == 0);
    auto tooSmall = retained->exportReadOnlyDescriptor();
    const auto rejectedHandle = tooSmall.native();
    assert(!SharedRegion::openReadOnly(std::move(tooSmall), extent + 1, &error));
    assert(error.reason == Reason::DescriptorTooSmall && !error.code);
    assertClosed(rejectedHandle);
}
