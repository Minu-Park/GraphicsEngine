#pragma once

#include "GraphicsEngineLocalIpcExport.h"

#include <QtGlobal>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Ipc
{
/**
 * @brief One OS region handle with its declared size and close ownership.
 *
 * Windows holds a file-mapping `HANDLE`; POSIX holds a shared-memory or file
 * descriptor. The type is move-only so exactly one owner closes an adopted
 * handle. `borrow` keeps a non-owning view for the lifetime of the original.
 */
class GRAPHICSENGINELOCALIPC_EXPORT RegionDescriptor final
{
public:
#ifdef Q_OS_WIN
    using NativeHandle = HANDLE;
    static constexpr NativeHandle invalidHandle = nullptr;
#else
    using NativeHandle = int;
    static constexpr NativeHandle invalidHandle = -1;
#endif

    RegionDescriptor() = default;
    ~RegionDescriptor();
    RegionDescriptor(RegionDescriptor&& other) noexcept;
    RegionDescriptor& operator=(RegionDescriptor&& other) noexcept;
    RegionDescriptor(const RegionDescriptor&) = delete;
    RegionDescriptor& operator=(const RegionDescriptor&) = delete;

    /** @brief Takes ownership of a native handle; the caller must not close it afterwards. */
    static RegionDescriptor adopt(NativeHandle handle, quint64 sizeBytes = 0);
    /** @brief Observes a native handle without taking ownership. */
    static RegionDescriptor borrow(NativeHandle handle, quint64 sizeBytes = 0);

    [[nodiscard]] NativeHandle native() const { return _handle; }
    [[nodiscard]] quint64 sizeBytes() const { return _sizeBytes; }
    [[nodiscard]] bool valid() const { return _handle != invalidHandle; }
    [[nodiscard]] bool owned() const { return _owned; }

    /** @brief Closes the handle when owned and makes this descriptor invalid. */
    void reset();
    /** @brief Relinquishes ownership and returns the native handle. */
    [[nodiscard]] NativeHandle release();

private:
    RegionDescriptor(NativeHandle handle, quint64 sizeBytes, bool owned);

    NativeHandle _handle = invalidHandle;
    quint64 _sizeBytes = 0;
    bool _owned = false;
};
}
