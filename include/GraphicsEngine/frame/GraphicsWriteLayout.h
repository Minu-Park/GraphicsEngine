#pragma once

/**
 * @file GraphicsWriteLayout.h
 * @brief Overflow-checked planning of several sample arrays in one block.
 *
 * A producer that stores a whole frame in one reservation adds each array to a
 * running byte count before it reserves, and uses the same steps to find the
 * offset of each array afterwards.
 */

#include <cstddef>
#include <limits>

namespace graphics_frame_detail
{
/**
 * Pads @p cursor to @p alignment and adds @p bytes. The appended array starts at
 * `cursor - bytes` after the call. Returns false and leaves @p cursor unchanged when
 * the alignment is zero or the sum overflows.
 */
[[nodiscard]] inline bool appendGraphicsAligned(std::size_t& cursor, const std::size_t bytes,
                                                const std::size_t alignment) noexcept
{
    if (alignment == 0U) return false;
    const std::size_t padding = (alignment - cursor % alignment) % alignment;
    const std::size_t maximum = (std::numeric_limits<std::size_t>::max)();
    if (padding > maximum - cursor || bytes > maximum - cursor - padding) return false;
    cursor += padding + bytes;
    return true;
}
} // namespace graphics_frame_detail
