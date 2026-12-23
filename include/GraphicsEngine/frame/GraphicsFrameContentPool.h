#pragma once

/**
 * @file GraphicsFrameContentPool.h
 * @brief Bounded, thread-safe recycling of GraphicsFrameContent for per-frame publication.
 *
 * A context source owns one pool and hands it to the contexts it creates. A
 * GraphicsFrameAssembler on such a context takes its content from the pool, so a
 * steady producer reuses the same content slots, their resource elements, their
 * string capacity, and the shared_ptr control block of each slot instead of
 * allocating them per frame.
 *
 * Every content handed out is owned by a std::allocate_shared control block that
 * lives inside its slot and holds the pool, so the pool outlives every
 * outstanding frame. When the last reference drops, on any thread, the content
 * is reset (GraphicsFrameContent::reset()) and its slot returns to the pool.
 *
 * The pool is bounded: once every slot is in use, acquire() falls back to a
 * plain heap content and counts that fallback. A fallback is never a failure.
 */

#include "GraphicsFrameTypes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace graphics_frame_detail
{
class GraphicsFrameContentPool final : public std::enable_shared_from_this<GraphicsFrameContentPool>
{
    struct PassKey
    {
        explicit PassKey() = default;
    };

public:
    struct Stats
    {
        /** Maximum number of slots the pool may hold. */
        std::size_t capacity = 0;
        /** Slots created so far; never exceeds capacity. */
        std::size_t createdSlots = 0;
        /** Slots currently owned by a builder or an outstanding frame. */
        std::size_t inUse = 0;
        /** Contents served from a slot. */
        std::uint64_t acquisitions = 0;
        /** Contents served from the heap because every slot was in use. */
        std::uint64_t fallbacks = 0;
    };

    /** Creates a pool of at most @p capacity slots; slots are created on first use. */
    [[nodiscard]] static std::shared_ptr<GraphicsFrameContentPool> create(const std::size_t capacity)
    {
        return std::make_shared<GraphicsFrameContentPool>(PassKey{}, capacity);
    }

    GraphicsFrameContentPool(PassKey, const std::size_t capacity)
        : m_capacity(capacity)
    {
        m_slots.reserve(capacity);
    }

    GraphicsFrameContentPool(const GraphicsFrameContentPool&) = delete;
    GraphicsFrameContentPool& operator=(const GraphicsFrameContentPool&) = delete;

    /** Raises the slot bound to @p capacity; never lowers it. */
    void ensureCapacity(const std::size_t capacity)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (capacity <= m_capacity) return;
        m_capacity = capacity;
        m_slots.reserve(capacity);
    }

    /** Returns a reset content from a free slot, or null when every slot is in use. */
    [[nodiscard]] std::shared_ptr<GraphicsFrameContent> tryAcquire()
    {
        Slot* slot = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_free != nullptr)
            {
                slot = m_free;
                m_free = slot->nextFree;
                slot->nextFree = nullptr;
            }
            else if (m_slots.size() < m_capacity)
            {
                m_slots.push_back(std::make_unique<Slot>());
                slot = m_slots.back().get();
            }
            else
            {
                return nullptr;
            }
            ++m_inUse;
        }
        try
        {
            const std::shared_ptr<Lease> lease = std::allocate_shared<Lease>(
                SlotAllocator<Lease>(shared_from_this(), slot), slot);
            m_acquisitions.fetch_add(1U, std::memory_order_relaxed);
            return std::shared_ptr<GraphicsFrameContent>(lease, &slot->content);
        }
        catch (...)
        {
            release(slot);
            throw;
        }
    }

    /**
     * Returns content from @p pool, or a heap content when @p pool is null or
     * exhausted. Each heap fallback is counted in unpooledAllocations() and, for
     * an exhausted pool, in that pool's Stats::fallbacks.
     */
    [[nodiscard]] static std::shared_ptr<GraphicsFrameContent> acquire(GraphicsFrameContentPool* const pool)
    {
        if (pool != nullptr)
        {
            if (auto content = pool->tryAcquire()) return content;
            pool->m_fallbacks.fetch_add(1U, std::memory_order_relaxed);
        }
        unpooledCounter().fetch_add(1U, std::memory_order_relaxed);
        return std::make_shared<GraphicsFrameContent>();
    }

    [[nodiscard]] Stats stats() const
    {
        Stats result;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            result.capacity = m_capacity;
            result.createdSlots = m_slots.size();
            result.inUse = m_inUse;
        }
        result.acquisitions = m_acquisitions.load(std::memory_order_relaxed);
        result.fallbacks = m_fallbacks.load(std::memory_order_relaxed);
        return result;
    }

    /**
     * Heap contents handed out by acquire() because no pool was given or the pool
     * was exhausted. The counter is header-inline, so on Windows each binary
     * module that builds frames keeps its own count.
     */
    [[nodiscard]] static std::uint64_t unpooledAllocations() noexcept
    {
        return unpooledCounter().load(std::memory_order_relaxed);
    }

private:
    /** Room for the allocate_shared control block of a Lease on supported standard libraries. */
    static constexpr std::size_t kControlBlockBytes = 128U;

    struct Slot
    {
        GraphicsFrameContent content;
        alignas(std::max_align_t) unsigned char controlBlock[kControlBlockBytes];
        Slot* nextFree = nullptr;
    };

    /** Lives in the control block; resetting at the last reference drops every span the content held. */
    struct Lease
    {
        explicit Lease(Slot* const slotIn) noexcept
            : slot(slotIn)
        {
        }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        ~Lease() { slot->content.reset(); }

        Slot* slot;
    };

    /**
     * Places the control block in the slot and returns the slot to the pool only
     * when the control block is deallocated, so the slot storage is never reused
     * while the shared_ptr machinery still touches it.
     */
    template <typename T>
    struct SlotAllocator
    {
        using value_type = T;

        SlotAllocator(std::shared_ptr<GraphicsFrameContentPool> poolIn, Slot* const slotIn) noexcept
            : pool(std::move(poolIn))
            , slot(slotIn)
        {
        }

        template <typename U>
        SlotAllocator(const SlotAllocator<U>& other) noexcept
            : pool(other.pool)
            , slot(other.slot)
        {
        }

        [[nodiscard]] T* allocate(const std::size_t count)
        {
            if constexpr (sizeof(T) <= kControlBlockBytes && alignof(T) <= alignof(std::max_align_t))
            {
                if (count == 1U) return reinterpret_cast<T*>(slot->controlBlock);
            }
            return static_cast<T*>(::operator new(count * sizeof(T), std::align_val_t(alignof(T))));
        }

        void deallocate(T* const pointer, const std::size_t) noexcept
        {
            if (static_cast<void*>(pointer) != static_cast<void*>(slot->controlBlock))
            {
                ::operator delete(pointer, std::align_val_t(alignof(T)));
            }
            pool->release(slot);
        }

        template <typename U>
        bool operator==(const SlotAllocator<U>& other) const noexcept
        {
            return pool == other.pool && slot == other.slot;
        }

        template <typename U>
        bool operator!=(const SlotAllocator<U>& other) const noexcept
        {
            return !(*this == other);
        }

        std::shared_ptr<GraphicsFrameContentPool> pool;
        Slot* slot;
    };

    void release(Slot* const slot) noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        slot->nextFree = m_free;
        m_free = slot;
        --m_inUse;
    }

    [[nodiscard]] static std::atomic<std::uint64_t>& unpooledCounter() noexcept
    {
        static std::atomic<std::uint64_t> counter{0U};
        return counter;
    }

    mutable std::mutex m_mutex;
    std::vector<std::unique_ptr<Slot>> m_slots;
    Slot* m_free = nullptr;
    std::size_t m_capacity = 0;
    std::size_t m_inUse = 0;
    std::atomic<std::uint64_t> m_acquisitions{0U};
    std::atomic<std::uint64_t> m_fallbacks{0U};
};
} // namespace graphics_frame_detail
