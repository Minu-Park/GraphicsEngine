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

/** @brief Places the sample arrays of one frame one behind the other in @p block, which must be Writable. */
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

    /** Fills @p block, whose bytes can be written at @p memory. */
    [[nodiscard]] bool move(GraphicsFrameContent& content, const GraphicsSpan<std::uint8_t>& block,
                            std::uint8_t* const memory)
    {
        std::size_t used = 0;
        bool valid = block.size() >= m_bytes;
        const auto copy = [&](GraphicsSpan<std::uint8_t>& part, const std::size_t alignment, std::size_t) {
            if (!valid || part.empty() || !m_chosen(part)) return;
            const std::size_t bytes = part.sizeBytes();
            valid = appendGraphicsAligned(used, bytes, alignment) && used <= block.size();
            if (!valid) return;
            std::memcpy(memory + used - bytes, part.data(), bytes);
            part = block.subspan(used - bytes, bytes);
        };
        graphics_frame_detail::forEachSpanMutable(content, copy);
        return valid;
    }

private:
    Chosen m_chosen;
    std::size_t m_bytes = 0;
    std::size_t m_alignment = 1;
};
