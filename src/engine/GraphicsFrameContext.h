#pragma once

/**
 * @file GraphicsFrameContext.h
 * @brief Allocation policy for GraphicsFrame construction.
 *
 * A context decides where frame samples live. The Local context uses aligned
 * heap blocks and needs no GraphicsEngine instance; a GraphicsEngine backend
 * supplies a Managed context through the same type. Both hand out the same
 * GraphicsFrameBuilder and the same published GraphicsFrame.
 */

#include "engine/GraphicsAllocation.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

struct GraphicsAllocationSlice
{
    GraphicsAllocationRef backing;
    std::size_t offset = 0;
    std::size_t size = 0;
};

/** Allocation source behind a context. Implementations must be thread-safe. */
class GraphicsFrameAllocator
{
public:
    using ExternalAllocationFactory = GraphicsAllocation* (*)(void* state) noexcept;

    virtual ~GraphicsFrameAllocator() = default;
    /**
     * Returns a slice of a Writable backing with at least @p bytes aligned to @p alignment,
     * or the reason it cannot. The builder rejects unusable slices with Allocation.
     */
    [[nodiscard]] virtual GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t bytes,
                                                                         std::size_t alignment) noexcept = 0;
    /**
     * Admits external Adopted or Borrowed storage of @p bytes constructed by @p factory.
     * Local contexts construct the allocation directly; Managed contexts enforce admission
     * and track the allocation until its last reference is released.
     */
    [[nodiscard]] virtual GraphicsResult<GraphicsAllocationRef> admitExternal(
        GraphicsAllocationOrigin /*origin*/, std::size_t /*bytes*/, ExternalAllocationFactory factory,
        void* state) noexcept
    {
        if (factory == nullptr) return GraphicsFrameError::InvalidInput;
        GraphicsAllocation* allocation = factory(state);
        if (allocation == nullptr) return GraphicsFrameError::Allocation;
        return GraphicsAllocationRef::adoptNew(allocation);
    }

    /**
     * Admits an existing Published external allocation into this context's domain.
     * Local contexts return @p allocation directly; Managed contexts bind and charge it once.
     */
    [[nodiscard]] virtual GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationRef& allocation) noexcept
    {
        if (!allocation || !allocation->base() || allocation->capacity() == 0U
            || allocation->state() != GraphicsAllocationState::Published
            || (allocation->origin() != GraphicsAllocationOrigin::Adopted
                && allocation->origin() != GraphicsAllocationOrigin::Borrowed))
        {
            return GraphicsFrameError::InvalidInput;
        }
        return allocation;
    }

    [[nodiscard]] virtual bool isManaged() const noexcept { return false; }
    [[nodiscard]] virtual std::uint64_t domainId() const noexcept { return 0U; }

protected:
    [[nodiscard]] static bool tryInstallAdmission(const GraphicsAllocationRef& allocation,
                                                  GraphicsAllocationAdmission* const admission) noexcept
    {
        return allocation && allocation.mutableGet()->tryInstallAdmission(admission);
    }
};

class GraphicsFrameContext final
{
public:
    explicit GraphicsFrameContext(std::shared_ptr<GraphicsFrameAllocator> allocator) noexcept
        : m_allocator(std::move(allocator))
    {
    }

    /** Process-wide heap context; usable without a GraphicsEngine and from any thread. */
    [[nodiscard]] static GraphicsFrameContext& local() noexcept
    {
        static GraphicsFrameContext context(std::make_shared<LocalHeapAllocator>());
        return context;
    }

    [[nodiscard]] GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes,
                                                                 const std::size_t alignment) const noexcept
    {
        if (!m_allocator) return GraphicsFrameError::Disconnected;
        return m_allocator->allocate(bytes, alignment);
    }

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationOrigin origin, const std::size_t bytes,
        const GraphicsFrameAllocator::ExternalAllocationFactory factory, void* const state) const noexcept
    {
        if (!m_allocator) return GraphicsFrameError::Disconnected;
        return m_allocator->admitExternal(origin, bytes, factory, state);
    }

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationRef& allocation) const noexcept
    {
        if (!m_allocator) return GraphicsFrameError::Disconnected;
        return m_allocator->admitExternal(allocation);
    }

    [[nodiscard]] bool isManaged() const noexcept
    {
        return m_allocator && m_allocator->isManaged();
    }

    [[nodiscard]] std::uint64_t domainId() const noexcept
    {
        return m_allocator ? m_allocator->domainId() : 0U;
    }

private:
    class LocalHeapAllocator final : public GraphicsFrameAllocator
    {
    public:
        GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes,
                                                       const std::size_t alignment) noexcept override
        {
            if (alignment == 0 || (alignment & (alignment - 1U)) != 0U) return GraphicsFrameError::InvalidInput;
            auto* allocation = graphics_allocation_detail::HeapAllocation::create(bytes, alignment);
            if (allocation == nullptr) return GraphicsFrameError::Allocation;
            return GraphicsAllocationSlice{GraphicsAllocationRef::adoptNew(allocation), 0U, bytes};
        }
    };

    std::shared_ptr<GraphicsFrameAllocator> m_allocator;
};

class GraphicsFrameContextSource
{
public:
    virtual ~GraphicsFrameContextSource() = default;
    [[nodiscard]] virtual GraphicsResult<GraphicsFrameContext> beginFrame(std::size_t sampleBytes) noexcept = 0;
};

class GraphicsLocalFrameContextSource final : public GraphicsFrameContextSource
{
public:
    [[nodiscard]] GraphicsResult<GraphicsFrameContext> beginFrame(std::size_t) noexcept override
    {
        return GraphicsFrameContext::local();
    }
};
