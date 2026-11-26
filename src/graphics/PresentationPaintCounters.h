#pragma once

#include <atomic>
#include <cstdint>

namespace graphics
{

/**
 * @brief Observation-only counters for paints that drew newly installed content.
 *
 * `ImageViewWidget` calls `noteContentChanged()` when a converted image (`setImage`) or a
 * viewport tile (`setTileImage`) is installed into the scene, and `VtkViewWidget` calls it when a
 * rendered data set is replaced (`finishGeometryUpdate`). `ImageViewWidget` calls `notePaint()` at
 * the end of `QGraphicsView::paintEvent()`, and `VtkViewWidget` calls it after
 * `vtkRenderWindow::Render()` returns. A paint that follows at least one newly installed content
 * revision counts once in `paintedFrames`; repaints before new content is installed or repaints of
 * the same revision (hover, resize, overlay) only count in `paintCalls`, and several revisions
 * installed before one paint are one painted frame because only one image reaches the screen.
 * Counters are relaxed atomics, so reading them from any thread is safe and the hot path takes no
 * lock, allocates nothing and emits no signal.
 */
class PresentationPaintCounters
{
public:
    void noteContentChanged() noexcept { m_contentRevision.fetch_add(1, std::memory_order_relaxed); }

    void notePaint() noexcept
    {
        m_paintCalls.fetch_add(1, std::memory_order_relaxed);
        const std::uint64_t installed = m_contentRevision.load(std::memory_order_relaxed);
        // Paints and content installation both run on the GUI thread, so this check-then-store is not racy.
        if (m_paintedRevision.load(std::memory_order_relaxed) != installed)
        {
            m_paintedRevision.store(installed, std::memory_order_relaxed);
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
    std::atomic<std::uint64_t> m_contentRevision{0};
    std::atomic<std::uint64_t> m_paintedRevision{0};
    std::atomic<std::uint64_t> m_paintedFrames{0};
    std::atomic<std::uint64_t> m_paintCalls{0};
};

} // namespace graphics
