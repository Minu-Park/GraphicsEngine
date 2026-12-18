#pragma once

#include <cstddef>
#include <cstdint>

namespace Ipc::detail
{
inline constexpr std::uint32_t envelopeMagic = 0x49504331u;
inline constexpr std::uint16_t envelopeVersion = 1;
inline constexpr std::size_t envelopeBytes = 16;

inline std::uint64_t readLittleEndian64(const char* source) noexcept
{
    std::uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value |= std::uint64_t(static_cast<unsigned char>(source[i])) << (i * 8u);
    return value;
}

inline void writeLittleEndian64(char* output, std::uint64_t value) noexcept
{
    auto* bytes = reinterpret_cast<unsigned char*>(output);
    for (unsigned i = 0; i < 8; ++i)
        bytes[i] = static_cast<unsigned char>(value >> (i * 8u));
}

inline void writeEnvelope(char* output, std::uint64_t payloadSize,
                          std::uint32_t magic, std::uint16_t version) noexcept
{
    writeLittleEndian64(output, std::uint64_t(magic) | (std::uint64_t(version) << 32u));
    writeLittleEndian64(output + 8, payloadSize);
}

enum class EnvelopeState { Incomplete, Complete, Invalid };

[[nodiscard]] inline EnvelopeState inspectEnvelope(
    const char* bytes, std::size_t available, std::uint64_t maximumPayload,
    std::uint32_t magic, std::uint16_t version, std::size_t& payloadSize) noexcept
{
    if (available < envelopeBytes) return EnvelopeState::Incomplete;
    const auto identity = readLittleEndian64(bytes);
    const auto count = readLittleEndian64(bytes + 8);
    if (std::uint32_t(identity) != magic || (identity >> 32u) != version
        || count == 0 || count > maximumPayload)
        return EnvelopeState::Invalid;
    if (count > available - envelopeBytes) return EnvelopeState::Incomplete;
    payloadSize = static_cast<std::size_t>(count);
    return EnvelopeState::Complete;
}
}
