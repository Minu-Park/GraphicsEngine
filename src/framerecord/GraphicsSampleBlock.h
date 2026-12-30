#pragma once

/**
 * @file GraphicsSampleBlock.h
 * @brief Frame samples inside one block of memory, for modules that lend memory to each other.
 */

#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>

namespace graphics_frame_detail
{
[[nodiscard]] inline bool isGraphicsAligned(const void* const memory, const std::size_t alignment) noexcept
{
    return alignment != 0U && reinterpret_cast<std::uintptr_t>(memory) % alignment == 0U;
}
} // namespace graphics_frame_detail

/**
 * @brief Places the sample arrays of one frame one behind the other in @p block, which must be Writable.
 *
 * The block itself must be aligned for every array placed in it; an array that needs more is refused.
 */
class GraphicsBlockAllocator final : public GraphicsFrameAllocator
{
public:
    explicit GraphicsBlockAllocator(GraphicsAllocationRef block) noexcept
        : m_block(std::move(block))
    {
    }

private:
    [[nodiscard]] GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes,
                                                                   const std::size_t alignment) noexcept override
    {
        if (!graphics_frame_detail::isGraphicsAligned(m_block->base(), alignment))
            return GraphicsFrameError::InvalidInput;
        std::lock_guard<std::mutex> lock(m_mutex);
        std::size_t end = m_used;
        if (!appendGraphicsAligned(end, bytes, alignment)) return GraphicsFrameError::InvalidInput;
        if (end > m_block->capacity()) return GraphicsFrameError::Capacity;
        m_used = end;
        return GraphicsAllocationSlice{m_block, end - bytes, bytes};
    }

    const GraphicsAllocationRef m_block;
    std::mutex m_mutex;
    std::size_t m_used = 0;
};

/**
 * @brief Copies chosen parts of a frame into one block, and lets the frame refer to the copies.
 *
 * @p Chosen is called with a part and tells whether it moves. measure() comes first; move() must see the same parts.
 */
template <typename Chosen>
class GraphicsSampleMove final
{
public:
    explicit GraphicsSampleMove(Chosen chosen)
        : m_chosen(std::move(chosen))
    {
    }

    /** False if the parts together are larger than memory can be. */
    [[nodiscard]] bool measure(const GraphicsFrame& frame)
    {
        m_bytes = 0;
        m_alignment = 1;
        bool valid = true;
        const auto add = [&](const GraphicsSpan<std::uint8_t>& part, const std::size_t alignment, std::size_t) {
            if (!valid || part.empty() || !m_chosen(part)) return;
            valid = appendGraphicsAligned(m_bytes, part.sizeBytes(), alignment);
            m_alignment = (std::max)(m_alignment, alignment);
        };
        graphics_frame_detail::forEachSpan(frame, add);
        return valid;
    }
    /** Size and alignment of the block that move() needs. Zero bytes if no part moves. */
    [[nodiscard]] std::size_t bytes() const noexcept { return m_bytes; }
    [[nodiscard]] std::size_t alignment() const noexcept { return m_alignment; }

    /**
     * Fills @p block, whose bytes can be written at @p memory. False if the block has fewer than bytes() bytes or is
     * not aligned to alignment(); @p content is then unchanged. Also false if other parts move than were measured;
     * @p content must then be discarded.
     */
    [[nodiscard]] bool move(GraphicsFrameContent& content, const GraphicsSpan<std::uint8_t>& block,
                            std::uint8_t* const memory)
    {
        if (block.size() < m_bytes || !graphics_frame_detail::isGraphicsAligned(block.data(), m_alignment)) return false;
        std::size_t used = 0;
        bool valid = true;
        const auto copy = [&](GraphicsSpan<std::uint8_t>& part, const std::size_t alignment, std::size_t) {
            if (!valid || part.empty() || !m_chosen(part)) return;
            const std::size_t bytes = part.sizeBytes();
            valid = alignment <= m_alignment && appendGraphicsAligned(used, bytes, alignment) && used <= m_bytes;
            if (!valid) return;
            std::memcpy(memory + used - bytes, part.data(), bytes);
            part = block.subspan(used - bytes, bytes);
        };
        graphics_frame_detail::forEachSpanMutable(content, copy);
        return valid && used == m_bytes;
    }

private:
    Chosen m_chosen;
    std::size_t m_bytes = 0;
    std::size_t m_alignment = 1;
};
