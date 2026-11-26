#pragma once

/**
 * @file GraphicsFrameBuilder.h
 * @brief The single construction path for GraphicsFrame samples.
 *
 * One builder is one frame transaction on one context. Samples enter it in
 * exactly four ways, and only copy() and a Mutable borrow() copy:
 *
 * | Mode   | Call                     | Copies |
 * |--------|--------------------------|--------|
 * | Write  | reserve<T>() + seal()    | none   |
 * | Copy   | copy<T>()                | one    |
 * | Move   | adopt<T>(std::vector&&)  | none   |
 * | Borrow | borrow<T>(owner, ...)    | none for Immutable, one for Mutable |
 *
 * The builder is neither copyable nor movable, so the write regions it grants
 * can refer to it. Destroying it without publishing releases everything it
 * created.
 */

#include "engine/GraphicsFrameContext.h"
#include "engine/GraphicsSpan.h"
#include "engine/GraphicsWriteRegion.h"

#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

/** Whether borrowed producer storage may change after it is handed over. */
enum class GraphicsBorrow : std::uint8_t
{
    /** The owner guarantees the samples never change while referenced. */
    Immutable,
    /** The producer may write again; the context copies. */
    Mutable
};

class GraphicsFrameBuilder final
{
public:
    explicit GraphicsFrameBuilder(GraphicsFrameContext& context = GraphicsFrameContext::local()) noexcept
        : m_context(&context)
    {
    }
    GraphicsFrameBuilder(const GraphicsFrameBuilder&) = delete;
    GraphicsFrameBuilder& operator=(const GraphicsFrameBuilder&) = delete;
    GraphicsFrameBuilder(GraphicsFrameBuilder&&) = delete;
    GraphicsFrameBuilder& operator=(GraphicsFrameBuilder&&) = delete;

    /** Write: grants write authority over @p count new samples of this transaction. */
    template <typename T>
    [[nodiscard]] GraphicsResult<GraphicsWriteRegion<T>> reserve(const std::size_t count,
                                                                 const std::size_t alignment = alignof(T))
    {
        static_assert(std::is_trivially_copyable_v<T>, "frame samples must be trivially copyable");
        if (alignment < alignof(T) || count > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
            return GraphicsFrameError::InvalidInput;
        auto allocation = m_context->allocate(count * sizeof(T), alignment);
        if (!allocation) return allocation.error();
        GraphicsAllocationRef ref = std::move(allocation).value();
        auto* data = reinterpret_cast<T*>(ref.mutableGet()->writableBase());
        return GraphicsWriteRegion<T>(std::move(ref), data, count, &m_openRegions);
    }

    /** Ends write authority over @p region and returns its immutable samples. */
    template <typename T>
    [[nodiscard]] GraphicsSpan<T> seal(GraphicsWriteRegion<T>&& region) noexcept
    {
        if (region.m_openRegions != &m_openRegions) return {};
        const T* data = region.m_data;
        const std::size_t size = region.m_size;
        GraphicsAllocationRef allocation = region.close();
        m_reserved.push_back(allocation);
        return GraphicsSpan<T>(std::move(allocation), data, size);
    }

    /** Copy: the context allocates and copies while @p data is valid. */
    template <typename T>
    [[nodiscard]] GraphicsResult<GraphicsSpan<T>> copy(const T* data, const std::size_t count)
    {
        if (count != 0 && data == nullptr) return GraphicsFrameError::InvalidInput;
        auto region = reserve<T>(count);
        if (!region) return region.error();
        if (count != 0) std::memcpy(region.value().data(), data, count * sizeof(T));
        return seal(std::move(region).value());
    }

    /** Move: the vector's heap block becomes frame storage without a copy. */
    template <typename T>
    [[nodiscard]] GraphicsResult<GraphicsSpan<T>> adopt(std::vector<T>&& values)
    {
        if (values.empty()) return GraphicsSpan<T>();
        const std::size_t count = values.size();
        auto* allocation = graphics_allocation_detail::VectorAllocation<T>::create(std::move(values));
        if (allocation == nullptr) return GraphicsFrameError::Allocation;
        auto ref = GraphicsAllocationRef::adoptNew(allocation);
        const auto* data = reinterpret_cast<const T*>(ref->base());
        return GraphicsSpan<T>(std::move(ref), data, count);
    }

    /** Borrow: references Immutable storage through @p owner, or copies Mutable storage. */
    template <typename T>
    [[nodiscard]] GraphicsResult<GraphicsSpan<T>> borrow(std::shared_ptr<const void> owner, const T* data,
                                                         const std::size_t count, const GraphicsBorrow mode)
    {
        if (count == 0) return GraphicsSpan<T>();
        if (data == nullptr || reinterpret_cast<std::uintptr_t>(data) % alignof(T) != 0
            || count > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
            return GraphicsFrameError::InvalidInput;
        if (mode == GraphicsBorrow::Mutable || !owner) return copy(data, count);
        auto* allocation =
            graphics_allocation_detail::OwnerAllocation::create(std::move(owner), data, count * sizeof(T));
        if (allocation == nullptr) return GraphicsFrameError::Allocation;
        return GraphicsSpan<T>(GraphicsAllocationRef::adoptNew(allocation), data, count);
    }

    /** Write regions granted by reserve() and not yet sealed or released. */
    [[nodiscard]] std::size_t openWriteRegions() const noexcept { return m_openRegions; }

private:
    GraphicsFrameContext* m_context;
    std::size_t m_openRegions = 0;
    /** Sealed allocations of this transaction, marked Published by publish(). */
    std::vector<GraphicsAllocationRef> m_reserved;
};
