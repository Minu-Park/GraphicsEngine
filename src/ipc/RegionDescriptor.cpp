#include "ipc/RegionDescriptor.h"

#ifndef _WIN32
#include <unistd.h>
#endif

namespace Ipc
{
RegionDescriptor::RegionDescriptor(NativeHandle handle, ByteCount sizeBytes, bool owned)
    : _handle(handle)
    , _sizeBytes(sizeBytes)
    , _owned(owned)
{
}

RegionDescriptor::~RegionDescriptor()
{
    reset();
}

RegionDescriptor::RegionDescriptor(RegionDescriptor&& other) noexcept
    : _handle(other._handle)
    , _sizeBytes(other._sizeBytes)
    , _owned(other._owned)
{
    other._handle = invalidHandle;
    other._sizeBytes = 0;
    other._owned = false;
}

RegionDescriptor& RegionDescriptor::operator=(RegionDescriptor&& other) noexcept
{
    if (this != &other) {
        reset();
        _handle = other._handle;
        _sizeBytes = other._sizeBytes;
        _owned = other._owned;
        other._handle = invalidHandle;
        other._sizeBytes = 0;
        other._owned = false;
    }
    return *this;
}

RegionDescriptor RegionDescriptor::adopt(NativeHandle handle, ByteCount sizeBytes)
{
    return RegionDescriptor(handle, sizeBytes, true);
}

RegionDescriptor RegionDescriptor::borrow(NativeHandle handle, ByteCount sizeBytes)
{
    return RegionDescriptor(handle, sizeBytes, false);
}

void RegionDescriptor::reset()
{
    if (_owned && _handle != invalidHandle) {
#ifdef _WIN32
        CloseHandle(_handle);
#else
        ::close(_handle);
#endif
    }
    _handle = invalidHandle;
    _sizeBytes = 0;
    _owned = false;
}

RegionDescriptor::NativeHandle RegionDescriptor::release()
{
    const auto handle = _handle;
    _handle = invalidHandle;
    _sizeBytes = 0;
    _owned = false;
    return handle;
}
}
