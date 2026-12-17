#pragma once

#include <atomic>

namespace GraphicsRangeGeometry::detail
{
// A worker that observes cancellation may leave its phase incomplete.
// A later phase must not proceed if the external flag is reset in the meantime.
class ObservedCancellation
{
public:
    explicit ObservedCancellation(const std::atomic<bool>* source) noexcept : source_(source) {}

    [[nodiscard]] bool requested() noexcept
    {
        if (!source_) return false;
        if (observed_.load(std::memory_order_acquire)) return true;
        if (!source_->load(std::memory_order_relaxed)) return false;
        observed_.store(true, std::memory_order_release);
        return true;
    }

private:
    const std::atomic<bool>* const source_;
    std::atomic<bool> observed_{false};
};
}
