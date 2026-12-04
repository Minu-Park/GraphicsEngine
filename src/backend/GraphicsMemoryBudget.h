#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace graphics_backend_detail {

using BudgetClock = std::chrono::steady_clock;
inline constexpr auto kBudgetSamplePeriod = std::chrono::seconds(1);
inline constexpr auto kBudgetSampleLifetime = std::chrono::seconds(3);

enum class MemoryPressure : std::uint8_t { Normal, Warning, Critical };

struct MemoryConstraint
{
    std::size_t total = 0;
    std::size_t available = 0;
    bool sectionCommit = false;
};

struct MemoryBudgetSample
{
    std::array<MemoryConstraint, 3> constraints{};
    std::size_t count = 0;
    MemoryPressure pressure = MemoryPressure::Normal;
};

struct BudgetAllowance
{
    std::size_t ceiling = 0;
    std::size_t room = 0;
    bool coversExistingFootprint = false;
};

[[nodiscard]] constexpr std::size_t memoryHeadroom(std::size_t total) noexcept
{
    constexpr std::uint64_t twoGiB = 2ULL << 30U;
    const auto target = total / 10U > twoGiB ? total / 10U : static_cast<std::size_t>(twoGiB);
    return total / 4U < target ? total / 4U : target;
}

/** Evaluates C + available - headroom - pending with cancellation before the final clamp. */
[[nodiscard]] constexpr BudgetAllowance constraintAllowance(
    std::size_t charge, std::size_t available, std::size_t headroom, std::size_t pending) noexcept
{
    if (available >= headroom)
    {
        available -= headroom;
        if (available >= pending)
        {
            const auto room = available - pending;
            const auto max = (std::numeric_limits<std::size_t>::max)();
            return {room > max - charge ? max : charge + room, room, true};
        }
        pending -= available;
        return {charge >= pending ? charge - pending : 0U, 0U, false};
    }

    headroom -= available;
    if (charge < headroom) return {};
    charge -= headroom;
    return {charge >= pending ? charge - pending : 0U, 0U, false};
}

[[nodiscard]] MemoryBudgetSample readMemoryBudgetSample() noexcept;
[[nodiscard]] std::size_t memoryPageSize() noexcept;

struct PressureReading
{
    MemoryPressure pressure = MemoryPressure::Normal;
    std::uint64_t criticalRevision = 0;
};

/** Owns the native pressure subscription over the sampler thread's lifetime. */
class BudgetPressureMonitor final
{
public:
    BudgetPressureMonitor() noexcept;
    ~BudgetPressureMonitor();
    BudgetPressureMonitor(const BudgetPressureMonitor&) = delete;
    BudgetPressureMonitor& operator=(const BudgetPressureMonitor&) = delete;
    [[nodiscard]] PressureReading reading() const noexcept;

private:
    struct State;
    State* m_state = nullptr;
};

} // namespace graphics_backend_detail
