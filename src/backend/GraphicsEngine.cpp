#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/ManagedArenaBlock.h"

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
#include "backend/GraphicsEngineTestHooks.h"
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
thread_local bool gForceAllocationFailure = false;

[[nodiscard]] bool shouldForceAllocationFailure() noexcept
{
    return gForceAllocationFailure;
}
#else
[[nodiscard]] constexpr bool shouldForceAllocationFailure() noexcept
{
    return false;
}
#endif

std::atomic<std::uint64_t> gNextDomainId{1U};

[[nodiscard]] constexpr bool isPowerOfTwo(const std::size_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

[[nodiscard]] constexpr std::size_t maxReusableCapacity(const std::size_t request) noexcept
{
    const std::size_t quarter = request / 4U;
    const std::size_t maxValue = (std::numeric_limits<std::size_t>::max)();
    return request <= maxValue - quarter ? request + quarter : maxValue;
}

} // namespace

#ifdef GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
namespace graphics_backend_testing {

ScopedAllocationFailure::ScopedAllocationFailure(const bool enabled) noexcept
    : m_previous(gForceAllocationFailure)
{
    gForceAllocationFailure = enabled;
}

ScopedAllocationFailure::~ScopedAllocationFailure()
{
    gForceAllocationFailure = m_previous;
}

} // namespace graphics_backend_testing
#endif

namespace graphics_backend_detail {

class ManagedArena final : public std::enable_shared_from_this<ManagedArena>
{
public:
    explicit ManagedArena(const std::size_t globalBudgetBytes) noexcept
        : m_globalBudgetBytes(globalBudgetBytes)
    {
    }

    ~ManagedArena() = default;

    [[nodiscard]] GraphicsResult<std::pair<std::uint64_t, std::string>> registerProducer(
        GraphicsProducerConfig config);
    void unregisterProducer(std::uint64_t producerId) noexcept;
    [[nodiscard]] bool isProducerActive(std::uint64_t producerId) const noexcept;

    [[nodiscard]] std::uint64_t attachViewer(std::string name);
    void detachViewer(std::uint64_t viewerId) noexcept;
    [[nodiscard]] bool hasViewer(std::uint64_t viewerId) const noexcept;

    [[nodiscard]] std::uint64_t domainId() const noexcept { return m_domainId; }

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> allocate(
        std::uint64_t producerId, std::size_t bytes, std::size_t alignment) noexcept;
    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> allocateShared(
        std::uint64_t producerId, std::size_t bytes, std::size_t alignment) noexcept;
    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(
        std::uint64_t producerId, GraphicsAllocationOrigin origin, std::size_t bytes,
        GraphicsFrameAllocator::ExternalAllocationFactory factory, void* state) noexcept;
    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(
        std::uint64_t producerId, const GraphicsAllocationRef& allocation) noexcept;

    void markPublished(ManagedArenaBlock* allocation) noexcept;
    /** Returns true if the block was retained in the idle pool; false means caller must free it. */
    [[nodiscard]] bool retireOrFree(ManagedArenaBlock* allocation) noexcept;
    void releaseExternal(
        std::uint64_t producerId, GraphicsAllocationOrigin origin, std::size_t bytes,
        std::size_t mappedBytes, std::size_t mappedRegions) noexcept;

    [[nodiscard]] GraphicsEngineStats stats() const;
    void beginShutdown() noexcept;
    void shutdown() noexcept;

private:
    struct InFlightCreate
    {
        std::thread::id threadId;
        InFlightCreate* prev = nullptr;
        InFlightCreate* next = nullptr;
    };

    struct ProducerRecord
    {
        std::uint64_t id = 0;
        std::string name;
        std::size_t reservedBytes = 0;
        std::size_t maxBytes = 0;
        bool active = true;

        std::size_t writableBytes = 0;
        std::size_t publishedBytes = 0;
        std::size_t idleBytes = 0;
        std::size_t adoptedBytes = 0;
        std::size_t borrowedBytes = 0;
        std::size_t mappedBytes = 0;
        std::size_t mappedIdleBytes = 0;
        std::size_t mappedRegions = 0;

        // Intrusive doubly-linked idle list kept sorted ascending by capacity().
        ManagedArenaBlock* idleHead = nullptr;
        ManagedArenaBlock* idleTail = nullptr;

        [[nodiscard]] std::size_t activeNonIdleBytes() const noexcept
        {
            return writableBytes + publishedBytes + adoptedBytes + borrowedBytes;
        }
        [[nodiscard]] std::size_t managedBytes() const noexcept
        {
            return activeNonIdleBytes() + idleBytes;
        }
    };

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> allocateWithKind(
        ManagedBackingKind kind, std::uint64_t producerId, std::size_t bytes, std::size_t alignment) noexcept;

    void linkWritableLocked(ManagedArenaBlock* allocation) noexcept;
    [[nodiscard]] bool unlinkWritableLocked(ManagedArenaBlock* allocation) noexcept;
    void insertIdleSortedLocked(ProducerRecord& producer, ManagedArenaBlock* allocation) noexcept;
    void unlinkIdleLocked(ProducerRecord& producer, ManagedArenaBlock* allocation) noexcept;
    void deductIdleBlockLocked(ProducerRecord& producer, ManagedArenaBlock* block) noexcept;
    void linkInFlightLocked(InFlightCreate& node) noexcept;
    void unlinkInFlightLocked(InFlightCreate& node) noexcept;
    static void pushToFreeChain(ManagedArenaBlock*& head, ManagedArenaBlock* allocation) noexcept;
    static void destroyFreeChain(ManagedArenaBlock* head) noexcept;

    [[nodiscard]] ManagedArenaBlock* takeReusableIdleLocked(
        ProducerRecord& producer, ManagedBackingKind kind, std::size_t requestedBytes, std::size_t alignment) noexcept;
    [[nodiscard]] bool ensureCapacityLocked(
        ProducerRecord& requester, std::size_t neededBytes, ManagedArenaBlock*& toFreeHead) noexcept;
    [[nodiscard]] ManagedArenaBlock* popLargestIdleBlockLocked(ProducerRecord& producer) noexcept;
    [[nodiscard]] ManagedArenaBlock* popTrimmableOtherBlockLocked(ProducerRecord& producer) noexcept;
    [[nodiscard]] std::size_t computeOtherCommittedLocked(std::uint64_t requesterId) const noexcept;
    void eraseRetiredProducerIfEmptyLocked(std::unordered_map<std::uint64_t, ProducerRecord>::iterator it) noexcept;
    void rollbackWritableChargeLocked(std::uint64_t producerId, std::size_t bytes) noexcept;
    void addExternalChargeLocked(
        ProducerRecord& producer, GraphicsAllocationOrigin origin, std::size_t bytes,
        std::size_t mappedBytes, std::size_t mappedRegions) noexcept;

    const std::uint64_t m_domainId = gNextDomainId.fetch_add(1U, std::memory_order_relaxed);
    std::size_t m_globalBudgetBytes = 0;
    mutable std::mutex m_mutex;
    std::condition_variable m_quiesceCv;
    bool m_shuttingDown = false;

    std::uint64_t m_nextProducerId = 1;
    std::uint64_t m_nextViewerId = 1;
    std::size_t m_totalReservedBytes = 0;
    std::size_t m_activeProducers = 0;

    std::size_t m_globalWritableBytes = 0;
    std::size_t m_globalPublishedBytes = 0;
    std::size_t m_globalIdleBytes = 0;
    std::size_t m_globalAdoptedBytes = 0;
    std::size_t m_globalBorrowedBytes = 0;
    std::size_t m_globalMappedBytes = 0;
    std::size_t m_globalMappedIdleBytes = 0;
    std::size_t m_globalMappedRegions = 0;

    std::unordered_map<std::uint64_t, ProducerRecord> m_producers;
    std::unordered_map<std::uint64_t, std::string> m_viewers;
    ManagedArenaBlock* m_writableHead = nullptr;
    InFlightCreate* m_inFlightHead = nullptr;
};

/** Aligned heap block granted by ManagedArena and surviving backend destruction. */
class ManagedAllocation final : public ManagedArenaBlock
{
public:
    [[nodiscard]] static ManagedAllocation* create(
        std::weak_ptr<ManagedArena> arena, const std::uint64_t domainId, const std::uint64_t producerId,
        const std::size_t bytes, const std::size_t alignment, const std::uint32_t generation,
        const std::thread::id reserveThread) noexcept
    {
        if (shouldForceAllocationFailure()) return nullptr;
        const std::size_t effectiveAlign = std::max(alignment, alignof(ManagedAllocation));
        const std::size_t header = graphics_allocation_detail::roundUp(sizeof(ManagedAllocation), effectiveAlign);
        if (bytes > (std::numeric_limits<std::size_t>::max)() - header) return nullptr;
        void* raw = ::operator new(header + bytes, std::align_val_t(effectiveAlign), std::nothrow);
        if (raw == nullptr) return nullptr;
        auto* data = static_cast<std::byte*>(raw) + header;
        return ::new (raw) ManagedAllocation(
            std::move(arena), domainId, producerId, data, bytes, effectiveAlign, generation, reserveThread);
    }

    [[nodiscard]] static bool canAllocateSize(const std::size_t bytes, const std::size_t alignment) noexcept
    {
        if (bytes == 0U || !isPowerOfTwo(alignment)) return false;
        const std::size_t effectiveAlign = std::max(alignment, alignof(ManagedAllocation));
        const std::size_t header = graphics_allocation_detail::roundUp(sizeof(ManagedAllocation), effectiveAlign);
        return bytes <= (std::numeric_limits<std::size_t>::max)() - header;
    }

private:
    ManagedAllocation(std::weak_ptr<ManagedArena> arena, const std::uint64_t domainId,
                      const std::uint64_t producerId, std::byte* data,
                      const std::size_t bytes, const std::size_t alignment, const std::uint32_t generation,
                      const std::thread::id reserveThread) noexcept
        : ManagedArenaBlock(std::move(arena), domainId, producerId, data, bytes, generation,
                            GraphicsAllocationOrigin::Managed, GraphicsAllocationState::Writable,
                            reserveThread, ManagedBackingKind::Heap)
        , m_alignment(alignment)
    {
    }

    void regrant(const std::thread::id reserveThread) noexcept override
    {
        m_reserveThread = reserveThread;
        resetForRegrant(generation() + 1U);
    }

    void destroySelf() noexcept override
    {
        const std::size_t alignment = m_alignment;
        this->~ManagedAllocation();
        ::operator delete(static_cast<void*>(this), std::align_val_t(alignment));
    }

    void onPublish() noexcept override
    {
        if (auto arena = m_arena.lock())
        {
            arena->markPublished(this);
        }
    }

    void destroy() noexcept override
    {
        if (auto arena = m_arena.lock())
        {
            if (arena->retireOrFree(this))
            {
                return;
            }
        }
        destroySelf();
    }

    std::size_t m_alignment = 0;
};

void notifyArenaPublished(const std::shared_ptr<ManagedArena>& arena, ManagedArenaBlock* const allocation) noexcept
{
    if (arena) arena->markPublished(allocation);
}

bool retireOrFreeInArena(const std::shared_ptr<ManagedArena>& arena, ManagedArenaBlock* const allocation) noexcept
{
    return arena && arena->retireOrFree(allocation);
}

/** Attaches once to an Adopted or Borrowed allocation to release its arena charge on last drop. */
struct ManagedExternalAdmission final : GraphicsAllocationAdmission
{
    [[nodiscard]] static ManagedExternalAdmission* create(
        const std::uint64_t domain, std::weak_ptr<ManagedArena> arenaRef, const std::uint64_t producer,
        const GraphicsAllocationOrigin allocOrigin, const std::size_t bytes,
        const std::size_t mappedBytes, const std::size_t mappedRegions) noexcept
    {
        return new (std::nothrow) ManagedExternalAdmission(
            domain, std::move(arenaRef), producer, allocOrigin, bytes, mappedBytes, mappedRegions);
    }

    void destroySelf() noexcept { delete this; }

private:
    ManagedExternalAdmission(const std::uint64_t domain, std::weak_ptr<ManagedArena> arenaRef,
                             const std::uint64_t producer, const GraphicsAllocationOrigin allocOrigin,
                             const std::size_t bytes, const std::size_t extMappedBytes,
                             const std::size_t extMappedRegions) noexcept
        : GraphicsAllocationAdmission{domain, &ManagedExternalAdmission::releaseCallback}
        , arena(std::move(arenaRef))
        , producerId(producer)
        , origin(allocOrigin)
        , chargedBytes(bytes)
        , mappedBytes(extMappedBytes)
        , mappedRegions(extMappedRegions)
    {
    }

    static void releaseCallback(GraphicsAllocationAdmission* const base) noexcept
    {
        auto* self = static_cast<ManagedExternalAdmission*>(base);
        std::weak_ptr<ManagedArena> arenaWeak = std::move(self->arena);
        const std::uint64_t pid = self->producerId;
        const GraphicsAllocationOrigin orig = self->origin;
        const std::size_t bytes = self->chargedBytes;
        const std::size_t extMapped = self->mappedBytes;
        const std::size_t extRegions = self->mappedRegions;
        delete self;
        if (auto locked = arenaWeak.lock())
        {
            locked->releaseExternal(pid, orig, bytes, extMapped, extRegions);
        }
    }

    std::weak_ptr<ManagedArena> arena;
    std::uint64_t producerId = 0;
    GraphicsAllocationOrigin origin = GraphicsAllocationOrigin::Borrowed;
    std::size_t chargedBytes = 0;
    std::size_t mappedBytes = 0;
    std::size_t mappedRegions = 0;
};

class ManagedAllocator final : public GraphicsFrameAllocator
{
public:
    ManagedAllocator(std::weak_ptr<ManagedArena> arena, const std::uint64_t producerId,
                     const std::uint64_t domainId,
                     const ManagedBackingKind kind = ManagedBackingKind::Heap) noexcept
        : m_arena(std::move(arena)), m_producerId(producerId), m_domainId(domainId), m_kind(kind)
    {
    }

    [[nodiscard]] static bool installAdmission(const GraphicsAllocationRef& allocation,
                                               ManagedExternalAdmission* const admission) noexcept
    {
        return tryInstallAdmission(allocation, admission);
    }

    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes,
                                                   const std::size_t alignment) noexcept override
    {
        auto arena = m_arena.lock();
        if (!arena) return GraphicsFrameError::Disconnected;
        auto result = (m_kind == ManagedBackingKind::Shared)
            ? arena->allocateShared(m_producerId, bytes, alignment)
            : arena->allocate(m_producerId, bytes, alignment);
        if (!result) return result.error();
        return GraphicsAllocationSlice{std::move(result).value(), 0U, bytes};
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationOrigin origin, const std::size_t bytes,
        const ExternalAllocationFactory factory, void* const state) noexcept override
    {
        auto arena = m_arena.lock();
        if (!arena) return GraphicsFrameError::Disconnected;
        return arena->admitExternal(m_producerId, origin, bytes, factory, state);
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationRef& allocation) noexcept override
    {
        auto arena = m_arena.lock();
        if (!arena) return GraphicsFrameError::Disconnected;
        return arena->admitExternal(m_producerId, allocation);
    }

    bool isManaged() const noexcept override { return true; }
    std::uint64_t domainId() const noexcept override { return m_domainId; }

private:
    std::weak_ptr<ManagedArena> m_arena;
    std::uint64_t m_producerId = 0;
    std::uint64_t m_domainId = 0;
    ManagedBackingKind m_kind = ManagedBackingKind::Heap;
};

void ManagedArena::linkWritableLocked(ManagedArenaBlock* const allocation) noexcept
{
    allocation->m_inWritableList = true;
    allocation->m_prev = nullptr;
    allocation->m_next = m_writableHead;
    if (m_writableHead != nullptr) m_writableHead->m_prev = allocation;
    m_writableHead = allocation;
}

bool ManagedArena::unlinkWritableLocked(ManagedArenaBlock* const allocation) noexcept
{
    if (!allocation->m_inWritableList) return false;
    allocation->m_inWritableList = false;
    if (allocation->m_prev != nullptr)
        allocation->m_prev->m_next = allocation->m_next;
    else
        m_writableHead = allocation->m_next;
    if (allocation->m_next != nullptr)
        allocation->m_next->m_prev = allocation->m_prev;
    allocation->m_prev = nullptr;
    allocation->m_next = nullptr;
    return true;
}

void ManagedArena::insertIdleSortedLocked(ProducerRecord& producer, ManagedArenaBlock* const allocation) noexcept
{
    const std::size_t cap = allocation->capacity();
    ManagedArenaBlock* pos = producer.idleHead;
    while (pos != nullptr && pos->capacity() < cap)
    {
        pos = pos->m_next;
    }
    if (pos == nullptr)
    {
        allocation->m_prev = producer.idleTail;
        allocation->m_next = nullptr;
        if (producer.idleTail != nullptr)
            producer.idleTail->m_next = allocation;
        else
            producer.idleHead = allocation;
        producer.idleTail = allocation;
    }
    else
    {
        allocation->m_prev = pos->m_prev;
        allocation->m_next = pos;
        if (pos->m_prev != nullptr)
            pos->m_prev->m_next = allocation;
        else
            producer.idleHead = allocation;
        pos->m_prev = allocation;
    }
}

void ManagedArena::unlinkIdleLocked(ProducerRecord& producer, ManagedArenaBlock* const allocation) noexcept
{
    if (allocation->m_prev != nullptr)
        allocation->m_prev->m_next = allocation->m_next;
    else
        producer.idleHead = allocation->m_next;
    if (allocation->m_next != nullptr)
        allocation->m_next->m_prev = allocation->m_prev;
    else
        producer.idleTail = allocation->m_prev;
    allocation->m_prev = nullptr;
    allocation->m_next = nullptr;
}

void ManagedArena::deductIdleBlockLocked(ProducerRecord& producer, ManagedArenaBlock* const block) noexcept
{
    const std::size_t cap = block->capacity();
    producer.idleBytes -= cap;
    m_globalIdleBytes -= cap;
    if (block->isSharedBacking())
    {
        const std::size_t mapped = block->mappedBytesForArena();
        producer.mappedIdleBytes -= mapped;
        m_globalMappedIdleBytes -= mapped;
        producer.mappedBytes -= mapped;
        m_globalMappedBytes -= mapped;
        --producer.mappedRegions;
        --m_globalMappedRegions;
    }
}

void ManagedArena::linkInFlightLocked(InFlightCreate& node) noexcept
{
    node.prev = nullptr;
    node.next = m_inFlightHead;
    if (m_inFlightHead != nullptr) m_inFlightHead->prev = &node;
    m_inFlightHead = &node;
}

void ManagedArena::unlinkInFlightLocked(InFlightCreate& node) noexcept
{
    if (node.prev != nullptr)
        node.prev->next = node.next;
    else
        m_inFlightHead = node.next;
    if (node.next != nullptr)
        node.next->prev = node.prev;
    node.prev = nullptr;
    node.next = nullptr;
}

void ManagedArena::pushToFreeChain(ManagedArenaBlock*& head, ManagedArenaBlock* const allocation) noexcept
{
    allocation->m_prev = nullptr;
    allocation->m_next = head;
    head = allocation;
}

void ManagedArena::destroyFreeChain(ManagedArenaBlock* head) noexcept
{
    while (head != nullptr)
    {
        ManagedArenaBlock* next = head->m_next;
        head->m_prev = nullptr;
        head->m_next = nullptr;
        head->destroySelf();
        head = next;
    }
}

GraphicsResult<std::pair<std::uint64_t, std::string>> ManagedArena::registerProducer(GraphicsProducerConfig config)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return GraphicsFrameError::Disconnected;
    if (config.name.empty() || config.maxBytes == 0U || config.reservedBytes > config.maxBytes)
        return GraphicsFrameError::InvalidInput;
    if (config.reservedBytes > m_globalBudgetBytes
        || config.reservedBytes > m_globalBudgetBytes - m_totalReservedBytes)
        return GraphicsFrameError::Capacity;

    const std::uint64_t id = m_nextProducerId++;
    try
    {
        ProducerRecord record;
        record.id = id;
        record.name = config.name;
        record.reservedBytes = config.reservedBytes;
        record.maxBytes = config.maxBytes;
        record.active = true;
        m_producers.emplace(id, std::move(record));
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
    m_totalReservedBytes += config.reservedBytes;
    ++m_activeProducers;
    return std::pair<std::uint64_t, std::string>{id, std::move(config.name)};
}

void ManagedArena::unregisterProducer(const std::uint64_t producerId) noexcept
{
    ManagedArenaBlock* toFreeHead = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_producers.find(producerId);
        if (it == m_producers.end()) return;
        ProducerRecord& producer = it->second;
        if (producer.active)
        {
            producer.active = false;
            if (m_activeProducers > 0U) --m_activeProducers;
            m_totalReservedBytes -= producer.reservedBytes;
            producer.reservedBytes = 0;
        }
        while (producer.idleHead != nullptr)
        {
            ManagedArenaBlock* block = producer.idleHead;
            unlinkIdleLocked(producer, block);
            deductIdleBlockLocked(producer, block);
            pushToFreeChain(toFreeHead, block);
        }
        eraseRetiredProducerIfEmptyLocked(it);
    }
    destroyFreeChain(toFreeHead);
}

bool ManagedArena::isProducerActive(const std::uint64_t producerId) const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return false;
    const auto it = m_producers.find(producerId);
    return it != m_producers.end() && it->second.active;
}

std::uint64_t ManagedArena::attachViewer(std::string name)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shuttingDown) return 0U;
    const std::uint64_t id = m_nextViewerId++;
    m_viewers.emplace(id, std::move(name));
    return id;
}

void ManagedArena::detachViewer(const std::uint64_t viewerId) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_viewers.erase(viewerId);
}

bool ManagedArena::hasViewer(const std::uint64_t viewerId) const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_shuttingDown && m_viewers.find(viewerId) != m_viewers.end();
}

ManagedArenaBlock* ManagedArena::takeReusableIdleLocked(
    ProducerRecord& producer, const ManagedBackingKind kind,
    const std::size_t requestedBytes, const std::size_t alignment) noexcept
{
    const std::size_t maxCap = maxReusableCapacity(requestedBytes);
    ManagedArenaBlock* cur = producer.idleHead;
    while (cur != nullptr && cur->capacity() < requestedBytes)
    {
        cur = cur->m_next;
    }
    while (cur != nullptr && cur->capacity() <= maxCap)
    {
        if (cur->backingKind() == kind
            && cur->generation() < (std::numeric_limits<std::uint32_t>::max)()
            && reinterpret_cast<std::uintptr_t>(cur->base()) % alignment == 0U)
        {
            unlinkIdleLocked(producer, cur);
            return cur;
        }
        cur = cur->m_next;
    }
    return nullptr;
}

ManagedArenaBlock* ManagedArena::popLargestIdleBlockLocked(ProducerRecord& producer) noexcept
{
    ManagedArenaBlock* block = producer.idleTail;
    if (block == nullptr) return nullptr;
    unlinkIdleLocked(producer, block);
    deductIdleBlockLocked(producer, block);
    return block;
}

ManagedArenaBlock* ManagedArena::popTrimmableOtherBlockLocked(ProducerRecord& producer) noexcept
{
    if (!producer.active || producer.managedBytes() <= producer.reservedBytes || producer.idleTail == nullptr)
        return nullptr;

    const std::size_t managed = producer.managedBytes();
    // Prefer the largest block that keeps the producer at or above its reserved floor.
    for (ManagedArenaBlock* cur = producer.idleTail; cur != nullptr; cur = cur->m_prev)
    {
        const std::size_t cap = cur->capacity();
        if (managed >= cap && managed - cap >= producer.reservedBytes)
        {
            unlinkIdleLocked(producer, cur);
            deductIdleBlockLocked(producer, cur);
            return cur;
        }
    }

    // All idle blocks cross the reserved floor individually; trim the smallest overshoot.
    ManagedArenaBlock* smallest = producer.idleHead;
    unlinkIdleLocked(producer, smallest);
    deductIdleBlockLocked(producer, smallest);
    return smallest;
}

std::size_t ManagedArena::computeOtherCommittedLocked(const std::uint64_t requesterId) const noexcept
{
    std::size_t sum = 0;
    for (const auto& [id, producer] : m_producers)
    {
        if (id == requesterId) continue;
        sum += std::max(producer.managedBytes(), producer.active ? producer.reservedBytes : std::size_t{0});
    }
    return sum;
}

bool ManagedArena::ensureCapacityLocked(
    ProducerRecord& requester, const std::size_t neededBytes, ManagedArenaBlock*& toFreeHead) noexcept
{
    const std::size_t maxValue = (std::numeric_limits<std::size_t>::max)();
    const std::size_t requesterIrreducible = requester.activeNonIdleBytes();
    if (neededBytes > requester.maxBytes || neededBytes > maxValue - requesterIrreducible) return false;
    const std::size_t requesterNewMin = requesterIrreducible + neededBytes;
    if (requesterNewMin > requester.maxBytes || requesterNewMin > m_globalBudgetBytes) return false;

    std::size_t otherIrreducibleFloor = 0;
    for (const auto& [id, producer] : m_producers)
    {
        if (id == requester.id) continue;
        const std::size_t floor = std::max(producer.activeNonIdleBytes(),
                                           producer.active ? producer.reservedBytes : std::size_t{0});
        if (floor > maxValue - otherIrreducibleFloor) return false;
        otherIrreducibleFloor += floor;
    }
    if (otherIrreducibleFloor > m_globalBudgetBytes - requesterNewMin) return false;

    while (requester.managedBytes() + neededBytes > requester.maxBytes)
    {
        ManagedArenaBlock* block = popLargestIdleBlockLocked(requester);
        if (block == nullptr) return false;
        pushToFreeChain(toFreeHead, block);
    }

    while (requester.managedBytes() + neededBytes + computeOtherCommittedLocked(requester.id) > m_globalBudgetBytes)
    {
        bool trimmedOther = false;
        for (auto& [id, producer] : m_producers)
        {
            if (id == requester.id) continue;
            if (ManagedArenaBlock* block = popTrimmableOtherBlockLocked(producer))
            {
                pushToFreeChain(toFreeHead, block);
                trimmedOther = true;
                break;
            }
        }
        if (!trimmedOther)
        {
            ManagedArenaBlock* block = popLargestIdleBlockLocked(requester);
            if (block == nullptr) return false;
            pushToFreeChain(toFreeHead, block);
        }
    }
    return true;
}

void ManagedArena::eraseRetiredProducerIfEmptyLocked(
    const std::unordered_map<std::uint64_t, ProducerRecord>::iterator it) noexcept
{
    if (!it->second.active && it->second.managedBytes() == 0U)
    {
        m_producers.erase(it);
    }
}

void ManagedArena::rollbackWritableChargeLocked(const std::uint64_t producerId, const std::size_t bytes) noexcept
{
    m_globalWritableBytes -= bytes;
    const auto it = m_producers.find(producerId);
    if (it != m_producers.end())
    {
        it->second.writableBytes -= bytes;
        eraseRetiredProducerIfEmptyLocked(it);
    }
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::allocate(
    const std::uint64_t producerId, const std::size_t bytes, const std::size_t alignment) noexcept
{
    return allocateWithKind(ManagedBackingKind::Heap, producerId, bytes, alignment);
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::allocateShared(
    const std::uint64_t producerId, const std::size_t bytes, const std::size_t alignment) noexcept
{
    return allocateWithKind(ManagedBackingKind::Shared, producerId, bytes, alignment);
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::allocateWithKind(
    const ManagedBackingKind kind,
    const std::uint64_t producerId,
    const std::size_t bytes,
    const std::size_t alignment) noexcept
{
    const bool validSize = (kind == ManagedBackingKind::Shared)
        ? GraphicsSharedAllocation::canAllocateSize(bytes, alignment)
        : ManagedAllocation::canAllocateSize(bytes, alignment);
    if (!validSize)
    {
        return GraphicsFrameError::InvalidInput;
    }

    const std::thread::id callerThread = std::this_thread::get_id();
    ManagedArenaBlock* toFreeHead = nullptr;
    InFlightCreate inFlight{callerThread};

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        ProducerRecord& producer = producerIt->second;

        if (ManagedArenaBlock* reused = takeReusableIdleLocked(producer, kind, bytes, alignment))
        {
            const std::size_t capacity = reused->capacity();
            producer.idleBytes -= capacity;
            m_globalIdleBytes -= capacity;
            if (reused->isSharedBacking())
            {
                const std::size_t mapped = reused->mappedBytesForArena();
                producer.mappedIdleBytes -= mapped;
                m_globalMappedIdleBytes -= mapped;
            }
            producer.writableBytes += capacity;
            m_globalWritableBytes += capacity;
            reused->regrant(callerThread);
            linkWritableLocked(reused);
            return GraphicsAllocationRef::adoptNew(reused);
        }

        if (!ensureCapacityLocked(producer, bytes, toFreeHead))
        {
            return GraphicsFrameError::Capacity;
        }

        producer.writableBytes += bytes;
        m_globalWritableBytes += bytes;
        linkInFlightLocked(inFlight);
    }

    // Free trimmed idle blocks and allocate new backing storage outside the arena mutex.
    destroyFreeChain(toFreeHead);
    ManagedArenaBlock* created = nullptr;
    if (!shouldForceAllocationFailure())
    {
        if (kind == ManagedBackingKind::Shared)
        {
            created = GraphicsSharedAllocation::createForArena(
                weak_from_this(), m_domainId, producerId, bytes, alignment, 1U, callerThread);
        }
        else
        {
            created = ManagedAllocation::create(
                weak_from_this(), m_domainId, producerId, bytes, alignment, 1U, callerThread);
        }
    }

    bool commitOk = false;
    GraphicsFrameError error = GraphicsFrameError::Allocation;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        unlinkInFlightLocked(inFlight);

        if (created == nullptr)
        {
            rollbackWritableChargeLocked(producerId, bytes);
            error = GraphicsFrameError::Allocation;
        }
        else if (m_shuttingDown)
        {
            rollbackWritableChargeLocked(producerId, bytes);
            error = GraphicsFrameError::Disconnected;
        }
        else
        {
            const auto producerIt = m_producers.find(producerId);
            if (producerIt == m_producers.end() || !producerIt->second.active)
            {
                rollbackWritableChargeLocked(producerId, bytes);
                error = GraphicsFrameError::Disconnected;
            }
            else
            {
                if (created->isSharedBacking())
                {
                    const std::size_t mapped = created->mappedBytesForArena();
                    producerIt->second.mappedBytes += mapped;
                    m_globalMappedBytes += mapped;
                    ++producerIt->second.mappedRegions;
                    ++m_globalMappedRegions;
                }
                linkWritableLocked(created);
                commitOk = true;
            }
        }
        m_quiesceCv.notify_all();
    }

    if (!commitOk)
    {
        if (created != nullptr) created->destroySelf();
        return error;
    }
    return GraphicsAllocationRef::adoptNew(created);
}

void ManagedArena::addExternalChargeLocked(
    ProducerRecord& producer, const GraphicsAllocationOrigin origin, const std::size_t bytes,
    const std::size_t mappedBytes, const std::size_t mappedRegions) noexcept
{
    if (origin == GraphicsAllocationOrigin::Adopted)
    {
        producer.adoptedBytes += bytes;
        m_globalAdoptedBytes += bytes;
    }
    else
    {
        producer.borrowedBytes += bytes;
        m_globalBorrowedBytes += bytes;
    }
    producer.mappedBytes += mappedBytes;
    m_globalMappedBytes += mappedBytes;
    producer.mappedRegions += mappedRegions;
    m_globalMappedRegions += mappedRegions;
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::admitExternal(
    const std::uint64_t producerId, const GraphicsAllocationOrigin origin, const std::size_t bytes,
    const GraphicsFrameAllocator::ExternalAllocationFactory factory, void* const state) noexcept
{
    // Managed contexts admit Adopted vectors via factory; Borrowed storage enters through
    // GraphicsExternalBacking and admitExternal(const GraphicsAllocationRef&) so capacity is
    // attributed once per backing block rather than per span.
    if (factory == nullptr || bytes == 0U || origin != GraphicsAllocationOrigin::Adopted)
    {
        return GraphicsFrameError::InvalidInput;
    }

    ManagedArenaBlock* toFreeHead = nullptr;
    GraphicsResult<GraphicsAllocationRef> result(GraphicsFrameError::Disconnected);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        ProducerRecord& producer = producerIt->second;
        if (!ensureCapacityLocked(producer, bytes, toFreeHead))
        {
            return GraphicsFrameError::Capacity;
        }

        ManagedExternalAdmission* admission = shouldForceAllocationFailure()
            ? nullptr
            : ManagedExternalAdmission::create(m_domainId, weak_from_this(), producerId, origin, bytes, 0U, 0U);
        if (admission == nullptr)
        {
            result = GraphicsFrameError::Allocation;
        }
        else
        {
            GraphicsAllocation* innerRaw = factory(state);
            if (innerRaw == nullptr)
            {
                admission->destroySelf();
                result = GraphicsFrameError::Allocation;
            }
            else
            {
                GraphicsAllocationRef inner = GraphicsAllocationRef::adoptNew(innerRaw);
                if (inner->origin() != origin || inner->capacity() != bytes
                    || inner->state() != GraphicsAllocationState::Published
                    || !ManagedAllocator::installAdmission(inner, admission))
                {
                    admission->destroySelf();
                    result = GraphicsFrameError::InvalidInput;
                }
                else
                {
                    addExternalChargeLocked(producer, origin, bytes, 0U, 0U);
                    result = std::move(inner);
                }
            }
        }
    }

    destroyFreeChain(toFreeHead);
    return result;
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::admitExternal(
    const std::uint64_t producerId, const GraphicsAllocationRef& allocation) noexcept
{
    if (!allocation || !allocation->base() || allocation->capacity() == 0U
        || allocation->state() != GraphicsAllocationState::Published
        || (allocation->origin() != GraphicsAllocationOrigin::Adopted
            && allocation->origin() != GraphicsAllocationOrigin::Borrowed))
    {
        return GraphicsFrameError::InvalidInput;
    }

    ManagedArenaBlock* toFreeHead = nullptr;
    GraphicsResult<GraphicsAllocationRef> result(GraphicsFrameError::Disconnected);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        const std::uint64_t existingDomain = allocation->domainId();
        if (existingDomain == m_domainId)
        {
            return allocation;
        }
        if (existingDomain != 0U)
        {
            return GraphicsFrameError::InvalidInput;
        }

        const std::size_t bytes = allocation->capacity();
        const GraphicsAllocationOrigin allocOrigin = allocation->origin();
        const auto* sharedExt = dynamic_cast<const GraphicsSharedAllocation*>(allocation.get());
        const std::size_t extMappedBytes = sharedExt != nullptr ? sharedExt->mappedBytes() : 0U;
        const std::size_t extMappedRegions = sharedExt != nullptr ? 1U : 0U;

        ProducerRecord& producer = producerIt->second;
        if (!ensureCapacityLocked(producer, bytes, toFreeHead))
        {
            return GraphicsFrameError::Capacity;
        }

        ManagedExternalAdmission* admission = shouldForceAllocationFailure()
            ? nullptr
            : ManagedExternalAdmission::create(
                m_domainId, weak_from_this(), producerId, allocOrigin, bytes,
                extMappedBytes, extMappedRegions);
        if (admission == nullptr)
        {
            result = GraphicsFrameError::Allocation;
        }
        else if (!ManagedAllocator::installAdmission(allocation, admission))
        {
            admission->destroySelf();
            result = (allocation->domainId() == m_domainId)
                ? GraphicsResult<GraphicsAllocationRef>(allocation)
                : GraphicsResult<GraphicsAllocationRef>(GraphicsFrameError::InvalidInput);
        }
        else
        {
            addExternalChargeLocked(producer, allocOrigin, bytes, extMappedBytes, extMappedRegions);
            result = allocation;
        }
    }

    destroyFreeChain(toFreeHead);
    return result;
}

void ManagedArena::markPublished(ManagedArenaBlock* const allocation) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!unlinkWritableLocked(allocation)) return;

    const std::size_t bytes = allocation->capacity();
    m_globalWritableBytes -= bytes;
    m_globalPublishedBytes += bytes;

    const auto it = m_producers.find(allocation->producerId());
    if (it != m_producers.end())
    {
        it->second.writableBytes -= bytes;
        it->second.publishedBytes += bytes;
    }
    m_quiesceCv.notify_all();
}

bool ManagedArena::retireOrFree(ManagedArenaBlock* const allocation) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t bytes = allocation->capacity();
    const bool isShared = allocation->isSharedBacking();
    const std::size_t mapped = isShared ? allocation->mappedBytesForArena() : 0U;
    const bool wasWritable = unlinkWritableLocked(allocation);

    const auto it = m_producers.find(allocation->producerId());
    if (wasWritable)
    {
        m_globalWritableBytes -= bytes;
        if (it != m_producers.end()) it->second.writableBytes -= bytes;
        m_quiesceCv.notify_all();
    }
    else
    {
        m_globalPublishedBytes -= bytes;
        if (it != m_producers.end()) it->second.publishedBytes -= bytes;
    }

    if (!m_shuttingDown && it != m_producers.end() && it->second.active)
    {
        insertIdleSortedLocked(it->second, allocation);
        it->second.idleBytes += bytes;
        m_globalIdleBytes += bytes;
        if (isShared)
        {
            it->second.mappedIdleBytes += mapped;
            m_globalMappedIdleBytes += mapped;
        }
        return true;
    }

    if (isShared)
    {
        m_globalMappedBytes -= mapped;
        --m_globalMappedRegions;
        if (it != m_producers.end())
        {
            it->second.mappedBytes -= mapped;
            --it->second.mappedRegions;
        }
    }
    if (it != m_producers.end())
    {
        eraseRetiredProducerIfEmptyLocked(it);
    }
    return false;
}

void ManagedArena::releaseExternal(
    const std::uint64_t producerId, const GraphicsAllocationOrigin origin, const std::size_t bytes,
    const std::size_t mappedBytes, const std::size_t mappedRegions) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (origin == GraphicsAllocationOrigin::Adopted)
    {
        m_globalAdoptedBytes -= bytes;
    }
    else
    {
        m_globalBorrowedBytes -= bytes;
    }
    m_globalMappedBytes -= mappedBytes;
    m_globalMappedRegions -= mappedRegions;

    const auto it = m_producers.find(producerId);
    if (it != m_producers.end())
    {
        if (origin == GraphicsAllocationOrigin::Adopted)
        {
            it->second.adoptedBytes -= bytes;
        }
        else
        {
            it->second.borrowedBytes -= bytes;
        }
        it->second.mappedBytes -= mappedBytes;
        it->second.mappedRegions -= mappedRegions;
        eraseRetiredProducerIfEmptyLocked(it);
    }
}

GraphicsEngineStats ManagedArena::stats() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    GraphicsEngineStats out;
    out.globalBudgetBytes = m_globalBudgetBytes;
    out.writableBytes = m_globalWritableBytes;
    out.publishedBytes = m_globalPublishedBytes;
    out.idleBytes = m_globalIdleBytes;
    out.adoptedBytes = m_globalAdoptedBytes;
    out.borrowedBytes = m_globalBorrowedBytes;
    out.managedBytes = m_globalWritableBytes + m_globalPublishedBytes + m_globalIdleBytes
                       + m_globalAdoptedBytes + m_globalBorrowedBytes;
    out.mappedBytes = m_globalMappedBytes;
    out.mappedIdleBytes = m_globalMappedIdleBytes;
    out.mappedRegions = m_globalMappedRegions;
    out.activeProducers = m_activeProducers;
    out.attachedViewers = m_viewers.size();
    out.producers.reserve(m_producers.size());
    for (const auto& [id, producer] : m_producers)
    {
        GraphicsProducerStats pStats;
        pStats.id = id;
        pStats.name = producer.name;
        pStats.reservedBytes = producer.reservedBytes;
        pStats.maxBytes = producer.maxBytes;
        pStats.writableBytes = producer.writableBytes;
        pStats.publishedBytes = producer.publishedBytes;
        pStats.idleBytes = producer.idleBytes;
        pStats.adoptedBytes = producer.adoptedBytes;
        pStats.borrowedBytes = producer.borrowedBytes;
        pStats.managedBytes = producer.managedBytes();
        pStats.mappedBytes = producer.mappedBytes;
        pStats.mappedIdleBytes = producer.mappedIdleBytes;
        pStats.mappedRegions = producer.mappedRegions;
        out.producers.push_back(std::move(pStats));
    }
    std::sort(out.producers.begin(), out.producers.end(),
              [](const GraphicsProducerStats& lhs, const GraphicsProducerStats& rhs) {
                  return lhs.id < rhs.id;
              });
    return out;
}

void ManagedArena::beginShutdown() noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_shuttingDown = true;
}

void ManagedArena::shutdown() noexcept
{
    ManagedArenaBlock* toFreeHead = nullptr;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_shuttingDown = true;
        const std::thread::id selfThread = std::this_thread::get_id();
        m_quiesceCv.wait(lock, [&]() noexcept {
            for (const InFlightCreate* cur = m_inFlightHead; cur != nullptr; cur = cur->next)
            {
                if (cur->threadId != selfThread) return false;
            }
            for (const ManagedArenaBlock* cur = m_writableHead; cur != nullptr; cur = cur->m_next)
            {
                if (cur->reserveThread() != selfThread) return false;
            }
            return true;
        });

        m_viewers.clear();
        m_activeProducers = 0;
        m_totalReservedBytes = 0;

        for (auto it = m_producers.begin(); it != m_producers.end();)
        {
            ProducerRecord& producer = it->second;
            producer.active = false;
            producer.reservedBytes = 0;
            while (producer.idleHead != nullptr)
            {
                ManagedArenaBlock* block = producer.idleHead;
                unlinkIdleLocked(producer, block);
                deductIdleBlockLocked(producer, block);
                pushToFreeChain(toFreeHead, block);
            }
            if (producer.managedBytes() == 0U)
            {
                it = m_producers.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    destroyFreeChain(toFreeHead);
}

GraphicsResult<GraphicsAllocationRef> SharedArenaAccess::allocateShared(
    const GraphicsProducer& producer,
    const std::size_t bytes,
    const std::size_t alignment) noexcept
{
    auto arena = producer.m_arena.lock();
    if (!arena || producer.m_id == 0U) return GraphicsFrameError::Disconnected;
    return arena->allocateShared(producer.m_id, bytes, alignment);
}

GraphicsFrameContext SharedArenaAccess::createSharedContext(const GraphicsProducer& producer)
{
    auto arena = producer.m_arena.lock();
    if (!arena || producer.m_id == 0U) return GraphicsFrameContext(nullptr);
    auto allocator = std::make_shared<ManagedAllocator>(
        producer.m_arena, producer.m_id, arena->domainId(), ManagedBackingKind::Shared);
    return GraphicsFrameContext(std::move(allocator));
}

} // namespace graphics_backend_detail

GraphicsProducer::GraphicsProducer(
    const std::uint64_t id, std::string name,
    std::weak_ptr<graphics_backend_detail::ManagedArena> arena,
    GraphicsFrameContext context) noexcept
    : m_id(id)
    , m_name(std::move(name))
    , m_arena(std::move(arena))
    , m_context(std::move(context))
{
}

GraphicsProducer::GraphicsProducer(GraphicsProducer&& other) noexcept
    : m_id(std::exchange(other.m_id, 0U))
    , m_name(std::move(other.m_name))
    , m_arena(std::move(other.m_arena))
    , m_context(std::move(other.m_context))
{
    other.m_context = GraphicsFrameContext(nullptr);
}

GraphicsProducer& GraphicsProducer::operator=(GraphicsProducer&& other) noexcept
{
    if (this != &other)
    {
        unregister();
        m_id = std::exchange(other.m_id, 0U);
        m_name = std::move(other.m_name);
        m_arena = std::move(other.m_arena);
        m_context = std::move(other.m_context);
        other.m_context = GraphicsFrameContext(nullptr);
    }
    return *this;
}

GraphicsProducer::~GraphicsProducer()
{
    unregister();
}

bool GraphicsProducer::isActive() const noexcept
{
    if (m_id == 0U) return false;
    auto arena = m_arena.lock();
    return arena && arena->isProducerActive(m_id);
}

void GraphicsProducer::unregister() noexcept
{
    if (m_id != 0U)
    {
        if (auto arena = m_arena.lock())
        {
            arena->unregisterProducer(m_id);
        }
        m_id = 0U;
    }
    m_name.clear();
    m_arena.reset();
    m_context = GraphicsFrameContext(nullptr);
}

GraphicsViewerRegistration::GraphicsViewerRegistration(
    const std::uint64_t id, std::string name,
    std::weak_ptr<graphics_backend_detail::ManagedArena> arena) noexcept
    : m_id(id)
    , m_name(std::move(name))
    , m_arena(std::move(arena))
{
}

GraphicsViewerRegistration::GraphicsViewerRegistration(GraphicsViewerRegistration&& other) noexcept
    : m_id(std::exchange(other.m_id, 0U))
    , m_name(std::move(other.m_name))
    , m_arena(std::move(other.m_arena))
{
}

GraphicsViewerRegistration& GraphicsViewerRegistration::operator=(GraphicsViewerRegistration&& other) noexcept
{
    if (this != &other)
    {
        detach();
        m_id = std::exchange(other.m_id, 0U);
        m_name = std::move(other.m_name);
        m_arena = std::move(other.m_arena);
    }
    return *this;
}

GraphicsViewerRegistration::~GraphicsViewerRegistration()
{
    detach();
}

bool GraphicsViewerRegistration::isAttached() const noexcept
{
    if (m_id == 0U) return false;
    auto arena = m_arena.lock();
    return arena && arena->hasViewer(m_id);
}

void GraphicsViewerRegistration::detach() noexcept
{
    if (m_id != 0U)
    {
        if (auto arena = m_arena.lock())
        {
            arena->detachViewer(m_id);
        }
        m_id = 0U;
    }
    m_name.clear();
    m_arena.reset();
}

GraphicsEngine::GraphicsEngine(const Config config)
    : m_arena(std::make_shared<graphics_backend_detail::ManagedArena>(config.globalBudgetBytes))
{
}

GraphicsEngine::~GraphicsEngine()
{
    if (m_arena)
    {
        m_arena->shutdown();
        m_arena.reset();
    }
}

GraphicsResult<GraphicsProducer> GraphicsEngine::registerProducer(GraphicsProducerConfig config)
{
    auto registered = m_arena->registerProducer(std::move(config));
    if (!registered) return registered.error();
    auto [id, name] = std::move(registered).value();
    auto allocator = std::make_shared<graphics_backend_detail::ManagedAllocator>(
        m_arena, id, m_arena->domainId());
    GraphicsFrameContext context(std::move(allocator));
    return GraphicsProducer(id, std::move(name), m_arena, std::move(context));
}

GraphicsViewerRegistration GraphicsEngine::attachViewer(GraphicsViewerInfo info)
{
    std::string viewerName = info.name;
    const std::uint64_t id = m_arena->attachViewer(std::move(info.name));
    if (id == 0U) return {};
    return GraphicsViewerRegistration(id, std::move(viewerName), m_arena);
}

GraphicsEngineStats GraphicsEngine::stats() const
{
    return m_arena->stats();
}

void GraphicsEngine::beginShutdown() noexcept
{
    if (m_arena)
    {
        m_arena->beginShutdown();
    }
}
