#pragma once

/**
 * @file GraphicsSpan.h
 * @brief Immutable typed view of published GraphicsFrame samples.
 *
 * A span references one GraphicsAllocation and a typed sample range inside it.
 * It has no owning mode, no mutable accessor and no implicit materialization:
 * copying a span shares the allocation, and reading never allocates. Spans are
 * created only by GraphicsFrameAssembler, which validates alignment and bounds
 * once, so readers can trust data()/size() without further checks.
 */

#include "GraphicsAllocation.h"

#include <cstddef>
#include <iterator>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace graphics_frame_detail
{
class GraphicsFrameAssembler;
} // namespace graphics_frame_detail

template <typename T>
class GraphicsSpan final
{
    static_assert(std::is_trivially_copyable_v<T>, "frame samples must be trivially copyable");

public:
    using value_type = T;
    using size_type = std::size_t;
    using const_iterator = const T*;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    GraphicsSpan() noexcept = default;
    GraphicsSpan(const GraphicsSpan&) noexcept = default;
    GraphicsSpan& operator=(const GraphicsSpan&) noexcept = default;
    GraphicsSpan(GraphicsSpan&& other) noexcept
        : m_allocation(std::move(other.m_allocation))
        , m_data(std::exchange(other.m_data, nullptr))
        , m_size(std::exchange(other.m_size, 0U))
    {
    }
    GraphicsSpan& operator=(GraphicsSpan&& other) noexcept
    {
        if (this != &other)
        {
            m_allocation = std::move(other.m_allocation);
            m_data = std::exchange(other.m_data, nullptr);
            m_size = std::exchange(other.m_size, 0U);
        }
        return *this;
    }

    [[nodiscard]] const T* data() const noexcept { return m_data; }
    [[nodiscard]] std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] bool empty() const noexcept { return m_size == 0; }
    [[nodiscard]] std::size_t sizeBytes() const noexcept { return m_size * sizeof(T); }

    [[nodiscard]] const T& operator[](const std::size_t index) const noexcept { return m_data[index]; }
    /** Throws std::out_of_range for an index past the end; operator[] does not check. */
    [[nodiscard]] const T& at(const std::size_t index) const
    {
        if (index >= m_size) throw std::out_of_range("GraphicsSpan index out of range");
        return m_data[index];
    }
    /** front() and back() need a span that is not empty. */
    [[nodiscard]] const T& front() const noexcept { return m_data[0]; }
    [[nodiscard]] const T& back() const noexcept { return m_data[m_size - 1U]; }

    [[nodiscard]] const_iterator begin() const noexcept { return m_data; }
    [[nodiscard]] const_iterator end() const noexcept { return m_data + m_size; }
    [[nodiscard]] const_iterator cbegin() const noexcept { return begin(); }
    [[nodiscard]] const_iterator cend() const noexcept { return end(); }
    [[nodiscard]] const_reverse_iterator rbegin() const noexcept { return const_reverse_iterator(end()); }
    [[nodiscard]] const_reverse_iterator rend() const noexcept { return const_reverse_iterator(begin()); }

    /** For GraphicsEngine code: the allocation that keeps these samples alive; the accounting identity. */
    [[nodiscard]] const graphics_frame_detail::GraphicsAllocationRef& allocation() const noexcept { return m_allocation; }
    /** For GraphicsEngine code: byte offset of the first sample inside its allocation. */
    [[nodiscard]] std::size_t byteOffset() const noexcept
    {
        return m_allocation ? static_cast<std::size_t>(reinterpret_cast<const std::byte*>(m_data)
                                                       - m_allocation->base())
                            : 0U;
    }

    /** Shares the allocation; an out-of-range request yields an empty span. */
    [[nodiscard]] GraphicsSpan subspan(const std::size_t offset, const std::size_t count) const
    {
        if (offset > m_size || count > m_size - offset) return {};
        return GraphicsSpan(m_allocation, m_data + offset, count);
    }

private:
    friend class graphics_frame_detail::GraphicsFrameAssembler;

    GraphicsSpan(graphics_frame_detail::GraphicsAllocationRef allocation, const T* data, const std::size_t size) noexcept
        : m_allocation(std::move(allocation)), m_data(size == 0 ? nullptr : data), m_size(size)
    {
        if (m_size == 0) m_allocation = {};
    }

    graphics_frame_detail::GraphicsAllocationRef m_allocation;
    const T* m_data = nullptr;
    std::size_t m_size = 0;
};
