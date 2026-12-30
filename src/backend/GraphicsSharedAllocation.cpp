#include "backend/GraphicsFramePlaneTestProbe.h"
#include "backend/GraphicsSharedAllocation.h"
#include "engine/GraphicsFrameInternals.h"

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
#include "backend/GraphicsEngineTestHooks.h"
#include <atomic>
#endif

#include <algorithm>
#include <mutex>
#include <new>
#include <utility>

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
namespace {
std::atomic<std::size_t> gFailSharedPayloadBytes{0U};
using SharedFailureKind = graphics_backend_testing::ScopedSharedClassFailure::Kind;
std::atomic<SharedFailureKind> gFailSharedKind{SharedFailureKind::Allocation};
std::atomic<std::size_t> gFailMapPayloadBytes{0U};
std::atomic<std::size_t> gFailMapNth{0U};
std::atomic<std::size_t> gFailMapCalls{0U};
[[nodiscard]] bool shouldFailMapBackingForTest(const std::size_t payloadBytes) noexcept
{
    if (payloadBytes == 0U || payloadBytes != gFailMapPayloadBytes.load()) return false;
    const std::size_t nth = gFailMapNth.load();
    if (nth == 0U) return false;
    return gFailMapCalls.fetch_add(1U) + 1U == nth;
}
}
namespace graphics_backend_testing {
ScopedSharedClassFailure::ScopedSharedClassFailure(const std::size_t payloadBytes, const Kind kind) noexcept
    : m_previous(gFailSharedPayloadBytes.exchange(payloadBytes)), m_previousKind(gFailSharedKind.exchange(kind))
{
}
ScopedSharedClassFailure::~ScopedSharedClassFailure()
{
    gFailSharedKind.store(m_previousKind);
    gFailSharedPayloadBytes.store(m_previous);
}
ScopedMapBackingFailure::ScopedMapBackingFailure(const std::size_t payloadBytes, const std::size_t nthCall) noexcept
    : m_previousPayloadBytes(gFailMapPayloadBytes.exchange(payloadBytes)), m_previousNthCall(gFailMapNth.exchange(nthCall))
{
    gFailMapCalls.store(0U);
}
ScopedMapBackingFailure::~ScopedMapBackingFailure()
{
    gFailMapNth.store(m_previousNthCall);
    gFailMapPayloadBytes.store(m_previousPayloadBytes);
    gFailMapCalls.store(0U);
}
} // namespace graphics_backend_testing
#endif

namespace graphics_backend_detail {
bool forcedBackingStoreFailure(const std::size_t payloadBytes) noexcept
{
#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
    return payloadBytes != 0U && payloadBytes == gFailSharedPayloadBytes.load()
        && gFailSharedKind.load() == SharedFailureKind::BackingStoreCapacity;
#else
    (void)payloadBytes;
    return false;
#endif
}
} // namespace graphics_backend_detail

namespace {

// The only fixed bound is what the platform can express: the mapping size travels as std::ptrdiff_t
// and is cast to size_t, so it follows the pointer width (2 GiB - 1 on 32-bit builds).
// Everything else is bounded by the arena budget and by what the OS mapping provides.
constexpr std::size_t kMaxMappableBytes = static_cast<std::size_t>((std::numeric_limits<std::ptrdiff_t>::max)());

[[nodiscard]] constexpr bool isPowerOfTwo(const std::size_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

[[nodiscard]] constexpr std::size_t computePayloadOffset(const std::size_t alignment) noexcept
{
    const std::size_t effectiveAlign =
        alignment > GraphicsSharedAllocation::kHeaderAlignment
            ? alignment
            : GraphicsSharedAllocation::kHeaderAlignment;
    return graphics_frame_detail::roundUp(
        sizeof(GraphicsSharedAllocation::SharedHeader), effectiveAlign);
}

} // namespace

bool GraphicsSharedAllocation::canAllocateSize(const std::size_t bytes, const std::size_t alignment) noexcept
{
    if (bytes == 0U || !isPowerOfTwo(alignment)) return false;
    const std::size_t payloadOffset = computePayloadOffset(alignment);
    return payloadOffset < kMaxMappableBytes && bytes <= kMaxMappableBytes - payloadOffset;
}

std::size_t GraphicsSharedAllocation::mappingSize(const std::size_t bytes, const std::size_t alignment) noexcept
{
    return canAllocateSize(bytes, alignment) ? computePayloadOffset(alignment) + bytes : 0U;
}

GraphicsSharedAllocation* GraphicsSharedAllocation::createForArena(
    std::weak_ptr<graphics_backend_detail::ManagedArena> arena,
    const std::uint64_t domainId,
    const std::uint64_t producerId,
    const std::size_t bytes,
    const std::size_t alignment,
    const std::uint32_t generation,
    const std::thread::id reserveThread,
    Ipc::SharedRegion::CreateFailure* const commitmentFailure, bool* const platformFailure)
{
    if (generation == 0U || !canAllocateSize(bytes, alignment)) return nullptr;
    const std::size_t payloadOffset = computePayloadOffset(alignment);
    const std::size_t totalBytes = payloadOffset + bytes;
    if (totalBytes > kMaxMappableBytes) return nullptr;
    if (graphics_backend_detail::shouldForceAllocationFailure()) return nullptr;
#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
    if (bytes == gFailSharedPayloadBytes.load())
    {
#ifdef _WIN32
        // Match a committed Windows backing creation refusal without exhausting real commit.
        if (commitmentFailure && gFailSharedKind.load() == SharedFailureKind::CommitmentCapacity)
            *commitmentFailure = Ipc::SharedRegion::CreateFailure::Capacity;
#endif
        if (platformFailure) *platformFailure = true;
        return nullptr;
    }
#endif

    std::shared_ptr<Ipc::SharedRegion> region;
    try
    {
        const auto mapBytes = static_cast<std::ptrdiff_t>(totalBytes);
        if (commitmentFailure)
        {
            region = Ipc::SharedRegion::createCommitted(mapBytes, *commitmentFailure);
        }
        else
        {
            region = Ipc::SharedRegion::create(mapBytes);
        }
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }
    if (!region || !region->isWritable() || region->data() == nullptr)
    {
        if (platformFailure) *platformFailure = true;
        return nullptr;
    }

    auto* const baseBytes = static_cast<std::byte*>(region->data());
    auto* const payloadBase = baseBytes + payloadOffset;
    if (reinterpret_cast<std::uintptr_t>(payloadBase) % alignment != 0U)
    {
        if (platformFailure) *platformFailure = true;
        return nullptr;
    }

    ::new (region->data()) SharedHeader{};

    auto* allocation = new (std::nothrow) GraphicsSharedAllocation(
        std::move(arena), domainId, producerId, std::move(region), payloadBase, bytes, payloadOffset,
        alignment, generation, GraphicsAllocationOrigin::Managed, GraphicsAllocationState::Writable,
        reserveThread, {}, false);
    return allocation;
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocation::createWritable(
    const std::size_t bytes,
    const std::size_t alignment,
    const std::uint32_t generation,
    const std::uint64_t domainId)
{
    if (generation == 0U || !canAllocateSize(bytes, alignment)) return GraphicsFrameError::InvalidInput;
    const std::size_t payloadOffset = computePayloadOffset(alignment);
    const std::size_t totalBytes = payloadOffset + bytes;
    if (totalBytes > kMaxMappableBytes) return GraphicsFrameError::Allocation;

    auto* allocation = createForArena(
        {}, domainId, 0U, bytes, alignment, generation, std::this_thread::get_id());
    if (allocation == nullptr) return GraphicsFrameError::Allocation;
    return GraphicsAllocationRef::adoptNew(allocation);
}

namespace {

[[nodiscard]] bool layoutIsValid(const GraphicsSharedAllocation::SharedLayout& layout) noexcept
{
    if (layout.payloadCapacity == 0U || !isPowerOfTwo(layout.alignment)) return false;
    if (layout.mappedBytes == 0U || layout.mappedBytes > kMaxMappableBytes) return false;
    const std::size_t minOffset = computePayloadOffset(layout.alignment);
    return layout.payloadOffset >= minOffset && layout.payloadOffset % layout.alignment == 0U
        && layout.payloadOffset <= layout.mappedBytes
        && layout.payloadCapacity <= layout.mappedBytes - layout.payloadOffset;
}

} // namespace

GraphicsResult<std::shared_ptr<Ipc::SharedRegion>> GraphicsSharedAllocation::mapBacking(
    Ipc::RegionDescriptor descriptor,
    const SharedLayout& layout,
    const bool writable)
{
    if (!descriptor.valid() || !layoutIsValid(layout)) return GraphicsFrameError::InvalidInput;
    if (descriptor.sizeBytes() != 0U && descriptor.sizeBytes() < layout.mappedBytes)
    {
        return GraphicsFrameError::InvalidInput;
    }
    if (graphics_backend_detail::shouldForceAllocationFailure()) return GraphicsFrameError::Allocation;
#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
    if (shouldFailMapBackingForTest(layout.payloadCapacity)) return GraphicsFrameError::Allocation;
#endif

    std::shared_ptr<Ipc::SharedRegion> region;
    try
    {
        region = writable
            ? Ipc::SharedRegion::open(std::move(descriptor), static_cast<std::ptrdiff_t>(layout.mappedBytes), true, nullptr)
            : Ipc::SharedRegion::openReadOnly(std::move(descriptor), static_cast<std::ptrdiff_t>(layout.mappedBytes), nullptr);
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
    // The layout and descriptor size were validated above, so a failed open is a platform mapping
    // failure (for example descriptor or mapping exhaustion), not invalid input.
    if (!region) return GraphicsFrameError::Allocation;
    if (region->isWritable() != writable || region->constData() == nullptr
        || (writable && region->data() == nullptr) || (!writable && region->data() != nullptr))
    {
        return GraphicsFrameError::InvalidInput;
    }
    const auto* const payload = static_cast<const std::byte*>(region->constData()) + layout.payloadOffset;
    if (reinterpret_cast<std::uintptr_t>(payload) % layout.alignment != 0U) return GraphicsFrameError::InvalidInput;
    return region;
}

struct GraphicsSharedAllocation::PoolState final
{
    struct FreeNode final
    {
        FreeNode* next = nullptr;
    };

    static_assert(sizeof(GraphicsSharedAllocation) >= sizeof(FreeNode));

    std::mutex mutex;
    FreeNode* freeHead = nullptr;
    std::size_t totalAllocated = 0;

    ~PoolState()
    {
        while (freeHead != nullptr)
        {
            FreeNode* const node = freeHead;
            freeHead = node->next;
            ::operator delete(
                static_cast<void*>(node),
                std::align_val_t(alignof(GraphicsSharedAllocation)),
                std::nothrow);
        }
    }

    [[nodiscard]] void* acquireStorage() noexcept
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (freeHead != nullptr)
            {
                FreeNode* const node = freeHead;
                freeHead = node->next;
                return static_cast<void*>(node);
            }
        }
        void* const mem = ::operator new(
            sizeof(GraphicsSharedAllocation),
            std::align_val_t(alignof(GraphicsSharedAllocation)),
            std::nothrow);
        if (mem != nullptr)
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++totalAllocated;
        }
        return mem;
    }

    void recycleStorage(void* const mem) noexcept
    {
        if (mem == nullptr) return;
        auto* const node = static_cast<FreeNode*>(mem);
        std::lock_guard<std::mutex> lock(mutex);
        node->next = freeHead;
        freeHead = node;
    }

    bool warmup(const std::size_t targetCount) noexcept
    {
        std::size_t needed = 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (totalAllocated >= targetCount) return true;
            needed = targetCount - totalAllocated;
        }
        FreeNode* head = nullptr;
        std::size_t createdCount = 0;
        while (createdCount < needed)
        {
            void* const mem = ::operator new(
                sizeof(GraphicsSharedAllocation),
                std::align_val_t(alignof(GraphicsSharedAllocation)),
                std::nothrow);
            if (mem == nullptr)
            {
                while (head != nullptr)
                {
                    FreeNode* const next = head->next;
                    ::operator delete(
                        static_cast<void*>(head),
                        std::align_val_t(alignof(GraphicsSharedAllocation)),
                        std::nothrow);
                    head = next;
                }
                return false;
            }
            auto* const node = static_cast<FreeNode*>(mem);
            node->next = head;
            head = node;
            ++createdCount;
        }
        if (head != nullptr)
        {
            std::lock_guard<std::mutex> lock(mutex);
            while (head != nullptr)
            {
                FreeNode* const next = head->next;
                head->next = freeHead;
                freeHead = head;
                head = next;
            }
            totalAllocated += createdCount;
        }
        return true;
    }
};

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocation::bindReadOnlyImpl(
    const std::shared_ptr<PoolState>& pool,
    const std::shared_ptr<Ipc::SharedRegion>& mapping,
    const SharedLayout& layout,
    const std::uint32_t expectedGeneration,
    FinalReleaseAction onFinalRelease,
    FinalReleaseAction onAfterRegionRelease,
    const std::uint64_t domainId,
    const GraphicsSharedProvenance& provenance)
{
    if (!mapping || mapping->isWritable() || mapping->constData() == nullptr || expectedGeneration == 0U
        || !layoutIsValid(layout) || static_cast<std::size_t>(mapping->size()) != layout.mappedBytes)
    {
        return GraphicsFrameError::InvalidInput;
    }
    const auto* const header = static_cast<const SharedHeader*>(mapping->constData());
    if (header->generation.load(std::memory_order_acquire) != expectedGeneration)
    {
        return GraphicsFrameError::StaleGeneration;
    }
    if (graphics_backend_detail::shouldForceAllocationFailure()) return GraphicsFrameError::Allocation;
    const auto* const payloadConst = static_cast<const std::byte*>(mapping->constData()) + layout.payloadOffset;
    if (pool)
    {
        void* const mem = pool->acquireStorage();
        if (mem == nullptr) return GraphicsFrameError::Allocation;
        auto* const allocation = ::new (mem) GraphicsSharedAllocation(
            {}, domainId, 0U, mapping, const_cast<std::byte*>(payloadConst), layout.payloadCapacity, layout.payloadOffset,
            layout.alignment, expectedGeneration, GraphicsAllocationOrigin::Borrowed,
            GraphicsAllocationState::Published, std::thread::id{}, {}, true,
            std::move(onFinalRelease), std::move(onAfterRegionRelease), pool);
        allocation->m_provenance = provenance;
        return GraphicsAllocationRef::adoptNew(allocation);
    }
    auto* allocation = new (std::nothrow) GraphicsSharedAllocation(
        {}, domainId, 0U, mapping, const_cast<std::byte*>(payloadConst), layout.payloadCapacity, layout.payloadOffset,
        layout.alignment, expectedGeneration, GraphicsAllocationOrigin::Borrowed,
        GraphicsAllocationState::Published, std::thread::id{}, {}, true,
        std::move(onFinalRelease), std::move(onAfterRegionRelease));
    if (allocation == nullptr) return GraphicsFrameError::Allocation;
    allocation->m_provenance = provenance;
    return GraphicsAllocationRef::adoptNew(allocation);
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocation::bindReadOnly(
    const std::shared_ptr<Ipc::SharedRegion>& mapping,
    const SharedLayout& layout,
    const std::uint32_t expectedGeneration,
    FinalReleaseAction onFinalRelease,
    const std::uint64_t domainId,
    const GraphicsSharedProvenance& provenance)
{
    return bindReadOnlyImpl({}, mapping, layout, expectedGeneration, std::move(onFinalRelease), {}, domainId, provenance);
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocation::bindWritableImpl(
    const std::shared_ptr<PoolState>& pool,
    const std::shared_ptr<Ipc::SharedRegion>& mapping,
    const SharedLayout& layout,
    const std::uint32_t generation,
    const std::uint64_t domainId,
    FinalReleaseAction onFinalRelease)
{
    if (!mapping || !mapping->isWritable() || mapping->data() == nullptr || generation == 0U || domainId == 0U
        || !layoutIsValid(layout) || static_cast<std::size_t>(mapping->size()) != layout.mappedBytes)
    {
        return GraphicsFrameError::InvalidInput;
    }
    if (graphics_backend_detail::shouldForceAllocationFailure()) return GraphicsFrameError::Allocation;
    auto* const payloadBase = static_cast<std::byte*>(mapping->data()) + layout.payloadOffset;
    if (pool)
    {
        void* const mem = pool->acquireStorage();
        if (mem == nullptr) return GraphicsFrameError::Allocation;
        auto* const allocation = ::new (mem) GraphicsSharedAllocation(
            {}, domainId, 0U, mapping, payloadBase, layout.payloadCapacity, layout.payloadOffset, layout.alignment,
            generation, GraphicsAllocationOrigin::Managed, GraphicsAllocationState::Writable, std::thread::id{}, {},
            false, std::move(onFinalRelease), {}, pool);
        return GraphicsAllocationRef::adoptNew(allocation);
    }
    auto* allocation = new (std::nothrow) GraphicsSharedAllocation(
        {}, domainId, 0U, mapping, payloadBase, layout.payloadCapacity, layout.payloadOffset, layout.alignment,
        generation, GraphicsAllocationOrigin::Managed, GraphicsAllocationState::Writable, std::thread::id{}, {},
        false, std::move(onFinalRelease));
    if (allocation == nullptr) return GraphicsFrameError::Allocation;
    return GraphicsAllocationRef::adoptNew(allocation);
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocation::bindWritable(
    const std::shared_ptr<Ipc::SharedRegion>& mapping,
    const SharedLayout& layout,
    const std::uint32_t generation,
    const std::uint64_t domainId,
    FinalReleaseAction onFinalRelease)
{
    return bindWritableImpl({}, mapping, layout, generation, domainId, std::move(onFinalRelease));
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocation::openReadOnly(
    Ipc::RegionDescriptor descriptor,
    const std::size_t mappedBytes,
    const std::size_t payloadOffset,
    const std::size_t payloadCapacity,
    const std::size_t alignment,
    const std::uint32_t expectedGeneration)
{
    if (expectedGeneration == 0U) return GraphicsFrameError::InvalidInput;
    const SharedLayout layout{mappedBytes, payloadOffset, payloadCapacity, alignment};
    auto mapping = mapBacking(std::move(descriptor), layout, false);
    if (!mapping) return mapping.error();
    return bindReadOnly(mapping.value(), layout, expectedGeneration);
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocation::createReadOnlyView(
    const GraphicsAllocationRef& source)
{
    if (!source) return GraphicsFrameError::InvalidInput;
    const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(source.get());
    if (shared == nullptr || shared->state() != GraphicsAllocationState::Published)
    {
        return GraphicsFrameError::InvalidInput;
    }
    const std::uint32_t expectedGeneration = shared->generation();
    if (expectedGeneration == 0U || !shared->m_region)
    {
        return GraphicsFrameError::InvalidInput;
    }
    if (shared->loadPublishedGeneration() != expectedGeneration)
    {
        return GraphicsFrameError::StaleGeneration;
    }
    if (graphics_backend_detail::shouldForceAllocationFailure()) return GraphicsFrameError::Allocation;

    std::shared_ptr<Ipc::SharedRegion> roRegion;
    try
    {
        roRegion = shared->m_region->mapReadOnly(nullptr);
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
    if (!roRegion || roRegion->isWritable() || roRegion->data() != nullptr || roRegion->constData() == nullptr)
    {
        return GraphicsFrameError::Allocation;
    }

    const auto* const header = static_cast<const SharedHeader*>(roRegion->constData());
    if (header->generation.load(std::memory_order_acquire) != expectedGeneration)
    {
        return GraphicsFrameError::StaleGeneration;
    }

    const auto* const payloadConst =
        static_cast<const std::byte*>(roRegion->constData()) + shared->m_payloadOffset;
    if (reinterpret_cast<std::uintptr_t>(payloadConst) % shared->m_alignment != 0U)
    {
        return GraphicsFrameError::InvalidInput;
    }

    GraphicsAllocationRef retained = shared->m_retainedSource ? shared->m_retainedSource : source;
    auto* view = new (std::nothrow) GraphicsSharedAllocation(
        {}, shared->domainId(), 0U, std::move(roRegion), const_cast<std::byte*>(payloadConst),
        shared->capacity(), shared->m_payloadOffset, shared->m_alignment, expectedGeneration,
        shared->origin(), GraphicsAllocationState::Published, std::thread::id{},
        std::move(retained), true);
    if (view == nullptr) return GraphicsFrameError::Allocation;
    return GraphicsAllocationRef::adoptNew(view);
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocation::createWritableAliasImpl(
    const std::shared_ptr<PoolState>& pool,
    const GraphicsAllocationRef& source)
{
    const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(source.get());
    if (shared == nullptr || shared->m_readOnlyView || !shared->m_region || !shared->m_region->isWritable()
        || shared->state() != GraphicsAllocationState::Writable || shared->generation() == 0U)
    {
        return GraphicsFrameError::InvalidInput;
    }
    if (graphics_backend_detail::shouldForceAllocationFailure()) return GraphicsFrameError::Allocation;
    if (pool)
    {
        void* const mem = pool->acquireStorage();
        if (mem == nullptr) return GraphicsFrameError::Allocation;
        auto* const alias = ::new (mem) GraphicsSharedAllocation(
            {}, shared->domainId(), 0U, shared->m_region, const_cast<std::byte*>(shared->base()),
            shared->capacity(), shared->m_payloadOffset, shared->m_alignment, shared->generation(),
            shared->origin(), GraphicsAllocationState::Writable, std::thread::id{}, source, false,
            {}, {}, pool);
        return GraphicsAllocationRef::adoptNew(alias);
    }
    // The alias shares the writable mapping; no new OS mapping is created.
    auto* alias = new (std::nothrow) GraphicsSharedAllocation(
        {}, shared->domainId(), 0U, shared->m_region, const_cast<std::byte*>(shared->base()),
        shared->capacity(), shared->m_payloadOffset, shared->m_alignment, shared->generation(),
        shared->origin(), GraphicsAllocationState::Writable, std::thread::id{}, source, false);
    if (alias == nullptr) return GraphicsFrameError::Allocation;
    return GraphicsAllocationRef::adoptNew(alias);
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocation::createWritableAlias(
    const GraphicsAllocationRef& source)
{
    return createWritableAliasImpl({}, source);
}

bool GraphicsSharedAllocation::peerWriterLease(std::uint64_t* const leaseId, std::uint32_t* const generation) const noexcept
{
    if (m_readOnlyView || leaseId == nullptr || generation == nullptr) return false;
    if (m_finalRelease)
    {
        *leaseId = m_finalRelease.leaseId;
        *generation = m_finalRelease.generation;
        return true;
    }
    const auto* const source = dynamic_cast<const GraphicsSharedAllocation*>(m_retainedSource.get());
    return source != nullptr && source != this && source->peerWriterLease(leaseId, generation);
}

bool GraphicsSharedAllocation::belongsToReleaseOwner(const std::weak_ptr<const void>& expectedOwner) const noexcept
{
    if (expectedOwner.expired()) return false;
    if (m_finalRelease)
    {
        return !m_finalRelease.owner.owner_before(expectedOwner)
            && !expectedOwner.owner_before(m_finalRelease.owner);
    }
    const auto* const source = dynamic_cast<const GraphicsSharedAllocation*>(m_retainedSource.get());
    return source != nullptr && source != this && source->belongsToReleaseOwner(expectedOwner);
}

GraphicsResult<GraphicsSpan<std::uint8_t>> GraphicsSharedAllocation::importReadOnlyBytes(
    const GraphicsAllocationRef& allocation,
    const std::size_t byteOffset,
    const std::size_t bytes,
    const std::size_t alignment) noexcept
{
    if (!allocation || !isPowerOfTwo(alignment)) return GraphicsFrameError::InvalidInput;
    const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(allocation.get());
    if (shared == nullptr || shared->state() != GraphicsAllocationState::Published)
    {
        return GraphicsFrameError::InvalidInput;
    }
    const std::uint32_t expectedGeneration = shared->generation();
    if (expectedGeneration == 0U) return GraphicsFrameError::InvalidInput;
    if (shared->loadPublishedGeneration() != expectedGeneration)
    {
        return GraphicsFrameError::StaleGeneration;
    }

    const std::size_t cap = shared->capacity();
    if (byteOffset > cap) return GraphicsFrameError::InvalidInput;
    const std::size_t effectiveBytes =
        bytes == (std::numeric_limits<std::size_t>::max)() ? (cap - byteOffset) : bytes;
    if (effectiveBytes > cap - byteOffset) return GraphicsFrameError::InvalidInput;

    const std::byte* const base = shared->base();
    if (base == nullptr) return GraphicsFrameError::InvalidInput;
    const std::byte* const ptr = base + byteOffset;
    if (reinterpret_cast<std::uintptr_t>(ptr) % alignment != 0U) return GraphicsFrameError::InvalidInput;

    return GraphicsFrameAssembler::importPublishedBytes(
        allocation, reinterpret_cast<const std::uint8_t*>(ptr), effectiveBytes);
}

GraphicsSharedAllocation::GraphicsSharedAllocation(
    std::weak_ptr<graphics_backend_detail::ManagedArena> arena,
    const std::uint64_t domainId,
    const std::uint64_t producerId,
    std::shared_ptr<Ipc::SharedRegion> region,
    std::byte* const payloadBase,
    const std::size_t payloadCapacity,
    const std::size_t payloadOffset,
    const std::size_t alignment,
    const std::uint32_t generation,
    const GraphicsAllocationOrigin origin,
    const GraphicsAllocationState state,
    const std::thread::id reserveThread,
    GraphicsAllocationRef retainedSource,
    const bool readOnlyView,
    FinalReleaseAction onFinalRelease,
    FinalReleaseAction onAfterRegionRelease,
    std::shared_ptr<PoolState> pool) noexcept
    : ManagedArenaBlock(
          std::move(arena), domainId, producerId, payloadBase, payloadCapacity, generation, origin,
          state, reserveThread, graphics_backend_detail::ManagedBackingKind::Shared)
    , m_payloadOffset(payloadOffset)
    , m_alignment(alignment)
    , m_afterRegionRelease(std::move(onAfterRegionRelease))
    , m_retainedSource(std::move(retainedSource))
    , m_region(std::move(region))
    , m_readOnlyView(readOnlyView)
    , m_finalRelease(std::move(onFinalRelease))
    , m_pool(std::move(pool))
{
}

GraphicsSharedAllocation::~GraphicsSharedAllocation()
{
    m_region.reset();
    m_retainedSource = {};
    if (m_afterRegionRelease)
    {
        FinalReleaseAction hook = std::move(m_afterRegionRelease);
        m_afterRegionRelease = {};
        hook.invoke(hook.owner, hook.leaseId, hook.generation);
    }
}

bool GraphicsSharedAllocation::brokerBackingIdentity(
    graphics::storage::BrokerBackingIdentity& identity) const noexcept
{
    // A host-local reader view's provenance, layout and generation are
    // established together at binding and never change over this view's life.
    // In particular, shareability checks against a live broker (including a
    // temporarily uncertain epoch) must not change an accounting identity.
    const auto& p = m_provenance;
    if (!isReadOnlyView() || state() != GraphicsAllocationState::Published
        || p.kind != GraphicsSharedProvenance::Kind::BrokerLocalView
        || domainId() == 0U || p.issuerId == 0U || p.allocationId == 0U
        || p.generation == 0U || generation() != p.generation)
    {
        return false;
    }
    identity = {domainId(), p.issuerId, p.allocationId, p.generation,
                mappedBytes(), payloadOffset(), capacity(), payloadAlignment()};
    return true;
}

std::size_t GraphicsSharedAllocation::mappedBytes() const noexcept
{
    return m_region && m_region->size() > 0 ? static_cast<std::size_t>(m_region->size()) : 0U;
}

std::uint32_t GraphicsSharedAllocation::loadPublishedGeneration() const noexcept
{
    const SharedHeader* const header = constHeader();
    return header != nullptr ? header->generation.load(std::memory_order_acquire) : 0U;
}

const Ipc::RegionDescriptor& GraphicsSharedAllocation::readOnlyDescriptor() const noexcept
{
    static const Ipc::RegionDescriptor kEmptyDescriptor{};
    return m_region ? m_region->readOnlyDescriptor() : kEmptyDescriptor;
}

Ipc::RegionDescriptor GraphicsSharedAllocation::exportWritableDescriptor(graphics_backend_detail::RegionError* const error) const
{
    if (!m_region || m_readOnlyView)
    {
        graphics_backend_detail::reportRegionError(error, Ipc::native::ContractError::NoWritableBacking);
        return {};
    }
    return m_region->exportWritableDescriptor(error);
}

Ipc::RegionDescriptor GraphicsSharedAllocation::exportReadOnlyDescriptor(graphics_backend_detail::RegionError* const error) const
{
    if (!m_region)
    {
        graphics_backend_detail::reportRegionError(error, Ipc::native::ContractError::NoBacking);
        return {};
    }
    return m_region->exportReadOnlyDescriptor(error);
}

void GraphicsSharedAllocation::regrant(const std::thread::id reserveThread) noexcept
{
    m_reserveThread = reserveThread;
    if (SharedHeader* const header = mutableHeader())
    {
        header->generation.store(0U, std::memory_order_release);
    }
    resetForRegrant(generation() + 1U);
}

void GraphicsSharedAllocation::onPublish() noexcept
{
    if (SharedHeader* const header = mutableHeader())
    {
        header->generation.store(generation(), std::memory_order_release);
    }
    if (auto arena = m_arena.lock())
    {
        graphics_backend_detail::notifyArenaPublished(arena, this);
    }
}

void GraphicsSharedAllocation::destroySelf() noexcept
{
    if (!m_pool)
    {
        delete this;
        return;
    }
    auto pool = std::move(m_pool);
    void* const storage = static_cast<void*>(this);
    this->~GraphicsSharedAllocation();
    pool->recycleStorage(storage);
}

void GraphicsSharedAllocation::destroy() noexcept
{
    FRAMEPLANE_TEST_PROBE(FinalRelease);
    if (m_finalRelease)
    {
        FinalReleaseAction hook = std::move(m_finalRelease);
        m_finalRelease = {};
        hook.invoke(hook.owner, hook.leaseId, hook.generation);
    }
    if (auto arena = m_arena.lock())
    {
        if (graphics_backend_detail::retireOrFreeInArena(arena, this))
        {
            return;
        }
    }
    destroyAccounted();
}

GraphicsSharedAllocationPool::GraphicsSharedAllocationPool(const std::size_t initialCapacity)
    : m_state(std::make_shared<GraphicsSharedAllocation::PoolState>())
{
    if (initialCapacity > 0U)
    {
        (void)m_state->warmup(initialCapacity);
    }
}

GraphicsSharedAllocationPool::~GraphicsSharedAllocationPool() = default;

bool GraphicsSharedAllocationPool::warmup(const std::size_t targetCount) noexcept
{
    return m_state && m_state->warmup(targetCount);
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocationPool::bindReadOnly(
    const std::shared_ptr<Ipc::SharedRegion>& mapping,
    const GraphicsSharedAllocation::SharedLayout& layout,
    const std::uint32_t expectedGeneration,
    GraphicsSharedAllocation::FinalReleaseAction onFinalRelease,
    GraphicsSharedAllocation::FinalReleaseAction onAfterRegionRelease,
    const std::uint64_t domainId,
    const GraphicsSharedProvenance& provenance)
{
    return GraphicsSharedAllocation::bindReadOnlyImpl(
        m_state, mapping, layout, expectedGeneration, std::move(onFinalRelease), std::move(onAfterRegionRelease),
        domainId, provenance);
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocationPool::bindWritable(
    const std::shared_ptr<Ipc::SharedRegion>& mapping,
    const GraphicsSharedAllocation::SharedLayout& layout,
    const std::uint32_t generation,
    const std::uint64_t domainId,
    GraphicsSharedAllocation::FinalReleaseAction onFinalRelease)
{
    return GraphicsSharedAllocation::bindWritableImpl(
        m_state, mapping, layout, generation, domainId, std::move(onFinalRelease));
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocationPool::renewWritableAlias(const GraphicsAllocationRef& alias)
{
    const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(alias.get());
    if (shared == nullptr || shared->m_readOnlyView || !shared->m_retainedSource) return GraphicsFrameError::InvalidInput;
    return GraphicsSharedAllocation::createWritableAliasImpl(m_state, shared->m_retainedSource);
}

GraphicsResult<GraphicsAllocationRef> GraphicsSharedAllocationPool::createWritableAlias(
    const GraphicsAllocationRef& source)
{
    return GraphicsSharedAllocation::createWritableAliasImpl(m_state, source);
}

GraphicsSharedAllocation::SharedHeader* GraphicsSharedAllocation::mutableHeader() noexcept
{
    if (m_readOnlyView || !m_region || !m_region->isWritable()) return nullptr;
    return static_cast<SharedHeader*>(m_region->data());
}

const GraphicsSharedAllocation::SharedHeader* GraphicsSharedAllocation::constHeader() const noexcept
{
    if (!m_region || m_region->constData() == nullptr) return nullptr;
    return static_cast<const SharedHeader*>(m_region->constData());
}
