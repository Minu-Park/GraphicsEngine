#pragma once

/**
 * @file GraphicsFrameContext.h
 * @brief Allocation policy for GraphicsFrame construction.
 *
 * A context decides where frame samples live. The Local context uses aligned
 * heap blocks and needs no GraphicsEngine instance; a GraphicsEngine backend
 * supplies a Managed context through the same type. Both hand out the same
 * GraphicsFrameBuilder and the same published GraphicsFrame.
 *
 * A context may also carry the GraphicsFrameContentPool of its source. Builders
 * on that context take their frame content from the pool; a context without a
 * pool, or with an exhausted one, takes the counted heap fallback.
 */

#include "GraphicsAllocation.h"
#include "GraphicsFrameContentPool.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace graphics_frame_detail
{
struct GraphicsAllocationSlice
{
    GraphicsAllocationRef backing;
    std::size_t offset = 0;
    std::size_t size = 0;
};

/** What frame import does with one existing backing; see importGraphicsFrame(). */
enum class GraphicsImportAction : std::uint8_t
{
    /** Already usable by the context as it is: no copy and no new charge. */
    Admitted,
    /** Safe to bind into the context's domain in place: charged once, bytes untouched. */
    Rebind,
    /** Must be copied into context storage for the recorded GraphicsMaterializeReason. */
    Materialize,
    /** Not importable at all (for example still Writable): the import fails with InvalidInput. */
    Invalid
};

/** Why a backing is copied instead of bound or reused; always recorded with the copy. */
enum class GraphicsMaterializeReason : std::uint8_t
{
    NotCopied,
    /** Ownership: the backing is already bound to another engine domain and cannot be shared. */
    ForeignDomain,
    /** Shareability: the context needs shareable mapping-backed storage and the backing is not. */
    NotShareable,
    /** Ownership: the caller declared that a Borrowed backing must not be retained (GraphicsImportOptions). */
    DetachRequested,
    /**
     * Ownership: a span-only owner borrow. Its capacity is only the borrowed span, so re-binding would charge
     * each span of one owner separately and never the rest of the owner's buffer; only a canonical
     * GraphicsExternalBacking, one identity per block, is re-bound.
     */
    UnattributedBorrow
};

inline constexpr std::size_t kGraphicsMaterializeReasonCount = 5U;

struct GraphicsImportDecision
{
    GraphicsImportAction action = GraphicsImportAction::Invalid;
    GraphicsMaterializeReason reason = GraphicsMaterializeReason::NotCopied;
};

/**
 * Bound on distinct backings one frame import handles, so its bookkeeping lives on the stack and the
 * already-admitted and re-bind paths allocate nothing for it. A frame with more distinct backings is
 * refused with GraphicsFrameError::Capacity before anything is acquired.
 */
inline constexpr std::size_t kGraphicsImportMaxBackings = 256U;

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

    /**
     * Classifies one existing Published backing for frame import (lock-free, allocation-free).
     * A context without an admission domain accepts every Published backing as it is.
     */
    [[nodiscard]] virtual GraphicsImportDecision classifyImport(const GraphicsAllocation& allocation) const noexcept
    {
        return {allocation.state() == GraphicsAllocationState::Published ? GraphicsImportAction::Admitted
                                                                       : GraphicsImportAction::Invalid,
                GraphicsMaterializeReason::NotCopied};
    }

    /**
     * Binds every backing of @p allocations (all classified GraphicsImportAction::Rebind) into this
     * context's domain, or none of them: capacity for the whole set is checked once and a failure leaves
     * nothing admitted and nothing charged. Returns the bytes newly charged. Contexts without an
     * admission domain classify nothing as Rebind and accept only an empty set.
     */
    [[nodiscard]] virtual GraphicsResult<std::size_t> rebindExternal(
        const GraphicsAllocationRef* const* /*allocations*/, const std::size_t count) noexcept
    {
        if (count != 0U) return GraphicsFrameError::InvalidInput;
        return std::size_t{0};
    }

    /** False once the context's producer or backend is gone; Local contexts are always connected. */
    [[nodiscard]] virtual bool isConnected() const noexcept { return true; }

    [[nodiscard]] virtual bool isManaged() const noexcept { return false; }
    [[nodiscard]] virtual std::uint64_t domainId() const noexcept { return 0U; }

protected:
    [[nodiscard]] static bool tryInstallAdmission(const GraphicsAllocationRef& allocation,
                                                  GraphicsAllocationAdmission* const admission) noexcept
    {
        return allocation && allocation.mutableGet()->tryInstallAdmission(admission);
    }

    /** Atomic multi-allocation admission steps; see GraphicsAllocation::tryClaimAdmission(). */
    [[nodiscard]] static bool tryClaimAdmission(const GraphicsAllocationRef& allocation,
                                                GraphicsAllocationAdmission* const pending) noexcept
    {
        return allocation && allocation.mutableGet()->tryClaimAdmission(pending);
    }
    static void completeAdmissionClaim(const GraphicsAllocationRef& allocation,
                                       GraphicsAllocationAdmission* const pending,
                                       GraphicsAllocationAdmission* const admission) noexcept
    {
        if (allocation) allocation.mutableGet()->completeAdmissionClaim(pending, admission);
    }
    static void abandonAdmissionClaim(const GraphicsAllocationRef& allocation,
                                      GraphicsAllocationAdmission* const pending) noexcept
    {
        if (allocation) allocation.mutableGet()->abandonAdmissionClaim(pending);
    }
};

class GraphicsFrameContext final
{
public:
    /** Slot bound of the content pools owned by the Local context and by Local context sources. */
    static constexpr std::size_t kLocalContentPoolCapacity = 8U;

    explicit GraphicsFrameContext(std::shared_ptr<GraphicsFrameAllocator> allocator,
                                  std::shared_ptr<GraphicsFrameContentPool> contentPool = nullptr) noexcept
        : m_allocator(std::move(allocator))
        , m_contentPool(std::move(contentPool))
    {
    }

    /** Process-wide heap context with a small content pool; usable without a GraphicsEngine and from any thread. */
    [[nodiscard]] static GraphicsFrameContext& local() noexcept
    {
        static GraphicsFrameContext context(std::make_shared<LocalHeapAllocator>(),
                                            GraphicsFrameContentPool::create(kLocalContentPoolCapacity));
        return context;
    }

    /** The same allocation policy with @p contentPool as the content source of its builders. */
    [[nodiscard]] GraphicsFrameContext withContentPool(
        std::shared_ptr<GraphicsFrameContentPool> contentPool) const noexcept
    {
        return GraphicsFrameContext(m_allocator, std::move(contentPool));
    }

    /** Pool that builders on this context take content from; null makes every content a counted heap fallback. */
    [[nodiscard]] const std::shared_ptr<GraphicsFrameContentPool>& contentPool() const noexcept
    {
        return m_contentPool;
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

    [[nodiscard]] GraphicsImportDecision classifyImport(const GraphicsAllocation& allocation) const noexcept
    {
        return m_allocator ? m_allocator->classifyImport(allocation) : GraphicsImportDecision{};
    }

    [[nodiscard]] GraphicsResult<std::size_t> rebindExternal(
        const GraphicsAllocationRef* const* allocations, const std::size_t count) const noexcept
    {
        if (!m_allocator) return GraphicsFrameError::Disconnected;
        return m_allocator->rebindExternal(allocations, count);
    }

    /** False for a context without an allocator and for one whose producer or backend is gone. */
    [[nodiscard]] bool isConnected() const noexcept
    {
        return m_allocator && m_allocator->isConnected();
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
            auto* allocation = HeapAllocation::create(bytes, alignment);
            if (allocation == nullptr) return GraphicsFrameError::Allocation;
            return GraphicsAllocationSlice{GraphicsAllocationRef::adoptNew(allocation), 0U, bytes};
        }
    };

    std::shared_ptr<GraphicsFrameAllocator> m_allocator;
    std::shared_ptr<GraphicsFrameContentPool> m_contentPool;
};

struct GraphicsFrameContextAccess;
} // namespace graphics_frame_detail

/**
 * Memory for frames, supplied by a host. A producer passes it to GraphicsFrameBuilder,
 * which asks once for each frame unless the source allows more.
 */
class GraphicsFrameContextSource
{
public:
    virtual ~GraphicsFrameContextSource() = default;

private:
    friend struct graphics_frame_detail::GraphicsFrameContextAccess;

    /** Memory for one frame whose samples need @p sampleBytes. */
    [[nodiscard]] virtual GraphicsResult<graphics_frame_detail::GraphicsFrameContext> beginFrame(std::size_t sampleBytes) noexcept = 0;
    /**
     * Memory for one frame that cannot stay in a fixed buffer (conversion, misalignment, or
     * additional resources exceeding the free bytes). Defaults to ordinary local frame memory.
     */
    [[nodiscard]] virtual GraphicsResult<graphics_frame_detail::GraphicsFrameContext> beginFallbackFrame(
        std::size_t /*sampleBytes*/) noexcept
    {
        return graphics_frame_detail::GraphicsFrameContext::local().withContentPool(contentPool());
    }
    /**
     * Memory for samples that were added after the producer began to write. A host whose memory is reserved once for
     * each frame refuses it, which is the default.
     */
    [[nodiscard]] virtual GraphicsResult<graphics_frame_detail::GraphicsFrameContext> beginMoreMemory(
        std::size_t /*sampleBytes*/) noexcept
    {
        return GraphicsFrameError::InvalidInput;
    }
    /**
     * Learns the first error of a builder as soon as it happens. A source for producers that cannot check for errors
     * may throw; the exception leaves the function of the builder that failed.
     */
    virtual void onFrameError(GraphicsFrameError /*error*/, const std::string& /*reason*/) {}
    /**
     * Pool for the content of a frame that is described before beginFrame() is called. A
     * source that lets more than a few frames exist at once returns its own.
     */
    [[nodiscard]] virtual std::shared_ptr<graphics_frame_detail::GraphicsFrameContentPool> contentPool() const noexcept
    {
        return graphics_frame_detail::GraphicsFrameContext::local().contentPool();
    }
    /**
     * Nonzero when this source already owns one fixed writable buffer of that byte size, so
     * GraphicsFrameBuilder binds it at construction without an explicit reserve() call.
     */
    [[nodiscard]] virtual std::size_t fixedBufferBytes() const noexcept { return 0U; }
};

namespace graphics_frame_detail
{
/** The only caller of a frame source: GraphicsFrameBuilder and GraphicsEngine code. */
struct GraphicsFrameContextAccess final
{
    [[nodiscard]] static GraphicsResult<GraphicsFrameContext> beginFrame(
        GraphicsFrameContextSource& source, const std::size_t sampleBytes) noexcept
    {
        return source.beginFrame(sampleBytes);
    }
    [[nodiscard]] static GraphicsResult<GraphicsFrameContext> beginFallbackFrame(
        GraphicsFrameContextSource& source, const std::size_t sampleBytes) noexcept
    {
        return source.beginFallbackFrame(sampleBytes);
    }
    [[nodiscard]] static GraphicsResult<GraphicsFrameContext> beginMoreMemory(
        GraphicsFrameContextSource& source, const std::size_t sampleBytes) noexcept
    {
        return source.beginMoreMemory(sampleBytes);
    }
    static void reportError(GraphicsFrameContextSource& source, const GraphicsFrameError error,
                            const std::string& reason)
    {
        source.onFrameError(error, reason);
    }
    [[nodiscard]] static std::shared_ptr<GraphicsFrameContentPool> contentPool(
        const GraphicsFrameContextSource& source) noexcept
    {
        return source.contentPool();
    }
    [[nodiscard]] static std::size_t fixedBufferBytes(const GraphicsFrameContextSource& source) noexcept
    {
        return source.fixedBufferBytes();
    }
};
} // namespace graphics_frame_detail

/** Local heap contexts sharing one content pool owned by this source. */
class GraphicsLocalFrameContextSource final : public GraphicsFrameContextSource
{
public:
    explicit GraphicsLocalFrameContextSource(
        const std::size_t contentPoolCapacity = graphics_frame_detail::GraphicsFrameContext::kLocalContentPoolCapacity)
        : m_context(graphics_frame_detail::GraphicsFrameContext::local().withContentPool(
              graphics_frame_detail::GraphicsFrameContentPool::create(contentPoolCapacity)))
    {
    }

    /** Slot use and counted heap fallbacks of this source's content pool. */
    [[nodiscard]] graphics_frame_detail::GraphicsFrameContentPool::Stats contentPoolStats() const
    {
        return m_context.contentPool()->stats();
    }

private:
    [[nodiscard]] GraphicsResult<graphics_frame_detail::GraphicsFrameContext> beginFrame(std::size_t) noexcept override
    {
        return m_context;
    }

    [[nodiscard]] std::shared_ptr<graphics_frame_detail::GraphicsFrameContentPool> contentPool() const noexcept override
    {
        return m_context.contentPool();
    }

    graphics_frame_detail::GraphicsFrameContext m_context;
};
