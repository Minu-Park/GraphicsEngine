#pragma once

/**
 * @file GraphicsFrameAccounting.h
 * @brief Allocation-identity memory accounting for published GraphicsFrames.
 *
 * Counts each live GraphicsAllocation once per (address, generation) across one
 * or more frames, reporting backing capacity and logical span bytes separately
 * without ever reading sample contents.
 */

#include "engine/GraphicsFrameInternals.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <new>
#include <unordered_set>

namespace GraphicsFrameAccounting
{
struct Report
{
    std::size_t backingBytes = 0;
    std::size_t logicalBytes = 0;
    std::size_t allocations = 0;
    bool valid = true;
};

namespace detail
{
struct AllocationKey
{
    const GraphicsAllocation* address = nullptr;
    std::uint32_t generation = 0;

    friend bool operator==(const AllocationKey& lhs, const AllocationKey& rhs) noexcept
    {
        return lhs.address == rhs.address && lhs.generation == rhs.generation;
    }
};

struct AllocationKeyHash
{
    [[nodiscard]] std::size_t operator()(const AllocationKey& key) const noexcept
    {
        const std::size_t addr = reinterpret_cast<std::uintptr_t>(key.address);
        return addr ^ (static_cast<std::size_t>(key.generation) * 0x9e3779b97f4a7c15ULL);
    }
};

class Accumulator final
{
public:
    template <typename T>
    void visit(const GraphicsSpan<T>& span) noexcept
    {
        if (span.empty() || !report.valid)
        {
            return;
        }
        addBytes(report.logicalBytes, span.sizeBytes());
        if (!report.valid)
        {
            return;
        }
        const GraphicsAllocationRef& allocation = span.allocation();
        if (!allocation)
        {
            return;
        }
        const AllocationKey key{allocation.get(), allocation->generation()};
        if (insertUnique(key))
        {
            ++report.allocations;
            addBytes(report.backingBytes, allocation->capacity());
        }
    }

    template <typename T>
    void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
    {
        visit(span);
    }

    void visit(const RangeFrame& range) noexcept
    {
        graphics_frame_detail::forEachSpan(range, *this);
    }

    void visit(const PointCloudData& cloud) noexcept
    {
        graphics_frame_detail::forEachSpan(cloud, *this);
    }

    void visit(const SurfaceMeshData& surface) noexcept
    {
        graphics_frame_detail::forEachSpan(surface, *this);
    }

    void visit(const GraphicsFrame& frame) noexcept
    {
        graphics_frame_detail::forEachSpan(frame, *this);
    }

    Report report;

private:
    static constexpr std::size_t kInlineCapacity = 32U;

    void addBytes(std::size_t& total, const std::size_t bytes) noexcept
    {
        if (!report.valid)
        {
            return;
        }
        if (bytes > (std::numeric_limits<std::size_t>::max)() - total)
        {
            report.valid = false;
            return;
        }
        total += bytes;
    }

    bool insertUnique(const AllocationKey& key) noexcept
    {
        if (!report.valid)
        {
            return false;
        }
        for (std::size_t index = 0; index < m_inlineCount; ++index)
        {
            if (m_inline[index] == key)
            {
                return false;
            }
        }
        if (m_inlineCount < kInlineCapacity)
        {
            m_inline[m_inlineCount++] = key;
            return true;
        }
        try
        {
            if (!m_overflow)
            {
                m_overflow = std::make_unique<std::unordered_set<AllocationKey, AllocationKeyHash>>();
            }
            return m_overflow->insert(key).second;
        }
        catch (const std::bad_alloc&)
        {
            report.valid = false;
            return false;
        }
    }

    std::array<AllocationKey, kInlineCapacity> m_inline{};
    std::size_t m_inlineCount = 0;
    std::unique_ptr<std::unordered_set<AllocationKey, AllocationKeyHash>> m_overflow;
};
} // namespace detail

[[nodiscard]] inline Report measure(const GraphicsFrame* const* frames, const std::size_t count) noexcept
{
    detail::Accumulator accumulator;
    if (frames != nullptr)
    {
        for (std::size_t index = 0; index < count; ++index)
        {
            if (frames[index] != nullptr)
            {
                accumulator.visit(*frames[index]);
            }
        }
    }
    return accumulator.report;
}

[[nodiscard]] inline Report measure(const std::initializer_list<const GraphicsFrame*> frames) noexcept
{
    return measure(frames.begin(), frames.size());
}

[[nodiscard]] inline Report measure(const GraphicsFrame& frame) noexcept
{
    return measure({&frame});
}
} // namespace GraphicsFrameAccounting
