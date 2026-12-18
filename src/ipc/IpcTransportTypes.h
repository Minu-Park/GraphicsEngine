#pragma once

#include "ipc/RegionDescriptor.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

namespace Ipc
{
// Preserve the former Qt qsizetype (the signed integer of pointer width),
// including its exact C++ type on LP64 where ptrdiff_t is long.
using ChannelSize = std::conditional_t<sizeof(std::size_t) == 8, long long, int>;

/** A received payload borrowed from the duplex framer until the next `IpcChannel::pumpDuplex` call. */
struct RxFrameView
{
    const char* data = nullptr;
    ChannelSize size = 0;
    std::optional<RegionDescriptor> descriptor;
};

enum class DuplexEvent : std::uint32_t
{
    None = 0,
    ReadComplete = 1u << 0,
    WriteComplete = 1u << 1,
    Wake = 1u << 2,
    Timeout = 1u << 3,
    Closed = 1u << 4,
    Error = 1u << 5,
};

/** Caller wait budget for a single `IpcChannel::pumpDuplex` invocation (`< 0` waits until an event). */
struct DuplexDeadline
{
    int timeoutMs = -1;
};

/** Compact non-allocating failure details reported by `IpcChannel::pumpDuplex`. */
struct IpcFailure
{
    enum class Kind : std::uint8_t
    {
        None = 0,
        InvalidArgument,
        Closed,
        PeerClosed,
        Timeout,
        ProtocolError,
        SystemError,
    };

    Kind kind = Kind::None;
    std::uint32_t nativeCode = 0;
    const char* operation = nullptr;
};

/** One contiguous payload slice referenced by an outbound `TxCursor`. */
struct TxSlice
{
    const char* data = nullptr;
    std::size_t size = 0;
};

/** Caller-held outbound message cursor advanced incrementally across `IpcChannel::pumpDuplex` calls. */
struct TxCursor
{
    static constexpr std::size_t maxSlices = 8;

    std::array<TxSlice, maxSlices> slices{};
    std::size_t sliceCount = 0;
    RegionDescriptor descriptor;
    bool readOnlyDescriptor = false;

    std::size_t bytesSent = 0;
    std::size_t totalBytes = 0;
    std::array<char, 33> envelopeHeader{};
    std::size_t envelopeBytes = 0;
    bool prepared = false;
    bool descriptorDuplicated = false;
    unsigned long long duplicatedRemoteHandle = 0;

    [[nodiscard]] bool empty() const noexcept
    {
        return !prepared && sliceCount == 0 && !descriptor.valid();
    }
    [[nodiscard]] bool complete() const noexcept
    {
        return prepared && bytesSent >= totalBytes;
    }
    void reset() noexcept
    {
        slices.fill({});
        sliceCount = 0;
        descriptor.reset();
        readOnlyDescriptor = false;
        bytesSent = 0;
        totalBytes = 0;
        envelopeHeader.fill(0);
        envelopeBytes = 0;
        prepared = false;
        descriptorDuplicated = false;
        duplicatedRemoteHandle = 0;
    }
};

}
