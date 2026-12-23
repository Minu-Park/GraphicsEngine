#pragma once

/**
 * @file GraphicsWriteRegion.h
 * @brief Sole write authority over samples of an in-progress frame.
 *
 * GraphicsFrameAssembler::reserve() is the only way to obtain write access to
 * frame storage. The region is move-only; GraphicsFrameAssembler::seal() consumes
 * it and returns the immutable GraphicsSpan, ending write authority before the
 * samples can become visible through a published frame. A region destroyed
 * without seal() releases its storage. Samples may be written from any thread;
 * seal() and destruction run on the assembler's thread, and a region never
 * outlives its assembler.
 *
 * Fault model: cooperative. Keeping data() after seal() is a contract
 * violation; the API grants no path to it, and no per-access check is made.
 */

#include "GraphicsAllocation.h"

#include <cstddef>
#include <utility>

namespace graphics_frame_detail
{
class GraphicsFrameAssembler;

template <typename T>
class GraphicsWriteRegion final
{
public:
    GraphicsWriteRegion() noexcept = default;
    GraphicsWriteRegion(const GraphicsWriteRegion&) = delete;
    GraphicsWriteRegion& operator=(const GraphicsWriteRegion&) = delete;
    GraphicsWriteRegion(GraphicsWriteRegion&& other) noexcept { moveFrom(other); }
    GraphicsWriteRegion& operator=(GraphicsWriteRegion&& other) noexcept
    {
        if (this != &other)
        {
            abandon();
            moveFrom(other);
        }
        return *this;
    }
    ~GraphicsWriteRegion() { abandon(); }

    [[nodiscard]] T* data() const noexcept { return m_data; }
    [[nodiscard]] std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] std::size_t sizeBytes() const noexcept { return m_size * sizeof(T); }
    [[nodiscard]] T* begin() const noexcept { return m_data; }
    [[nodiscard]] T* end() const noexcept { return m_data + m_size; }
    [[nodiscard]] T& operator[](const std::size_t index) const noexcept { return m_data[index]; }
    /** True while the region still holds write authority. */
    [[nodiscard]] bool isOpen() const noexcept { return m_openRegions != nullptr; }

private:
    friend class GraphicsFrameAssembler;

    GraphicsWriteRegion(GraphicsAllocationRef allocation, T* data, const std::size_t size,
                        std::size_t* openRegions) noexcept
        : m_allocation(std::move(allocation)), m_data(data), m_size(size), m_openRegions(openRegions)
    {
        ++*m_openRegions;
    }

    void moveFrom(GraphicsWriteRegion& other) noexcept
    {
        m_allocation = std::move(other.m_allocation);
        m_data = std::exchange(other.m_data, nullptr);
        m_size = std::exchange(other.m_size, 0);
        m_openRegions = std::exchange(other.m_openRegions, nullptr);
    }

    /** Drops write authority; returns the allocation for sealing. */
    GraphicsAllocationRef close() noexcept
    {
        if (m_openRegions) --*m_openRegions;
        m_openRegions = nullptr;
        m_data = nullptr;
        m_size = 0;
        return std::move(m_allocation);
    }

    void abandon() noexcept { static_cast<void>(close()); }

    GraphicsAllocationRef m_allocation;
    T* m_data = nullptr;
    std::size_t m_size = 0;
    std::size_t* m_openRegions = nullptr;
};
} // namespace graphics_frame_detail
