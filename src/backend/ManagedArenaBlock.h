#pragma once

/**
 * @file ManagedArenaBlock.h
 * @brief Backend-private base class unifying heap and mapping-backed arena blocks.
 *
 * Not installed in EngineSDK. ManagedArena manages both ManagedAllocation
 * (in-process heap) and GraphicsSharedAllocation (IPC mapping-backed) under
 * the same mutex, budget limits, writable tracking, and per-producer idle list
 * while keeping their idle reuse pools strictly segregated by BackingKind.
 */

#include "GraphicsEngineBackendExport.h"
#include "engine/GraphicsAllocation.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <utility>

class GraphicsSharedAllocation;

namespace graphics_backend_detail {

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
    Freed = 2
};

struct BrokerArenaEvent final
{
    std::uint64_t allocationId = 0;
    BrokerArenaEventKind kind = BrokerArenaEventKind::Freed;
    std::uint64_t arenaSeq = 0;
};

class BrokerArenaObserver
{
public:
    virtual ~BrokerArenaObserver() = default;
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

    std::weak_ptr<ManagedArena> m_arena;
    std::uint64_t m_producerId = 0;
    std::thread::id m_reserveThread{};

private:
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
    bool m_inWritableList = false;
    bool m_inIdleList = false;
    bool m_inBrokerList = false;
    bool m_brokerManaged = false;
    bool m_brokerPinned = false;
    bool m_brokerQuarantined = false;
    bool m_brokerRetired = false;
    // Quarantined with no references left: the arena keeps it mapped and charged until the broker clears quarantine.
    bool m_brokerQuarantineHeld = false;
    ManagedBackingKind m_backingKind = ManagedBackingKind::Heap;
    std::uint64_t m_brokerId = 0;
    std::uint64_t m_brokerAllocationId = 0;
    std::uint64_t m_brokerPinEpoch = 0;
    std::uint64_t m_brokerArenaSeq = 0;
    std::weak_ptr<BrokerArenaObserver> m_brokerObserver;
};

/** Marks @p allocation Published in @p arena; a null arena is ignored. */
void notifyArenaPublished(const std::shared_ptr<ManagedArena>& arena, ManagedArenaBlock* allocation) noexcept;
/** Returns true when @p arena took @p allocation back for reuse or retirement; false leaves it to the caller. */
[[nodiscard]] bool retireOrFreeInArena(
    const std::shared_ptr<ManagedArena>& arena, ManagedArenaBlock* allocation) noexcept;

} // namespace graphics_backend_detail
