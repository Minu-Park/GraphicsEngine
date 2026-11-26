#pragma once
#include <cstddef>
#include <limits>

[[nodiscard]] inline bool appendAligned(std::size_t& cursor, std::size_t bytes, std::size_t alignment) noexcept
{
    if (alignment == 0U) return false;
    const auto padding = (alignment - cursor % alignment) % alignment;
    const auto max = (std::numeric_limits<std::size_t>::max)();
    if (padding > max - cursor || bytes > max - cursor - padding) return false;
    cursor += padding + bytes;
    return true;
}
