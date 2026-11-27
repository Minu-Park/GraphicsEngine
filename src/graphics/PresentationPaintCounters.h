#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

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
 * @brief Observation-only engine-wide and per-source paint/render counters.
 *
 * Each drawing surface (`ImageGraphicsView` / `ImageViewWidget` and `VtkViewWidget`) owns a
 * GUI-thread `PaintRevision` and calls `noteContentChanged()` when converted or rendered content is
 * installed (`ImageViewWidget::setImage`, `ImageViewWidget::setTileImage`, or
 * `VtkViewWidget::finishGeometryUpdate`). At paint/render completion (`ImageGraphicsView::paintEvent`
 * after `QGraphicsView::paintEvent()`, or `VtkViewWidget::scheduleRender` after
 * `vtkRenderWindow::Render()`), the view always calls `notePaintCall()` and increments the surface
 * and contributing-source `painted` (image) or `rendered` (VTK) counters when `content != painted`.
 *
 * Per-source slots live in immutable exponentially-sized blocks addressed by a fixed spine, so
 * slot growth never invalidates pointers or moves existing atomics, and hot-path increments are
 * lock-free and allocation-free.
 */
class PresentationPaintCounters
{
public:
    static constexpr std::size_t kInvalidSlotIndex = (std::numeric_limits<std::size_t>::max)();

    struct SourceCounters
    {
        std::atomic<std::uint64_t> painted{0};
        std::atomic<std::uint64_t> rendered{0};
    };

    struct SourceSnapshot
    {
        std::string sourceId;
        std::uint64_t painted = 0;
        std::uint64_t rendered = 0;
    };

    PresentationPaintCounters() = default;
    PresentationPaintCounters(const PresentationPaintCounters&) = delete;
    PresentationPaintCounters& operator=(const PresentationPaintCounters&) = delete;

    void notePaintedFrame() noexcept { m_paintedFrames.fetch_add(1, std::memory_order_relaxed); }
    void noteRenderedFrame() noexcept
    {
        m_renderedFrames.fetch_add(1, std::memory_order_relaxed);
        m_paintedFrames.fetch_add(1, std::memory_order_relaxed);
    }
    void notePaintCall() noexcept { m_paintCalls.fetch_add(1, std::memory_order_relaxed); }

    /** Cold path: registers or looks up one source slot without moving existing slots. */
    std::size_t ensureSlot(const std::string& sourceId)
    {
        std::lock_guard<std::mutex> lock(m_slotMutex);
        const auto existing = m_indexBySource.find(sourceId);
        if (existing != m_indexBySource.end())
        {
            return existing->second;
        }
        const std::size_t index = m_sourceIds.size();
        const SlotLocation loc = locateSlot(index);
        if (m_blocks[loc.blockIndex].load(std::memory_order_relaxed) == nullptr)
        {
            const std::size_t capacity = kBaseBlockCapacity << loc.blockIndex;
            auto block = std::make_unique<SlotBlock>();
            block->items = std::make_unique<SourceCounters[]>(capacity);
            block->capacity = capacity;
            SlotBlock* rawBlock = block.get();
            m_ownedBlocks.push_back(std::move(block));
            m_blocks[loc.blockIndex].store(rawBlock, std::memory_order_release);
        }
        m_sourceIds.push_back(sourceId);
        m_indexBySource.emplace(sourceId, index);
        m_slotCount.store(index + 1U, std::memory_order_release);
        return index;
    }

    /** Stable pointer to the source's painted atomic; acquires slot on cold path if missing. */
    [[nodiscard]] std::atomic<std::uint64_t>* sourcePaintCounter(const std::string& sourceId)
    {
        SourceCounters* counters = slotPtr(ensureSlot(sourceId));
        return counters != nullptr ? &counters->painted : nullptr;
    }

    void noteSourcePainted(const std::size_t slotIndex) noexcept
    {
        if (SourceCounters* counters = slotPtr(slotIndex))
        {
            counters->painted.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void noteSourceRendered(const std::size_t slotIndex) noexcept
    {
        if (SourceCounters* counters = slotPtr(slotIndex))
        {
            counters->rendered.fetch_add(1, std::memory_order_relaxed);
        }
    }

    [[nodiscard]] std::size_t slotCount() const noexcept
    {
        return m_slotCount.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::uint64_t paintedFrames() const noexcept
    {
        return m_paintedFrames.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t renderedFrames() const noexcept
    {
        return m_renderedFrames.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t paintCalls() const noexcept
    {
        return m_paintCalls.load(std::memory_order_relaxed);
    }

    void snapshotSources(std::vector<SourceSnapshot>& out) const
    {
        std::lock_guard<std::mutex> lock(m_slotMutex);
        out.clear();
        out.reserve(m_sourceIds.size());
        for (std::size_t index = 0; index < m_sourceIds.size(); ++index)
        {
            const SourceCounters* counters = slotPtrConst(index);
            if (counters == nullptr)
            {
                continue;
            }
            out.push_back({
                m_sourceIds[index],
                counters->painted.load(std::memory_order_relaxed),
                counters->rendered.load(std::memory_order_relaxed)
            });
        }
    }

    void resetCounts() noexcept
    {
        m_paintedFrames.store(0, std::memory_order_relaxed);
        m_renderedFrames.store(0, std::memory_order_relaxed);
        m_paintCalls.store(0, std::memory_order_relaxed);
        const std::size_t count = m_slotCount.load(std::memory_order_acquire);
        for (std::size_t index = 0; index < count; ++index)
        {
            if (SourceCounters* counters = slotPtr(index))
            {
                counters->painted.store(0, std::memory_order_relaxed);
                counters->rendered.store(0, std::memory_order_relaxed);
            }
        }
    }

private:
    static constexpr std::size_t kBaseBlockCapacity = 16U;
    static constexpr std::size_t kBlockCount = 48U;

    struct SlotBlock
    {
        std::unique_ptr<SourceCounters[]> items;
        std::size_t capacity = 0;
    };

    struct SlotLocation
    {
        std::size_t blockIndex = 0;
        std::size_t offset = 0;
    };

    static SlotLocation locateSlot(const std::size_t index) noexcept
    {
        std::size_t blockIndex = 0;
        std::size_t capacity = kBaseBlockCapacity;
        std::size_t remaining = index;
        while (remaining >= capacity && blockIndex + 1U < kBlockCount)
        {
            remaining -= capacity;
            ++blockIndex;
            capacity <<= 1U;
        }
        return {blockIndex, remaining};
    }

    [[nodiscard]] SourceCounters* slotPtr(const std::size_t index) noexcept
    {
        if (index == kInvalidSlotIndex || index >= m_slotCount.load(std::memory_order_acquire))
        {
            return nullptr;
        }
        const SlotLocation loc = locateSlot(index);
        SlotBlock* block = m_blocks[loc.blockIndex].load(std::memory_order_acquire);
        return block != nullptr && loc.offset < block->capacity ? &block->items[loc.offset] : nullptr;
    }

    [[nodiscard]] const SourceCounters* slotPtrConst(const std::size_t index) const noexcept
    {
        if (index == kInvalidSlotIndex || index >= m_slotCount.load(std::memory_order_acquire))
        {
            return nullptr;
        }
        const SlotLocation loc = locateSlot(index);
        const SlotBlock* block = m_blocks[loc.blockIndex].load(std::memory_order_acquire);
        return block != nullptr && loc.offset < block->capacity ? &block->items[loc.offset] : nullptr;
    }

    std::atomic<std::uint64_t> m_paintedFrames{0};
    std::atomic<std::uint64_t> m_renderedFrames{0};
    std::atomic<std::uint64_t> m_paintCalls{0};
    std::atomic<std::size_t> m_slotCount{0};
    mutable std::mutex m_slotMutex;
    std::vector<std::string> m_sourceIds;
    std::unordered_map<std::string, std::size_t> m_indexBySource;
    std::vector<std::unique_ptr<SlotBlock>> m_ownedBlocks;
    std::array<std::atomic<SlotBlock*>, kBlockCount> m_blocks{};
};

/**
 * @brief GUI-thread per-target contribution buffers (submitted, pending, painting).
 *
 * Both 2D (`NativeTileScheduler`: 1 running + 1 pending) and 3D (`GraphicsViewer` derived
 * geometry worker: 1 running + 1 pending) have an in-flight bound of 2 conversions per target,
 * so `kSubmittedBound = 2` holds every active/pending conversion without allocation once
 * `reserveSlots()` has sized the buffers on the cold path.
 */
class SourceContributionTracker
{
public:
    static constexpr std::size_t kSubmittedBound = 2U;

    SourceContributionTracker() { reserveSlots(kInitialReserveCapacity); }

    /** Cold path: reserves contribution buffers whenever the registered slot count grows. */
    void reserveSlots(const std::size_t slotCount)
    {
        const std::size_t target = std::max(kInitialReserveCapacity, slotCount);
        if (target <= m_reservedCapacity)
        {
            return;
        }
        for (SubmittedSet& submitted : m_submitted)
        {
            submitted.slotIndices.reserve(target);
        }
        m_pending.reserve(target);
        m_painting.reserve(target);
        m_reservedCapacity = target;
    }

    [[nodiscard]] std::uint64_t allocateRevision() noexcept
    {
        ++m_nextRevision;
        if (m_nextRevision == 0U)
        {
            ++m_nextRevision;
        }
        return m_nextRevision;
    }

    void submitConversion(const std::uint64_t revision, const std::size_t slotIndex)
    {
        if (slotIndex == PresentationPaintCounters::kInvalidSlotIndex)
        {
            return;
        }
        submitConversion(revision, &slotIndex, 1U);
    }

    void submitConversion(
        const std::uint64_t revision, const std::size_t* slotIndices, const std::size_t count)
    {
        if (revision == 0U)
        {
            return;
        }
        SubmittedSet* target = nullptr;
        for (SubmittedSet& entry : m_submitted)
        {
            if (entry.revision == revision)
            {
                target = &entry;
                break;
            }
            if (target == nullptr && entry.revision == 0U)
            {
                target = &entry;
            }
        }
        if (target == nullptr)
        {
            // Evict the oldest unconsumed submission when exceeding the target bound.
            target = m_submitted[0].revision <= m_submitted[1].revision
                ? &m_submitted[0] : &m_submitted[1];
        }
        target->revision = revision;
        target->slotIndices.clear();
        if (slotIndices == nullptr || count == 0U)
        {
            return;
        }
        if (count > target->slotIndices.capacity())
        {
            reserveSlots(count);
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            if (slotIndices[i] != PresentationPaintCounters::kInvalidSlotIndex)
            {
                target->slotIndices.push_back(slotIndices[i]);
            }
        }
        if (target->slotIndices.size() > 1U)
        {
            std::sort(target->slotIndices.begin(), target->slotIndices.end());
            target->slotIndices.erase(
                std::unique(target->slotIndices.begin(), target->slotIndices.end()),
                target->slotIndices.end());
        }
    }

    void installRevision(const std::uint64_t revision) noexcept
    {
        if (revision == 0U)
        {
            m_pending.clear();
            return;
        }
        for (SubmittedSet& entry : m_submitted)
        {
            if (entry.revision == revision)
            {
                m_pending.swap(entry.slotIndices);
                entry.slotIndices.clear();
                entry.revision = 0U;
                return;
            }
        }
    }

    void discardSubmitted(const std::uint64_t revision) noexcept
    {
        if (revision == 0U)
        {
            return;
        }
        for (SubmittedSet& entry : m_submitted)
        {
            if (entry.revision == revision)
            {
                entry.slotIndices.clear();
                entry.revision = 0U;
                return;
            }
        }
    }

    void clearPending() noexcept { m_pending.clear(); }

    void beginPaintOrRender() noexcept
    {
        m_painting.swap(m_pending);
        m_pending.clear();
    }

    void completePaint(PresentationPaintCounters* counters, const bool drewNewContent) noexcept
    {
        if (drewNewContent && counters != nullptr)
        {
            for (const std::size_t slotIndex : m_painting)
            {
                counters->noteSourcePainted(slotIndex);
            }
        }
        m_painting.clear();
    }

    void completeRender(PresentationPaintCounters* counters, const bool drewNewContent) noexcept
    {
        if (drewNewContent && counters != nullptr)
        {
            for (const std::size_t slotIndex : m_painting)
            {
                counters->noteSourceRendered(slotIndex);
            }
        }
        m_painting.clear();
    }

private:
    static constexpr std::size_t kInitialReserveCapacity = 16U;

    struct SubmittedSet
    {
        std::uint64_t revision = 0U;
        std::vector<std::size_t> slotIndices;
    };

    std::array<SubmittedSet, kSubmittedBound> m_submitted{};
    std::vector<std::size_t> m_pending;
    std::vector<std::size_t> m_painting;
    std::size_t m_reservedCapacity = 0U;
    std::uint64_t m_nextRevision = 0U;
};

} // namespace graphics
