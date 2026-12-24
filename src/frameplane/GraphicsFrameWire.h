#pragma once

/**
 * @file GraphicsFrameWire.h
 * @brief The little-endian numbers, texts and limits of frame plane messages.
 *
 * Both ends of a session have the same protocol version, so a message has fixed positions and no field numbers. The
 * description of a frame inside a message is a record of its own; see framerecord/GraphicsFrameRecord.h.
 */

#include "framerecord/TaggedRecord.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace GraphicsFrameWire
{
inline constexpr std::size_t kMaxFrames = 256;
inline constexpr std::size_t kMaxStorageRefs = 4096;
inline constexpr std::size_t kMaxStringBytes = TaggedRecord::kMaximumTextBytes;

enum class WireError { None, Truncated, LimitExceeded, InvalidArgument };

class WireWriter
{
public:
    explicit WireWriter(std::vector<std::uint8_t>& output) noexcept : m_output(output) {}

    void reserve(const std::size_t size) { m_output.reserve(size); }
    void u8(const std::uint8_t value) { m_output.push_back(value); }
    void u16(const std::uint16_t value) { integer(value, sizeof(value)); }
    void u32(const std::uint32_t value) { integer(value, sizeof(value)); }
    void u64(const std::uint64_t value) { integer(value, sizeof(value)); }
    void bytes(const void* const data, const std::size_t size)
    {
        if (size == 0U) return;
        const auto* const first = static_cast<const std::uint8_t*>(data);
        m_output.insert(m_output.end(), first, first + size);
    }
    WireError string(const std::string_view value)
    {
        if (value.size() > kMaxStringBytes) return WireError::LimitExceeded;
        u32(static_cast<std::uint32_t>(value.size()));
        bytes(value.data(), value.size());
        return WireError::None;
    }

private:
    void integer(const std::uint64_t value, const std::size_t width)
    {
        for (std::size_t index = 0; index < width; ++index) u8(static_cast<std::uint8_t>(value >> (8U * index)));
    }

    std::vector<std::uint8_t>& m_output;
};

/** @brief Reads what a WireWriter wrote. A refused read leaves its target and the position as they were. */
class WireReader
{
public:
    WireReader(const void* const data, const std::size_t size) noexcept
        : m_data(static_cast<const std::uint8_t*>(data))
        , m_size(size)
    {
    }

    [[nodiscard]] std::size_t remaining() const noexcept { return m_size - m_position; }
    WireError u8(std::uint8_t& value) noexcept { return integer(value); }
    WireError u16(std::uint16_t& value) noexcept { return integer(value); }
    WireError u32(std::uint32_t& value) noexcept { return integer(value); }
    WireError u64(std::uint64_t& value) noexcept { return integer(value); }
    WireError bytes(void* const output, const std::size_t size) noexcept
    {
        if (size == 0U) return WireError::None;
        if (output == nullptr || m_data == nullptr) return WireError::InvalidArgument;
        if (size > remaining()) return WireError::Truncated;
        std::memcpy(output, m_data + m_position, size);
        m_position += size;
        return WireError::None;
    }
    WireError string(std::string& value)
    {
        const std::size_t start = m_position;
        const auto refused = [&](const WireError error) {
            m_position = start;
            return error;
        };
        std::uint32_t size = 0;
        if (const WireError error = u32(size); error != WireError::None) return error;
        if (size > kMaxStringBytes) return refused(WireError::LimitExceeded);
        if (size > remaining()) return refused(WireError::Truncated);
        const auto* const text = reinterpret_cast<const char*>(m_data + m_position);
        if (!TaggedRecord::isUtf8(text, size)) return refused(WireError::InvalidArgument);
        value.assign(text, size);
        m_position += size;
        return WireError::None;
    }
    WireError subreader(const std::size_t size, WireReader& out) noexcept
    {
        if (size > remaining()) return WireError::Truncated;
        out = WireReader(size == 0U ? nullptr : m_data + m_position, size);
        m_position += size;
        return WireError::None;
    }
    /** Checks a count before its elements are read, so a damaged one reserves nothing. */
    [[nodiscard]] WireError checkCount(
        const std::size_t count, const std::size_t minElementBytes, const std::size_t limit) const noexcept
    {
        if (count > limit) return WireError::LimitExceeded;
        if (minElementBytes == 0U) return WireError::InvalidArgument;
        return count > remaining() / minElementBytes ? WireError::Truncated : WireError::None;
    }

private:
    template <typename Integer>
    WireError integer(Integer& value) noexcept
    {
        if (m_data == nullptr) return WireError::InvalidArgument;
        if (sizeof(Integer) > remaining()) return WireError::Truncated;
        std::uint64_t result = 0;
        for (std::size_t index = 0; index < sizeof(Integer); ++index)
            result |= std::uint64_t{m_data[m_position + index]} << (8U * index);
        m_position += sizeof(Integer);
        value = static_cast<Integer>(result);
        return WireError::None;
    }

    const std::uint8_t* m_data;
    std::size_t m_size;
    std::size_t m_position = 0;
};
} // namespace GraphicsFrameWire
