#pragma once

#include "ipc/IpcEnvelope.h"

#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace Ipc::native
{
/** Bounded incremental receive storage. Uses the same envelope as the Qt SDK. */
class MessageFramer final
{
public:
    static constexpr auto defaultMagic = detail::envelopeMagic;
    static constexpr auto defaultVersion = detail::envelopeVersion;
    static constexpr auto headerBytes = detail::envelopeBytes;
    static constexpr std::size_t readChunkBytes = 64u * 1024u;

    explicit MessageFramer(std::size_t maximumPayloadBytes)
        : _maximumPayloadBytes(maximumPayloadBytes ? maximumPayloadBytes : 1)
    {
    }

    bool append(std::string_view bytes, std::string* error)
    {
        constexpr auto overhead = headerBytes + readChunkBytes;
        constexpr auto sizeLimit = (std::numeric_limits<std::size_t>::max)();
        const auto bound = _maximumPayloadBytes > sizeLimit - overhead
            ? sizeLimit : _maximumPayloadBytes + overhead;
        if (_buffer.size() > bound || bytes.size() > bound - _buffer.size()) {
            if (error) *error = "IPC message buffer exceeded its bound.";
            _buffer.clear();
            return false;
        }
        if (!bytes.empty()) _buffer.append(bytes.data(), bytes.size());
        return true;
    }

    [[nodiscard]] std::optional<std::string> take(std::string* error)
    {
        std::size_t size = 0;
        const auto state = detail::inspectEnvelope(_buffer.data(), _buffer.size(),
            _maximumPayloadBytes, defaultMagic, defaultVersion, size);
        if (state == detail::EnvelopeState::Invalid) {
            if (error) *error = "Invalid IPC message header.";
            _buffer.clear();
        }
        if (state != detail::EnvelopeState::Complete) return std::nullopt;
        auto payload = _buffer.substr(headerBytes, size);
        _buffer.erase(0, headerBytes + size);
        return payload;
    }

    std::size_t takeBuffered(char* dst, std::size_t capacity) noexcept
    {
        const auto size = _buffer.size();
        if (size > capacity || (size && !dst)) return 0;
        if (size) std::memcpy(dst, _buffer.data(), size);
        _buffer.clear();
        return size;
    }

    [[nodiscard]] std::size_t bufferedBytes() const noexcept { return _buffer.size(); }
    void clear() noexcept { _buffer.clear(); }

private:
    std::string _buffer;
    const std::size_t _maximumPayloadBytes;
};

[[nodiscard]] inline std::string encodeMessageFrame(std::string_view payload)
{
    std::string frame(detail::envelopeBytes, '\0');
    detail::writeEnvelope(frame.data(), payload.size(), detail::envelopeMagic, detail::envelopeVersion);
    if (!payload.empty()) frame.append(payload.data(), payload.size());
    return frame;
}
}
