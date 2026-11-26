#include "backend/GraphicsEngine.h"
#include "backend/GraphicsEngineTestHooks.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

thread_local bool gForceAllocationFailure = false;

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

namespace graphics_backend_detail {

class ManagedAllocation;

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

    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> allocate(
        std::uint64_t producerId, std::size_t bytes, std::size_t alignment) noexcept;
    [[nodiscard]] GraphicsResult<GraphicsAllocationRef> admitExternal(
        std::uint64_t producerId, GraphicsAllocationOrigin origin, std::size_t bytes,
        GraphicsFrameAllocator::ExternalAllocationFactory factory, void* state) noexcept;

    void markPublished(ManagedAllocation* allocation) noexcept;
    /** Returns true if the block was retained in the idle pool; false means caller must free it. */
    [[nodiscard]] bool retireOrFree(ManagedAllocation* allocation) noexcept;
    void releaseExternal(std::uint64_t producerId, GraphicsAllocationOrigin origin, std::size_t bytes) noexcept;

    [[nodiscard]] GraphicsEngineStats stats() const;
    void beginShutdown() noexcept;
    void shutdown() noexcept;

private:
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

        std::map<std::size_t, std::vector<ManagedAllocation*>> idlePool;

        [[nodiscard]] std::size_t activeNonIdleBytes() const noexcept
        {
            return writableBytes + publishedBytes + adoptedBytes + borrowedBytes;
        }
        [[nodiscard]] std::size_t managedBytes() const noexcept
        {
            return activeNonIdleBytes() + idleBytes;
        }
    };

    [[nodiscard]] ManagedAllocation* takeReusableIdleLocked(
        ProducerRecord& producer, std::size_t requestedBytes, std::size_t alignment) noexcept;
    [[nodiscard]] bool ensureCapacityLocked(
        ProducerRecord& requester, std::size_t neededBytes, std::vector<ManagedAllocation*>& toFree) noexcept;
    [[nodiscard]] ManagedAllocation* popLargestIdleBlockLocked(ProducerRecord& producer) noexcept;
    [[nodiscard]] ManagedAllocation* popTrimmableOtherBlockLocked(ProducerRecord& producer) noexcept;
    [[nodiscard]] std::size_t computeOtherCommittedLocked(std::uint64_t requesterId) const noexcept;
    void eraseRetiredProducerIfEmptyLocked(std::unordered_map<std::uint64_t, ProducerRecord>::iterator it) noexcept;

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

    std::unordered_map<std::uint64_t, ProducerRecord> m_producers;
    std::unordered_map<std::uint64_t, std::string> m_viewers;
    std::unordered_set<const ManagedAllocation*> m_writableAllocations;
};

/** Aligned heap block granted by ManagedArena and surviving backend destruction. */
class ManagedAllocation final : public GraphicsAllocation
{
public:
    [[nodiscard]] static ManagedAllocation* create(
        std::weak_ptr<ManagedArena> arena, const std::uint64_t producerId,
        const std::size_t bytes, const std::size_t alignment, const std::uint32_t generation) noexcept
    {
        if (gForceAllocationFailure) return nullptr;
        const std::size_t effectiveAlign = std::max(alignment, alignof(ManagedAllocation));
        const std::size_t header = graphics_allocation_detail::roundUp(sizeof(ManagedAllocation), effectiveAlign);
        if (bytes > (std::numeric_limits<std::size_t>::max)() - header) return nullptr;
        void* raw = ::operator new(header + bytes, std::align_val_t(effectiveAlign), std::nothrow);
        if (raw == nullptr) return nullptr;
        auto* data = static_cast<std::byte*>(raw) + header;
        return ::new (raw) ManagedAllocation(std::move(arena), producerId, data, bytes, effectiveAlign, generation);
    }

    [[nodiscard]] static bool canAllocateSize(const std::size_t bytes, const std::size_t alignment) noexcept
    {
        if (bytes == 0U || !isPowerOfTwo(alignment)) return false;
        const std::size_t effectiveAlign = std::max(alignment, alignof(ManagedAllocation));
        const std::size_t header = graphics_allocation_detail::roundUp(sizeof(ManagedAllocation), effectiveAlign);
        return bytes <= (std::numeric_limits<std::size_t>::max)() - header;
    }

    [[nodiscard]] std::uint64_t producerId() const noexcept { return m_producerId; }
    [[nodiscard]] std::thread::id reserveThread() const noexcept { return m_reserveThread; }

    void prepareForGrant(const std::thread::id reserveThread) noexcept
    {
        m_reserveThread = reserveThread;
    }

    void regrant(const std::thread::id reserveThread) noexcept
    {
        m_reserveThread = reserveThread;
        resetForRegrant(generation() + 1U);
    }

    void destroySelf() noexcept
    {
        const std::size_t alignment = m_alignment;
        this->~ManagedAllocation();
        ::operator delete(static_cast<void*>(this), std::align_val_t(alignment));
    }

private:
    ManagedAllocation(std::weak_ptr<ManagedArena> arena, const std::uint64_t producerId, std::byte* data,
                      const std::size_t bytes, const std::size_t alignment, const std::uint32_t generation) noexcept
        : GraphicsAllocation(data, bytes, GraphicsAllocationOrigin::Managed, generation,
                             GraphicsAllocationState::Writable)
        , m_arena(std::move(arena))
        , m_producerId(producerId)
        , m_alignment(alignment)
        , m_reserveThread(std::this_thread::get_id())
    {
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

    std::weak_ptr<ManagedArena> m_arena;
    std::uint64_t m_producerId = 0;
    std::size_t m_alignment = 0;
    std::thread::id m_reserveThread;
};

/** Wraps an Adopted or Borrowed allocation with arena budget release on last drop. */
class ManagedExternalAllocation final : public GraphicsAllocation
{
public:
    [[nodiscard]] static ManagedExternalAllocation* create(
        GraphicsAllocationRef inner, std::weak_ptr<ManagedArena> arena, const std::uint64_t producerId,
        const GraphicsAllocationOrigin origin, const std::size_t capacityBytes) noexcept
    {
        if (!inner) return nullptr;
        return new (std::nothrow) ManagedExternalAllocation(
            std::move(inner), std::move(arena), producerId, origin, capacityBytes);
    }

private:
    ManagedExternalAllocation(GraphicsAllocationRef inner, std::weak_ptr<ManagedArena> arena,
                              const std::uint64_t producerId, const GraphicsAllocationOrigin origin,
                              const std::size_t capacityBytes) noexcept
        : GraphicsAllocation(const_cast<std::byte*>(inner->base()), capacityBytes, origin, 1U,
                             GraphicsAllocationState::Published)
        , m_inner(std::move(inner))
        , m_arena(std::move(arena))
        , m_producerId(producerId)
    {
    }

    void destroy() noexcept override
    {
        std::weak_ptr<ManagedArena> arenaWeak = std::move(m_arena);
        const std::uint64_t producerId = m_producerId;
        const GraphicsAllocationOrigin allocOrigin = origin();
        const std::size_t bytes = capacity();
        m_inner = {};
        if (auto arena = arenaWeak.lock())
        {
            arena->releaseExternal(producerId, allocOrigin, bytes);
        }
        delete this;
    }

    GraphicsAllocationRef m_inner;
    std::weak_ptr<ManagedArena> m_arena;
    std::uint64_t m_producerId = 0;
};

class ManagedAllocator final : public GraphicsFrameAllocator
{
public:
    ManagedAllocator(std::weak_ptr<ManagedArena> arena, const std::uint64_t producerId) noexcept
        : m_arena(std::move(arena)), m_producerId(producerId)
    {
    }

    GraphicsResult<GraphicsAllocationRef> allocate(const std::size_t bytes,
                                                   const std::size_t alignment) noexcept override
    {
        auto arena = m_arena.lock();
        if (!arena) return GraphicsFrameError::Disconnected;
        return arena->allocate(m_producerId, bytes, alignment);
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationOrigin origin, const std::size_t bytes,
        const ExternalAllocationFactory factory, void* const state) noexcept override
    {
        auto arena = m_arena.lock();
        if (!arena) return GraphicsFrameError::Disconnected;
        return arena->admitExternal(m_producerId, origin, bytes, factory, state);
    }

private:
    std::weak_ptr<ManagedArena> m_arena;
    std::uint64_t m_producerId = 0;
};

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
    ProducerRecord record;
    record.id = id;
    record.name = config.name;
    record.reservedBytes = config.reservedBytes;
    record.maxBytes = config.maxBytes;
    record.active = true;
    m_totalReservedBytes += config.reservedBytes;
    ++m_activeProducers;
    m_producers.emplace(id, std::move(record));
    return std::pair<std::uint64_t, std::string>{id, std::move(config.name)};
}

void ManagedArena::unregisterProducer(const std::uint64_t producerId) noexcept
{
    std::vector<ManagedAllocation*> toFree;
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
        for (auto& [capacity, blocks] : producer.idlePool)
        {
            for (ManagedAllocation* block : blocks)
            {
                toFree.push_back(block);
            }
        }
        producer.idlePool.clear();
        m_globalIdleBytes -= producer.idleBytes;
        producer.idleBytes = 0;
        eraseRetiredProducerIfEmptyLocked(it);
    }
    for (ManagedAllocation* block : toFree)
    {
        block->destroySelf();
    }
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

ManagedAllocation* ManagedArena::takeReusableIdleLocked(
    ProducerRecord& producer, const std::size_t requestedBytes, const std::size_t alignment) noexcept
{
    const std::size_t maxCap = maxReusableCapacity(requestedBytes);
    for (auto it = producer.idlePool.lower_bound(requestedBytes);
         it != producer.idlePool.end() && it->first <= maxCap;)
    {
        auto& blocks = it->second;
        for (std::size_t i = blocks.size(); i > 0U; --i)
        {
            ManagedAllocation* candidate = blocks[i - 1U];
            if (reinterpret_cast<std::uintptr_t>(candidate->base()) % alignment == 0U)
            {
                blocks.erase(blocks.begin() + static_cast<std::ptrdiff_t>(i - 1U));
                if (blocks.empty()) producer.idlePool.erase(it);
                return candidate;
            }
        }
        ++it;
    }
    return nullptr;
}

ManagedAllocation* ManagedArena::popLargestIdleBlockLocked(ProducerRecord& producer) noexcept
{
    if (producer.idlePool.empty()) return nullptr;
    auto it = std::prev(producer.idlePool.end());
    ManagedAllocation* block = it->second.back();
    it->second.pop_back();
    if (it->second.empty()) producer.idlePool.erase(it);
    producer.idleBytes -= block->capacity();
    m_globalIdleBytes -= block->capacity();
    return block;
}

ManagedAllocation* ManagedArena::popTrimmableOtherBlockLocked(ProducerRecord& producer) noexcept
{
    if (!producer.active || producer.managedBytes() <= producer.reservedBytes || producer.idlePool.empty())
        return nullptr;

    const std::size_t managed = producer.managedBytes();
    // Prefer the largest block that keeps the producer at or above its reserved floor.
    for (auto it = producer.idlePool.end(); it != producer.idlePool.begin();)
    {
        --it;
        if (managed >= it->first && managed - it->first >= producer.reservedBytes)
        {
            ManagedAllocation* block = it->second.back();
            it->second.pop_back();
            if (it->second.empty()) producer.idlePool.erase(it);
            producer.idleBytes -= block->capacity();
            m_globalIdleBytes -= block->capacity();
            return block;
        }
    }

    // All idle blocks cross the reserved floor individually; trim the smallest overshoot.
    auto smallest = producer.idlePool.begin();
    ManagedAllocation* block = smallest->second.back();
    smallest->second.pop_back();
    if (smallest->second.empty()) producer.idlePool.erase(smallest);
    producer.idleBytes -= block->capacity();
    m_globalIdleBytes -= block->capacity();
    return block;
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
    ProducerRecord& requester, const std::size_t neededBytes, std::vector<ManagedAllocation*>& toFree) noexcept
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
        ManagedAllocation* block = popLargestIdleBlockLocked(requester);
        if (block == nullptr) return false;
        toFree.push_back(block);
    }

    while (requester.managedBytes() + neededBytes + computeOtherCommittedLocked(requester.id) > m_globalBudgetBytes)
    {
        bool trimmedOther = false;
        for (auto& [id, producer] : m_producers)
        {
            if (id == requester.id) continue;
            if (ManagedAllocation* block = popTrimmableOtherBlockLocked(producer))
            {
                toFree.push_back(block);
                trimmedOther = true;
                break;
            }
        }
        if (!trimmedOther)
        {
            ManagedAllocation* block = popLargestIdleBlockLocked(requester);
            if (block == nullptr) return false;
            toFree.push_back(block);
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

GraphicsResult<GraphicsAllocationRef> ManagedArena::allocate(
    const std::uint64_t producerId, const std::size_t bytes, const std::size_t alignment) noexcept
{
    if (!ManagedAllocation::canAllocateSize(bytes, alignment))
    {
        return GraphicsFrameError::InvalidInput;
    }

    std::vector<ManagedAllocation*> toFree;
    GraphicsResult<GraphicsAllocationRef> result(GraphicsFrameError::Disconnected);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        ProducerRecord& producer = producerIt->second;
        const std::thread::id callerThread = std::this_thread::get_id();

        if (ManagedAllocation* reused = takeReusableIdleLocked(producer, bytes, alignment))
        {
            const std::size_t capacity = reused->capacity();
            producer.idleBytes -= capacity;
            m_globalIdleBytes -= capacity;
            producer.writableBytes += capacity;
            m_globalWritableBytes += capacity;
            reused->regrant(callerThread);
            m_writableAllocations.insert(reused);
            return GraphicsAllocationRef::adoptNew(reused);
        }

        if (!ensureCapacityLocked(producer, bytes, toFree))
        {
            return GraphicsFrameError::Capacity;
        }

        ManagedAllocation* created = ManagedAllocation::create(
            weak_from_this(), producerId, bytes, alignment, 1U);
        if (created == nullptr)
        {
            result = GraphicsFrameError::Allocation;
        }
        else
        {
            created->prepareForGrant(callerThread);
            producer.writableBytes += bytes;
            m_globalWritableBytes += bytes;
            m_writableAllocations.insert(created);
            result = GraphicsAllocationRef::adoptNew(created);
        }
    }

    for (ManagedAllocation* block : toFree)
    {
        block->destroySelf();
    }
    return result;
}

GraphicsResult<GraphicsAllocationRef> ManagedArena::admitExternal(
    const std::uint64_t producerId, const GraphicsAllocationOrigin origin, const std::size_t bytes,
    const GraphicsFrameAllocator::ExternalAllocationFactory factory, void* const state) noexcept
{
    if (factory == nullptr || bytes == 0U
        || (origin != GraphicsAllocationOrigin::Adopted && origin != GraphicsAllocationOrigin::Borrowed))
    {
        return GraphicsFrameError::InvalidInput;
    }

    std::vector<ManagedAllocation*> toFree;
    GraphicsResult<GraphicsAllocationRef> result(GraphicsFrameError::Disconnected);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shuttingDown) return GraphicsFrameError::Disconnected;
        const auto producerIt = m_producers.find(producerId);
        if (producerIt == m_producers.end() || !producerIt->second.active)
            return GraphicsFrameError::Disconnected;

        ProducerRecord& producer = producerIt->second;
        if (!ensureCapacityLocked(producer, bytes, toFree))
        {
            return GraphicsFrameError::Capacity;
        }

        GraphicsAllocation* innerRaw = gForceAllocationFailure ? nullptr : factory(state);
        if (innerRaw == nullptr)
        {
            result = GraphicsFrameError::Allocation;
        }
        else
        {
            GraphicsAllocationRef inner = GraphicsAllocationRef::adoptNew(innerRaw);
            ManagedExternalAllocation* wrapped = ManagedExternalAllocation::create(
                std::move(inner), weak_from_this(), producerId, origin, bytes);
            if (wrapped == nullptr)
            {
                result = GraphicsFrameError::Allocation;
            }
            else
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
                result = GraphicsAllocationRef::adoptNew(wrapped);
            }
        }
    }

    for (ManagedAllocation* block : toFree)
    {
        block->destroySelf();
    }
    return result;
}

void ManagedArena::markPublished(ManagedAllocation* const allocation) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_writableAllocations.erase(allocation) == 0U) return;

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

bool ManagedArena::retireOrFree(ManagedAllocation* const allocation) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t bytes = allocation->capacity();
    const bool wasWritable = m_writableAllocations.erase(allocation) > 0U;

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
        it->second.idlePool[bytes].push_back(allocation);
        it->second.idleBytes += bytes;
        m_globalIdleBytes += bytes;
        return true;
    }

    if (it != m_producers.end())
    {
        eraseRetiredProducerIfEmptyLocked(it);
    }
    return false;
}

void ManagedArena::releaseExternal(
    const std::uint64_t producerId, const GraphicsAllocationOrigin origin, const std::size_t bytes) noexcept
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
    std::vector<ManagedAllocation*> toFree;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_shuttingDown = true;
        const std::thread::id selfThread = std::this_thread::get_id();
        m_quiesceCv.wait(lock, [&]() noexcept {
            for (const ManagedAllocation* writable : m_writableAllocations)
            {
                if (writable->reserveThread() != selfThread) return false;
            }
            return true;
        });

        m_viewers.clear();
        m_activeProducers = 0;
        m_totalReservedBytes = 0;
        m_globalIdleBytes = 0;

        for (auto it = m_producers.begin(); it != m_producers.end();)
        {
            ProducerRecord& producer = it->second;
            producer.active = false;
            producer.reservedBytes = 0;
            for (auto& [capacity, blocks] : producer.idlePool)
            {
                for (ManagedAllocation* block : blocks)
                {
                    toFree.push_back(block);
                }
            }
            producer.idlePool.clear();
            producer.idleBytes = 0;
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

    for (ManagedAllocation* block : toFree)
    {
        block->destroySelf();
    }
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
    auto allocator = std::make_shared<graphics_backend_detail::ManagedAllocator>(m_arena, id);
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
