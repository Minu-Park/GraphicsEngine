#pragma once

/**
 * @file ManagedArenaBlock.h
 * @brief Backend-private base class unifying heap and mapping-backed arena blocks.
 *
 * ManagedArena manages both ManagedAllocation
 * (in-process heap) and GraphicsSharedAllocation (IPC mapping-backed) under
 * the same mutex, budget limits, writable tracking, and per-producer idle list
 * while keeping their idle reuse pools strictly segregated by BackingKind.
 */

#include "backend/GraphicsEngine.h"
#include "GraphicsEngineBackendExport.h"
#include "engine/GraphicsFrameInternals.h"
#include "backend/GraphicsMemoryBudget.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <utility>

class GraphicsSharedAllocation;

namespace graphics_backend_detail {

class BrokerArenaEventBatch;
class ManagedArena;
struct SharedArenaAccess;

enum class ManagedBackingKind : std::uint8_t
{
    Heap = 0,
    Shared = 1
};

enum class BrokerArenaEventKind : std::uint8_t
{
    BecameIdle = 1,
    Freed = 2,
    /** A fixed buffer-set backing lost its last reader while the set is still active; regrant it to its set. */
    FixedReturned = 3
};

struct BrokerArenaEvent final
{
    std::uint64_t allocationId = 0;
    BrokerArenaEventKind kind = BrokerArenaEventKind::Freed;
    std::uint64_t arenaSeq = 0;
};

enum class BudgetAdmissionState : std::uint8_t { Unavailable, Blocked, Admissible };

struct BrokerBudgetEvent final
{
    std::uint64_t revision = 0;
    std::size_t previousCeiling = 0;
    std::size_t ceiling = 0;
    BudgetAdmissionState previousState = BudgetAdmissionState::Unavailable;
    BudgetAdmissionState state = BudgetAdmissionState::Unavailable;
    MemoryPressure pressure = MemoryPressure::Normal;
    bool capacityAvailable = false;
    bool reclaimNeeded = false;
    /** Arena reclaim target T for this event (never below the Adaptive floor); 0 means no bound was carried. */
    std::size_t reclaimTarget = 0;
    /** Payload charge above T at emission, saturating at 0. */
    std::size_t reclaimExcess = 0;
    GraphicsResourceEvidence evidence;
};

class BrokerArenaObserver
{
public:
    virtual ~BrokerArenaObserver() = default;
    /** Delivered outside the arena lock, on the budget sampler context. */
    virtual void onArenaBudgetEvent(const BrokerBudgetEvent&) noexcept {}
    virtual void onArenaBackingEvent(
        std::uint64_t allocationId,
        BrokerArenaEventKind kind,
        std::uint64_t arenaSeq) noexcept = 0;
};

class GRAPHICSENGINEBACKEND_EXPORT ManagedArenaBlock : public GraphicsAllocation
{
protected:
    ManagedArenaBlock(
        std::weak_ptr<ManagedArena> arena,
        const std::uint64_t domainId,
        const std::uint64_t producerId,
        std::byte* const base,
        const std::size_t capacity,
        const std::uint32_t generation,
        const GraphicsAllocationOrigin origin,
        const GraphicsAllocationState state,
        const std::thread::id reserveThread,
        const ManagedBackingKind backingKind) noexcept
        : GraphicsAllocation(base, capacity, origin, generation, state, domainId)
        , m_arena(std::move(arena))
        , m_producerId(producerId)
        , m_reserveThread(reserveThread)
        , m_backingKind(backingKind)
    {
    }

    ~ManagedArenaBlock() override = default;

    /** Holds its commitment through actual backing destruction, including deferred event batches. */
    void destroyAccounted() noexcept;


    std::weak_ptr<ManagedArena> m_arena;
    std::uint64_t m_producerId = 0;
    std::thread::id m_reserveThread{};

private:
    friend class BrokerArenaEventBatch;
    friend class ManagedArena;
    friend class ::GraphicsSharedAllocation;
    friend struct SharedArenaAccess;

    [[nodiscard]] std::uint64_t producerId() const noexcept { return m_producerId; }
    [[nodiscard]] std::thread::id reserveThread() const noexcept { return m_reserveThread; }
    [[nodiscard]] ManagedBackingKind backingKind() const noexcept { return m_backingKind; }
    [[nodiscard]] bool isSharedBacking() const noexcept { return m_backingKind == ManagedBackingKind::Shared; }

    [[nodiscard]] virtual std::size_t mappedBytesForArena() const noexcept { return 0U; }
    virtual void regrant(std::thread::id reserveThread) noexcept = 0;
    virtual void destroySelf() noexcept = 0;

    ManagedArenaBlock* m_prev = nullptr;
    ManagedArenaBlock* m_next = nullptr;
    ManagedArenaBlock* m_brokerPrev = nullptr;
    ManagedArenaBlock* m_brokerNext = nullptr;
    ManagedArenaBlock* m_eventNext = nullptr;
    bool m_inWritableList = false;
    bool m_inIdleList = false;
    bool m_inBrokerList = false;
    bool m_brokerManaged = false;
    bool m_pendingBrokerFreeNotify = false;
    bool m_brokerPinned = false;
    bool m_brokerQuarantined = false;
    bool m_brokerRetired = false;
    // Quarantined with no references left: the arena keeps it mapped and charged until the broker clears quarantine.
    bool m_brokerQuarantineHeld = false;
    // Fixed buffer-set backing: pinned to its set while active, never placed on the trimmable idle list.
    bool m_brokerFixedSet = false;
    // Fixed buffer-set backing with no references left, waiting for its set to regrant or retire it.
    bool m_brokerFixedHeld = false;
    ManagedBackingKind m_backingKind = ManagedBackingKind::Heap;
    std::uint64_t m_brokerId = 0;
    std::uint64_t m_brokerAllocationId = 0;
    std::uint64_t m_brokerPinEpoch = 0;
    std::uint64_t m_brokerArenaSeq = 0;
    std::weak_ptr<BrokerArenaObserver> m_brokerObserver;
    std::size_t m_commitmentBytes = 0;
    std::size_t m_reflectedSectionBytes = 0;
    bool m_destructionPending = false;
};

/**
 * Allocation-free batch of broker arena events returned across the arena mutex boundary.
 * Inline entries carry immediate stack events (such as BecameIdle/Freed from retireOrFree);
 * detached freed blocks are owned via intrusive m_eventNext until the consumer clears the batch.
 */
class GRAPHICSENGINEBACKEND_EXPORT BrokerArenaEventBatch final
{
public:
    static constexpr std::size_t kInlineEventCapacity = 8;

    BrokerArenaEventBatch() noexcept = default;
    ~BrokerArenaEventBatch();
    BrokerArenaEventBatch(const BrokerArenaEventBatch&) = delete;
    BrokerArenaEventBatch& operator=(const BrokerArenaEventBatch&) = delete;
    BrokerArenaEventBatch(BrokerArenaEventBatch&& other) noexcept;
    BrokerArenaEventBatch& operator=(BrokerArenaEventBatch&& other) noexcept;

    [[nodiscard]] bool empty() const noexcept
    {
        return m_inlineCount == 0U && m_freedHead == nullptr;
    }

    void pushInlineEvent(BrokerArenaEvent ev) noexcept
    {
        if (m_inlineCount < kInlineEventCapacity)
        {
            m_inlineEvents[m_inlineCount++] = ev;
        }
    }

    void pushFreedBlock(ManagedArenaBlock* block) noexcept;
    /**
     * @brief Reports held Freed events to their observers and destroys the blocks.
     * @details Used when an operation cannot return this batch to its caller, for
     *          example when backing creation fails after evicting idle blocks.
     */
    void notifyAndDestroyFreedBlocks() noexcept;
    void clear() noexcept;

    template <typename Fn>
    void forEach(Fn&& fn) const noexcept
    {
        for (std::size_t i = 0; i < m_inlineCount; ++i)
        {
            fn(m_inlineEvents[i]);
        }
        for (const ManagedArenaBlock* cur = m_freedHead; cur != nullptr; cur = cur->m_eventNext)
        {
            fn(BrokerArenaEvent{
                cur->m_brokerAllocationId,
                BrokerArenaEventKind::Freed,
                cur->m_brokerArenaSeq
            });
        }
    }

private:
    std::array<BrokerArenaEvent, kInlineEventCapacity> m_inlineEvents{};
    std::size_t m_inlineCount = 0;
    ManagedArenaBlock* m_freedHead = nullptr;
    ManagedArenaBlock* m_freedTail = nullptr;
};

/** Marks @p allocation Published in @p arena; a null arena is ignored. */
void notifyArenaPublished(const std::shared_ptr<ManagedArena>& arena, ManagedArenaBlock* allocation) noexcept;
/** Returns true when @p arena took @p allocation back for reuse or retirement; false leaves it to the caller. */
[[nodiscard]] bool retireOrFreeInArena(
    const std::shared_ptr<ManagedArena>& arena, ManagedArenaBlock* allocation) noexcept;

} // namespace graphics_backend_detail
