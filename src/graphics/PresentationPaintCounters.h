#pragma once

#include <atomic>
#include <cstdint>

namespace graphics
{

/**
 * @brief Observation-only counters for frames that were actually drawn to a surface.
 *
 * The engine calls `noteApplied()` on the GUI thread for every frame it applied to the visible
 * view. The image view calls `notePaint()` at the end of `QGraphicsView::paintEvent()` and the VTK
 * view after `vtkRenderWindow::Render()` returns. A paint that follows at least one newly applied
 * revision counts once in `paintedFrames`; repaints of the same revision (hover, resize, overlay)
 * only count in `paintCalls`, and several revisions applied before one paint are one painted frame
 * because only one image reaches the screen. Counters are relaxed atomics, so reading them from any
 * thread is safe and the hot path takes no lock, allocates nothing and emits no signal.
 */
class PresentationPaintCounters
{
public:
    void noteApplied() noexcept { m_appliedRevision.fetch_add(1, std::memory_order_relaxed); }

    void notePaint() noexcept
    {
        m_paintCalls.fetch_add(1, std::memory_order_relaxed);
        const std::uint64_t applied = m_appliedRevision.load(std::memory_order_relaxed);
        // Paints and applications both run on the GUI thread, so this check-then-store is not racy.
        if (m_paintedRevision.load(std::memory_order_relaxed) != applied)
        {
            m_paintedRevision.store(applied, std::memory_order_relaxed);
            m_paintedFrames.fetch_add(1, std::memory_order_relaxed);
        }
    }

    [[nodiscard]] std::uint64_t paintedFrames() const noexcept
    {
        return m_paintedFrames.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t paintCalls() const noexcept
    {
        return m_paintCalls.load(std::memory_order_relaxed);
    }
    void resetCounts() noexcept
    {
        m_paintedFrames.store(0, std::memory_order_relaxed);
        m_paintCalls.store(0, std::memory_order_relaxed);
    }

private:
    std::atomic<std::uint64_t> m_appliedRevision{0};
    std::atomic<std::uint64_t> m_paintedRevision{0};
    std::atomic<std::uint64_t> m_paintedFrames{0};
    std::atomic<std::uint64_t> m_paintCalls{0};
};

} // namespace graphics
