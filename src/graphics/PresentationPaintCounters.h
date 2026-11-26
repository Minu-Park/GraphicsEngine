#pragma once

#include <atomic>
#include <cstdint>

namespace graphics
{

/**
 * @brief GUI-thread content/painted revision pair owned by one drawing surface.
 *
 * Each `ImageGraphicsView` and `VtkViewWidget` keeps its own pair, so each view (including each
 * view in Grid mode) tracks its own newly installed content independently of other views.
 */
struct PaintRevision
{
    std::uint64_t content = 0;
    std::uint64_t painted = 0;

    void noteContentChanged() noexcept { ++content; }

    [[nodiscard]] bool consumePendingPaint() noexcept
    {
        if (content == painted) return false;
        painted = content;
        return true;
    }
};

/**
 * @brief Observation-only engine-wide paint counters across all drawing surfaces.
 *
 * Each drawing surface (`ImageGraphicsView` / `ImageViewWidget` and `VtkViewWidget`) owns a
 * GUI-thread `PaintRevision` and calls `noteContentChanged()` when converted or rendered content is
 * installed (`ImageViewWidget::setImage`, `ImageViewWidget::setTileImage`, or
 * `VtkViewWidget::finishGeometryUpdate`). At paint/render completion (`ImageGraphicsView::paintEvent`
 * after `QGraphicsView::paintEvent()`, or `VtkViewWidget::scheduleRender` after
 * `vtkRenderWindow::Render()`), the view always calls `notePaintCall()` and calls
 * `notePaintedFrame()` when its own `content != painted` (updating `painted = content`).
 *
 * `painted` is therefore the sum over views of paints that drew content newly installed in that
 * view: each Grid view counts on its own, repaints before new content is installed or repaints of
 * the same revision (hover, resize, overlay) only count in `paintCalls`, and several revisions
 * installed in one view before it paints count as one painted frame for that view.
 *
 * Counters are relaxed atomics, so reading them from any thread is safe and the hot path takes no
 * lock, allocates nothing and emits no signal.
 */
class PresentationPaintCounters
{
public:
    void notePaintedFrame() noexcept { m_paintedFrames.fetch_add(1, std::memory_order_relaxed); }
    void notePaintCall() noexcept { m_paintCalls.fetch_add(1, std::memory_order_relaxed); }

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
    std::atomic<std::uint64_t> m_paintedFrames{0};
    std::atomic<std::uint64_t> m_paintCalls{0};
};

} // namespace graphics
