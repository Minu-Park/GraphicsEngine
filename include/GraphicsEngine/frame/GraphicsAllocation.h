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
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

/** Typed reason a frame transaction step failed. */
enum class GraphicsFrameError : std::uint8_t
{
    NoError,
    /** Size, alignment, layout or resource relationships are invalid. */
    InvalidInput,
    /** The request exceeds a context or producer budget. */
    Capacity,
    /** The allocator refused the request or returned an unusable slice. */
    Allocation,
    /** The managed backend is gone. */
    Disconnected,
    /** A managed grant was reclaimed before use. */
    StaleGeneration,
    /** publish() was called while a write region was still open. */
    UnsealedWrite,
    /** No prepared backing class covers the requested size and alignment. */
    ClassNotPrepared,
    /** A fitting class is prepared, but no credit is currently available. */
    NoReadyCredit,
    /** Preparation of the requested class shape was refused by the host. */
    ClassRefused,
    /** The fixed buffer list itself exceeds the memory budget, before any buffer is allocated. */
    BufferListCapacity
};

namespace graphics_frame_detail
{
[[nodiscard]] constexpr const char* errorText(const GraphicsFrameError error) noexcept
{
    switch (error)
    {
    case GraphicsFrameError::NoError: break;
    case GraphicsFrameError::InvalidInput: return "The frame is not valid.";
    case GraphicsFrameError::Capacity: return "The frame is too large.";
    case GraphicsFrameError::Allocation: return "The memory for the frame could not be allocated.";
    case GraphicsFrameError::Disconnected: return "The owner of the frame memory is gone.";
    case GraphicsFrameError::StaleGeneration: return "The memory of the frame was taken back before it was used.";
    case GraphicsFrameError::UnsealedWrite: return "The frame was published while it was still being written.";
    case GraphicsFrameError::ClassNotPrepared: return "No frame memory of this size is prepared yet.";
    case GraphicsFrameError::NoReadyCredit: return "No frame memory is free.";
    case GraphicsFrameError::ClassRefused: return "Memory for frames of this size was refused.";
    case GraphicsFrameError::BufferListCapacity: return "The buffer list itself exceeds the memory budget.";
    }
    return "";
}
} // namespace graphics_frame_detail

/** A value, or the error that explains why there is none. */
template <typename T>
class GraphicsResult final
{
public:
    GraphicsResult(T value) : m_value(std::move(value)) {}
    GraphicsResult(const GraphicsFrameError error) noexcept : m_error(error) {}
    GraphicsResult(const GraphicsFrameError error, std::string reason) noexcept
        : m_error(error), m_reason(std::move(reason))
    {
    }

    [[nodiscard]] bool hasValue() const noexcept { return m_value.has_value(); }
    explicit operator bool() const noexcept { return hasValue(); }
    [[nodiscard]] GraphicsFrameError error() const noexcept { return m_error; }
    /** What went wrong, as text for a log. Empty when there is a value. */
    [[nodiscard]] std::string reason() const
    {
        return m_reason.empty() ? graphics_frame_detail::errorText(m_error) : m_reason;
    }
    /** Throws std::bad_optional_access after an error. */
    [[nodiscard]] T& value() & { return m_value.value(); }
    [[nodiscard]] const T& value() const& { return m_value.value(); }
    [[nodiscard]] T&& value() && { return std::move(m_value).value(); }

private:
    std::optional<T> m_value;
    GraphicsFrameError m_error = GraphicsFrameError::NoError;
    /** Empty when the text of the error says enough. */
    std::string m_reason;
};

namespace graphics_frame_detail
{
/** Opaque domain release binding attached at most once to an external allocation. */
struct GraphicsAllocationAdmission
{
    std::uint64_t domainId = 0;
    void (*release)(GraphicsAllocationAdmission*) noexcept = nullptr;
};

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

/** Write authority of an allocation; see GraphicsFrameAssembler. */
enum class GraphicsAllocationState : std::uint8_t
{
    Writable,
    Published
};

class GraphicsAllocationRef;
class GraphicsAllocationLifeRef;

/**
 * Reports whether one allocation object, in one life, is still alive, without keeping it alive. It exists for owners of a
 * cache keyed by allocation identity: the address of a destroyed allocation (or of a pooled wrapper that was reused) is no
 * identity, so such a cache holds a life and treats an expired life as an absent entry. The allocation never reads the life
 * except to expire it from its destructor. It is freed by the module that created it.
 */
class GraphicsAllocationLife final
{
public:
    [[nodiscard]] bool alive() const noexcept { return m_alive.load(std::memory_order_acquire); }

private:
    friend class GraphicsAllocation;
    friend class GraphicsAllocationLifeRef;

    GraphicsAllocationLife() noexcept = default;

    static void destroyThunk(GraphicsAllocationLife* const life) noexcept { delete life; }

    void release() noexcept
    {
        if (m_references.fetch_sub(1, std::memory_order_acq_rel) == 1) m_destroy(this);
    }

    std::atomic<std::uint32_t> m_references{1};
    std::atomic<bool> m_alive{true};
    void (*m_destroy)(GraphicsAllocationLife*) noexcept = &GraphicsAllocationLife::destroyThunk;
};

/** Counted handle of a GraphicsAllocationLife; copying costs one increment and never touches the allocation. */
class GraphicsAllocationLifeRef final
{
public:
    GraphicsAllocationLifeRef() noexcept = default;
    GraphicsAllocationLifeRef(const GraphicsAllocationLifeRef& other) noexcept : m_life(other.m_life)
    {
        if (m_life) m_life->m_references.fetch_add(1, std::memory_order_relaxed);
    }
    GraphicsAllocationLifeRef(GraphicsAllocationLifeRef&& other) noexcept : m_life(std::exchange(other.m_life, nullptr)) {}
    GraphicsAllocationLifeRef& operator=(GraphicsAllocationLifeRef other) noexcept
    {
        std::swap(m_life, other.m_life);
        return *this;
    }
    ~GraphicsAllocationLifeRef()
    {
        if (m_life) m_life->release();
    }

    /** False for an empty handle: nothing is known to be alive. */
    [[nodiscard]] bool alive() const noexcept { return m_life != nullptr && m_life->alive(); }
    explicit operator bool() const noexcept { return m_life != nullptr; }

private:
    friend class GraphicsAllocation;
    explicit GraphicsAllocationLifeRef(GraphicsAllocationLife* const life) noexcept : m_life(life) {}

    GraphicsAllocationLife* m_life = nullptr;
};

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
    /**
     * Live references to this allocation right now. A snapshot for ownership decisions such as "nobody but my cache
     * still uses this": it can only go down for a holder that is the sole owner of a reference it is looking at.
     */
    [[nodiscard]] std::uint32_t referenceCount() const noexcept { return m_references.load(std::memory_order_acquire); }
    /**
     * True when capacity() is the whole block this allocation is the single identity of, so charging it once
     * attributes the block. False for a span-only owner borrow: its capacity is just the borrowed span, other
     * spans of the same owner are separate allocations, and the rest of the owner's buffer is invisible.
     */
    [[nodiscard]] virtual bool attributesWholeBlock() const noexcept { return true; }
    /** True when this allocation belongs to a fixed capture buffer set that unbounded readers should detach. */
    [[nodiscard]] virtual bool isFixedBufferSet() const noexcept { return false; }
    /**
     * A handle that reports when this allocation object has been destroyed, without keeping it alive. Created on first use
     * (one small heap allocation, so not for a per-frame path). Call it only while holding a reference to the allocation.
     * An empty handle means the life could not be created.
     */
    [[nodiscard]] GraphicsAllocationLifeRef life() const noexcept
    {
        GraphicsAllocationLife* current = m_life.load(std::memory_order_acquire);
        if (current == nullptr)
        {
            auto* const fresh = new (std::nothrow) GraphicsAllocationLife();
            if (fresh == nullptr) return {};
            if (m_life.compare_exchange_strong(current, fresh, std::memory_order_acq_rel, std::memory_order_acquire))
            {
                current = fresh;
            }
            else
            {
                fresh->release(); // another thread installed one first
            }
        }
        current->m_references.fetch_add(1, std::memory_order_relaxed);
        return GraphicsAllocationLifeRef(current);
    }

    /** Non-zero managed backend domain owning this allocation, or 0 if unadmitted. */
    [[nodiscard]] std::uint64_t domainId() const noexcept
    {
        if (m_fixedDomainId != 0U) return m_fixedDomainId;
        const GraphicsAllocationAdmission* admission = m_admission.load(std::memory_order_acquire);
        return admission != nullptr ? admission->domainId : 0U;
    }

protected:
    GraphicsAllocation(std::byte* base, const std::size_t capacity, const GraphicsAllocationOrigin origin,
                       const std::uint32_t generation, const GraphicsAllocationState state,
                       const std::uint64_t fixedDomainId = 0U) noexcept
        : m_base(base)
        , m_capacity(capacity)
        , m_origin(origin)
        , m_generation(generation)
        , m_fixedDomainId(fixedDomainId)
        , m_state(state)
    {
    }
    virtual ~GraphicsAllocation()
    {
        expireLife();
    }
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

    /**
     * Seals a Writable subclass-managed backing as Published outside GraphicsFrameBuilder.
     * Precondition: the caller owns exclusive write authority for this allocation and
     * invokes it at most once per generation before reader publication.
     */
    void publishWritable() noexcept { publish(); }

    /**
     * Retains one additional reference only if at least one reference is still alive.
     * Precondition: caller synchronization prevents concurrent destroy() from freeing this
     * control block while tryRetain() executes.
     */
    [[nodiscard]] bool tryRetain() noexcept
    {
        std::uint32_t current = m_references.load(std::memory_order_acquire);
        while (current != 0U)
        {
            if (m_references.compare_exchange_weak(
                    current, current + 1U, std::memory_order_acq_rel, std::memory_order_acquire))
            {
                return true;
            }
        }
        return false;
    }

    /**
     * Returns true when exactly one reference is alive.
     * Precondition: the caller holds that reference, and no other thread can copy it concurrently.
     */
    [[nodiscard]] bool hasSoleReference() const noexcept
    {
        return m_references.load(std::memory_order_acquire) == 1U;
    }

    [[nodiscard]] std::byte* writableBase() const noexcept
    {
        return m_state.load(std::memory_order_acquire) == GraphicsAllocationState::Writable ? m_base : nullptr;
    }

private:
    friend class GraphicsAllocationRef;
    friend class GraphicsFrameAllocator;
    friend class GraphicsFrameAssembler;

    bool tryInstallAdmission(GraphicsAllocationAdmission* const admission) noexcept
    {
        if (m_fixedDomainId != 0U || admission == nullptr) return false;
        GraphicsAllocationAdmission* expected = nullptr;
        return m_admission.compare_exchange_strong(
            expected, admission, std::memory_order_acq_rel, std::memory_order_acquire);
    }

    /**
     * Claims the admission slot with @p pending, a caller-owned marker that is never freed while
     * claims exist and has domainId 0 and no release hook, so readers keep seeing an unadmitted
     * allocation. Fails when the allocation has a fixed domain or an admission or claim is present.
     */
    bool tryClaimAdmission(GraphicsAllocationAdmission* const pending) noexcept
    {
        if (m_fixedDomainId != 0U || pending == nullptr) return false;
        GraphicsAllocationAdmission* expected = nullptr;
        return m_admission.compare_exchange_strong(
            expected, pending, std::memory_order_acq_rel, std::memory_order_acquire);
    }

    /** Replaces this thread's claim by the real admission; the claim makes the swap exclusive. */
    void completeAdmissionClaim(GraphicsAllocationAdmission* const pending,
                                GraphicsAllocationAdmission* const admission) noexcept
    {
        GraphicsAllocationAdmission* expected = pending;
        const bool swapped = m_admission.compare_exchange_strong(
            expected, admission, std::memory_order_acq_rel, std::memory_order_acquire);
        static_cast<void>(swapped);
    }

    /** Gives a claim back so the allocation is unadmitted again. */
    void abandonAdmissionClaim(GraphicsAllocationAdmission* const pending) noexcept
    {
        GraphicsAllocationAdmission* expected = pending;
        const bool swapped = m_admission.compare_exchange_strong(
            expected, nullptr, std::memory_order_acq_rel, std::memory_order_acquire);
        static_cast<void>(swapped);
    }

    void retain() noexcept { m_references.fetch_add(1, std::memory_order_relaxed); }
    void release() noexcept
    {
        if (m_references.fetch_sub(1, std::memory_order_acq_rel) == 1)
        {
            // The last holder is gone: this life ended even if the block is kept idle and regranted instead of freed.
            expireLife();
            // The release callback may credit physical footprint. Move the record
            // out before destruction and run it only after storage has been freed.
            auto* admission = m_admission.load(std::memory_order_acquire);
            if (admission) m_admission.store(nullptr, std::memory_order_release);
            destroy();
            if (admission && admission->release) admission->release(admission);
        }
    }
    void expireLife() noexcept
    {
        if (m_life.load(std::memory_order_acquire) == nullptr) return;
        if (GraphicsAllocationLife* const life = m_life.exchange(nullptr, std::memory_order_acq_rel))
        {
            life->m_alive.store(false, std::memory_order_release);
            life->release();
        }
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
    std::uint64_t m_fixedDomainId = 0;
    std::atomic<std::uint32_t> m_references{1};
    std::atomic<GraphicsAllocationState> m_state{GraphicsAllocationState::Writable};
    std::atomic<GraphicsAllocationAdmission*> m_admission{nullptr};
    mutable std::atomic<GraphicsAllocationLife*> m_life{nullptr};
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
    friend class GraphicsFrameAllocator;
    friend class GraphicsFrameAssembler;
    [[nodiscard]] GraphicsAllocation* mutableGet() const noexcept { return m_allocation; }

    GraphicsAllocation* m_allocation = nullptr;
};

class GraphicsExternalBacking;

[[nodiscard]] inline GraphicsResult<GraphicsExternalBacking> makeGraphicsExternalBacking(
    std::shared_ptr<const void> lifetimeOwner, const std::byte* base,
    std::size_t actualCapacityBytes, std::size_t alignment) noexcept;

/** Opaque, copyable identity token for one immutable external backing block. */
class GraphicsExternalBacking final
{
public:
    GraphicsExternalBacking() noexcept = default;
    GraphicsExternalBacking(const GraphicsExternalBacking&) noexcept = default;
    GraphicsExternalBacking& operator=(const GraphicsExternalBacking&) noexcept = default;
    GraphicsExternalBacking(GraphicsExternalBacking&&) noexcept = default;
    GraphicsExternalBacking& operator=(GraphicsExternalBacking&&) noexcept = default;

    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(m_allocation); }
    friend bool operator==(const GraphicsExternalBacking& lhs, const GraphicsExternalBacking& rhs) noexcept
    {
        return lhs.m_allocation == rhs.m_allocation;
    }
    friend bool operator!=(const GraphicsExternalBacking& lhs, const GraphicsExternalBacking& rhs) noexcept
    {
        return !(lhs == rhs);
    }

private:
    friend class GraphicsFrameAssembler;
    friend GraphicsResult<GraphicsExternalBacking> makeGraphicsExternalBacking(
        std::shared_ptr<const void> lifetimeOwner, const std::byte* base,
        std::size_t actualCapacityBytes, std::size_t alignment) noexcept;

    explicit GraphicsExternalBacking(GraphicsAllocationRef allocation) noexcept
        : m_allocation(std::move(allocation))
    {
    }

    GraphicsAllocationRef m_allocation;
};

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
    /** @p wholeBlock is true only for a canonical GraphicsExternalBacking, whose capacity is the whole owner block. */
    [[nodiscard]] static GraphicsAllocation* create(std::shared_ptr<const void> owner, const void* data,
                                                    const std::size_t bytes, const bool wholeBlock = false) noexcept
    {
        return new (std::nothrow) OwnerAllocation(std::move(owner), data, bytes, wholeBlock);
    }

    [[nodiscard]] bool attributesWholeBlock() const noexcept override { return m_wholeBlock; }

private:
    OwnerAllocation(std::shared_ptr<const void> owner, const void* data, const std::size_t bytes,
                    const bool wholeBlock) noexcept
        : GraphicsAllocation(const_cast<std::byte*>(static_cast<const std::byte*>(data)), bytes,
                             GraphicsAllocationOrigin::Borrowed, 0, GraphicsAllocationState::Published)
        , m_owner(std::move(owner))
        , m_wholeBlock(wholeBlock)
    {
    }
    void destroy() noexcept override { delete this; }

    std::shared_ptr<const void> m_owner;
    bool m_wholeBlock;
};

/** Creates an immutable, already-Published external backing token over one bounded block. */
[[nodiscard]] inline GraphicsResult<GraphicsExternalBacking> makeGraphicsExternalBacking(
    std::shared_ptr<const void> lifetimeOwner, const std::byte* const base,
    const std::size_t actualCapacityBytes, const std::size_t alignment) noexcept
{
    if (!lifetimeOwner || base == nullptr || actualCapacityBytes == 0U
        || alignment == 0U || (alignment & (alignment - 1U)) != 0U)
    {
        return GraphicsFrameError::InvalidInput;
    }
    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(base);
    if (address % alignment != 0U
        || actualCapacityBytes > (std::numeric_limits<std::uintptr_t>::max)() - address)
    {
        return GraphicsFrameError::InvalidInput;
    }
    GraphicsAllocation* allocation = OwnerAllocation::create(
        std::move(lifetimeOwner), base, actualCapacityBytes, true);
    if (allocation == nullptr) return GraphicsFrameError::Allocation;
    return GraphicsExternalBacking(GraphicsAllocationRef::adoptNew(allocation));
}
} // namespace graphics_frame_detail
