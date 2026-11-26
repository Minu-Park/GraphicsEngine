#pragma once

/**
 * @file GraphicsAllocation.h
 * @brief Reference-counted backing storage for GraphicsFrame samples.
 *
 * An allocation is the unit of identity and accounting: every span of a
 * published frame references exactly one allocation, and accounting counts
 * each live allocation once, however many spans, frames or revisions share it.
 * Identity is the control block's address plus its generation, so it is unique
 * among live allocations across every module of the process without a shared
 * counter (header-only code gets one static per module on Windows).
 *
 * An allocation is destroyed by the module that created it, through its own
 * virtual destroy(), so heap and adopted storage are released with the
 * allocator that produced them.
 */

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

enum class GraphicsAllocationOrigin : std::uint8_t
{
    /** Aligned heap block owned by the Local context. */
    LocalHeap,
    /** Block granted by a GraphicsEngine backend allocator. */
    Managed,
    /** Producer storage whose ownership moved into the frame. */
    Adopted,
    /** Immutable producer storage referenced through its owner. */
    Borrowed
};

/** Write authority of an allocation; see GraphicsFrameBuilder. */
enum class GraphicsAllocationState : std::uint8_t
{
    Writable,
    Published
};

class GraphicsAllocationRef;

class GraphicsAllocation
{
public:
    GraphicsAllocation(const GraphicsAllocation&) = delete;
    GraphicsAllocation& operator=(const GraphicsAllocation&) = delete;

    /** Read-only base address; write access exists only through a write region. */
    [[nodiscard]] const std::byte* base() const noexcept { return m_base; }
    /** Backing bytes this allocation keeps alive, counted once by accounting. */
    [[nodiscard]] std::size_t capacity() const noexcept { return m_capacity; }
    [[nodiscard]] GraphicsAllocationOrigin origin() const noexcept { return m_origin; }
    /** Distinguishes a regranted managed block from its earlier grant. */
    [[nodiscard]] std::uint32_t generation() const noexcept { return m_generation; }
    [[nodiscard]] GraphicsAllocationState state() const noexcept
    {
        return m_state.load(std::memory_order_acquire);
    }

protected:
    GraphicsAllocation(std::byte* base, const std::size_t capacity, const GraphicsAllocationOrigin origin,
                       const std::uint32_t generation, const GraphicsAllocationState state) noexcept
        : m_base(base), m_capacity(capacity), m_origin(origin), m_generation(generation), m_state(state)
    {
    }
    virtual ~GraphicsAllocation() = default;
    /** Releases the storage and this control block in the creating module. */
    virtual void destroy() noexcept = 0;
    /** Optional hook invoked once when transitioning from Writable to Published. */
    virtual void onPublish() noexcept {}

    /** Resets an idle pooled allocation for regranting after its last reference dropped. */
    void resetForRegrant(const std::uint32_t nextGeneration) noexcept
    {
        m_generation = nextGeneration;
        m_state.store(GraphicsAllocationState::Writable, std::memory_order_relaxed);
        m_references.store(1U, std::memory_order_release);
    }

    [[nodiscard]] std::byte* writableBase() const noexcept { return m_base; }

private:
    friend class GraphicsAllocationRef;
    friend class GraphicsFrameBuilder;

    void retain() noexcept { m_references.fetch_add(1, std::memory_order_relaxed); }
    void release() noexcept
    {
        if (m_references.fetch_sub(1, std::memory_order_acq_rel) == 1) destroy();
    }
    void publish() noexcept
    {
        if (m_state.exchange(GraphicsAllocationState::Published, std::memory_order_acq_rel)
            == GraphicsAllocationState::Writable)
        {
            onPublish();
        }
    }

    std::byte* m_base = nullptr;
    std::size_t m_capacity = 0;
    GraphicsAllocationOrigin m_origin = GraphicsAllocationOrigin::LocalHeap;
    std::uint32_t m_generation = 0;
    std::atomic<std::uint32_t> m_references{1};
    std::atomic<GraphicsAllocationState> m_state{GraphicsAllocationState::Writable};
};

/** Intrusive shared handle; copying costs one relaxed increment and never touches samples. */
class GraphicsAllocationRef
{
public:
    GraphicsAllocationRef() noexcept = default;
    GraphicsAllocationRef(const GraphicsAllocationRef& other) noexcept : m_allocation(other.m_allocation)
    {
        if (m_allocation) m_allocation->retain();
    }
    GraphicsAllocationRef(GraphicsAllocationRef&& other) noexcept
        : m_allocation(std::exchange(other.m_allocation, nullptr))
    {
    }
    GraphicsAllocationRef& operator=(GraphicsAllocationRef other) noexcept
    {
        std::swap(m_allocation, other.m_allocation);
        return *this;
    }
    ~GraphicsAllocationRef()
    {
        if (m_allocation) m_allocation->release();
    }

    /** Takes over the creation reference of a freshly constructed allocation. */
    [[nodiscard]] static GraphicsAllocationRef adoptNew(GraphicsAllocation* allocation) noexcept
    {
        GraphicsAllocationRef result;
        result.m_allocation = allocation;
        return result;
    }

    [[nodiscard]] const GraphicsAllocation* get() const noexcept { return m_allocation; }
    [[nodiscard]] const GraphicsAllocation* operator->() const noexcept { return m_allocation; }
    explicit operator bool() const noexcept { return m_allocation != nullptr; }
    friend bool operator==(const GraphicsAllocationRef& lhs, const GraphicsAllocationRef& rhs) noexcept
    {
        return lhs.m_allocation == rhs.m_allocation;
    }
    friend bool operator!=(const GraphicsAllocationRef& lhs, const GraphicsAllocationRef& rhs) noexcept
    {
        return !(lhs == rhs);
    }

private:
    friend class GraphicsFrameBuilder;
    [[nodiscard]] GraphicsAllocation* mutableGet() const noexcept { return m_allocation; }

    GraphicsAllocation* m_allocation = nullptr;
};

namespace graphics_allocation_detail {

[[nodiscard]] constexpr std::size_t roundUp(const std::size_t value, const std::size_t alignment) noexcept
{
    return (value + alignment - 1U) / alignment * alignment;
}

/** One heap block holding the control block followed by the aligned samples. */
class HeapAllocation final : public GraphicsAllocation
{
public:
    /** Returns null when the request overflows or the heap refuses it. */
    [[nodiscard]] static GraphicsAllocation* create(const std::size_t bytes, std::size_t alignment) noexcept
    {
        if (alignment < alignof(HeapAllocation)) alignment = alignof(HeapAllocation);
        if ((alignment & (alignment - 1U)) != 0U) return nullptr;
        const std::size_t header = roundUp(sizeof(HeapAllocation), alignment);
        if (bytes > static_cast<std::size_t>(-1) - header) return nullptr;
        void* raw = ::operator new(header + bytes, std::align_val_t(alignment), std::nothrow);
        if (raw == nullptr) return nullptr;
        auto* data = static_cast<std::byte*>(raw) + header;
        return ::new (raw) HeapAllocation(data, bytes, alignment);
    }

private:
    HeapAllocation(std::byte* data, const std::size_t bytes, const std::size_t alignment) noexcept
        : GraphicsAllocation(data, bytes, GraphicsAllocationOrigin::LocalHeap, 0,
                             GraphicsAllocationState::Writable)
        , m_alignment(alignment)
    {
    }
    void destroy() noexcept override
    {
        const std::size_t alignment = m_alignment;
        this->~HeapAllocation();
        ::operator delete(static_cast<void*>(this), std::align_val_t(alignment));
    }

    std::size_t m_alignment;
};

/** Holds the adopted vector so it is constructed before the allocation base reads it. */
template <typename T>
struct VectorStorage
{
    std::vector<T> values;
};

/** Takes ownership of a producer vector without copying its samples. */
template <typename T>
class VectorAllocation final : private VectorStorage<T>, public GraphicsAllocation
{
public:
    static_assert(std::is_trivially_copyable_v<T>, "frame samples must be trivially copyable");

    [[nodiscard]] static GraphicsAllocation* create(std::vector<T>&& values) noexcept
    {
        return new (std::nothrow) VectorAllocation(std::move(values));
    }

private:
    explicit VectorAllocation(std::vector<T>&& values) noexcept
        : VectorStorage<T>{std::move(values)}
        , GraphicsAllocation(reinterpret_cast<std::byte*>(this->values.data()),
                             this->values.capacity() * sizeof(T), GraphicsAllocationOrigin::Adopted, 0,
                             GraphicsAllocationState::Published)
    {
    }
    void destroy() noexcept override { delete this; }
};

/** References immutable producer storage through its shared owner. */
class OwnerAllocation final : public GraphicsAllocation
{
public:
    [[nodiscard]] static GraphicsAllocation* create(std::shared_ptr<const void> owner, const void* data,
                                                    const std::size_t bytes) noexcept
    {
        return new (std::nothrow) OwnerAllocation(std::move(owner), data, bytes);
    }

private:
    OwnerAllocation(std::shared_ptr<const void> owner, const void* data, const std::size_t bytes) noexcept
        : GraphicsAllocation(const_cast<std::byte*>(static_cast<const std::byte*>(data)), bytes,
                             GraphicsAllocationOrigin::Borrowed, 0, GraphicsAllocationState::Published)
        , m_owner(std::move(owner))
    {
    }
    void destroy() noexcept override { delete this; }

    std::shared_ptr<const void> m_owner;
};

} // namespace graphics_allocation_detail
