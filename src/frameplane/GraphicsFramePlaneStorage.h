#pragma once

/**
 * @file GraphicsFramePlaneStorage.h
 * @brief Frame-plane private storage resolver and importer for the FrameWire codec.
 *
 * A message names its storage as an ordered lease list; the frame body refers to a backing only by its position in
 * that list. The resolver maps a published span back to that position on the sending side, and the importer maps a
 * position to a read-only allocation on the receiving side. A position outside the list is refused, so a body can
 * never reach a backing its message did not name.
 */

#include "backend/GraphicsSharedAllocation.h"
#include "frameplane/GraphicsFrameWire.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace GraphicsFramePlane {

/** Sender side: finds the lease whose payload range holds a span. */
class LeaseStorageResolver final : public GraphicsWireStorageResolver
{
public:
    struct Range
    {
        const std::uint8_t* base = nullptr;
        std::size_t capacity = 0;
    };

    LeaseStorageResolver(const Range* const ranges, const std::size_t rangeCount) noexcept
        : m_ranges(ranges)
        , m_rangeCount(rangeCount)
    {
    }

    GraphicsResult<GraphicsWireStorageRef> resolve(
        const void* data, const std::size_t bytes, const std::size_t alignment) const noexcept override
    {
        const auto* target = static_cast<const std::uint8_t*>(data);
        if (m_ranges == nullptr || alignment == 0U || (reinterpret_cast<std::uintptr_t>(target) % alignment) != 0U)
        {
            return GraphicsFrameError::InvalidInput;
        }
        for (std::size_t index = 0; index < m_rangeCount; ++index)
        {
            const Range& range = m_ranges[index];
            if (range.base == nullptr || target < range.base) continue;
            const auto offset = static_cast<std::size_t>(target - range.base);
            if (offset <= range.capacity && bytes <= range.capacity - offset)
            {
                return GraphicsWireStorageRef{static_cast<std::uint32_t>(index), static_cast<std::uint64_t>(offset)};
            }
        }
        return GraphicsFrameError::InvalidInput;
    }

private:
    const Range* m_ranges = nullptr;
    std::size_t m_rangeCount = 0;
};

/** Receiver side: imports spans from a caller-owned borrowed array of read-only allocations for a message's lease list. */
class LeaseViewImporter final : public GraphicsWireSpanImporter
{
public:
    LeaseViewImporter(const GraphicsAllocationRef* const views, const std::size_t viewCount) noexcept
        : m_views(views)
        , m_viewCount(viewCount)
    {
    }

    /** True when the body named a storage index outside the lease list. */
    [[nodiscard]] bool sawIndexOutOfRange() const noexcept { return m_outOfRange; }

    GraphicsResult<GraphicsSpan<std::uint8_t>> import(
        const std::uint32_t storageIndex,
        const std::uint64_t byteOffset,
        const std::uint64_t bytes,
        const std::size_t alignment) const noexcept override
    {
        if (m_views == nullptr || storageIndex >= m_viewCount)
        {
            m_outOfRange = true;
            return GraphicsFrameError::InvalidInput;
        }
        constexpr auto kMax = static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)());
        if (byteOffset >= kMax || bytes >= kMax) return GraphicsFrameError::InvalidInput;
        return GraphicsSharedAllocation::importReadOnlyBytes(
            m_views[storageIndex], static_cast<std::size_t>(byteOffset), static_cast<std::size_t>(bytes), alignment);
    }

private:
    const GraphicsAllocationRef* m_views = nullptr;
    std::size_t m_viewCount = 0;
    mutable bool m_outOfRange = false;
};

} // namespace GraphicsFramePlane
