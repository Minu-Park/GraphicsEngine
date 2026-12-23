#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <functional>
#include <utility>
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
 * Each `ImageGraphicsView` and `RhiViewerWidget` keeps its own pair, so each view (including each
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
 * Each drawing surface (`ImageGraphicsView` / `ImageViewWidget` and `RhiViewerWidget`) owns a
 * GUI-thread `PaintRevision` and calls `noteContentChanged()` when converted or rendered content is
 * installed (`ImageViewWidget::setImage`, `ImageViewWidget::setTileImage`, or
 * `RhiViewerWidget` payload installation). At paint/render completion (`ImageGraphicsView::paintEvent`
 * after `QGraphicsView::paintEvent()`, or `RhiViewerWidget::finishSubmission` after a submitted
 * QRhi frame), the view always calls `notePaintCall()` and increments the surface
 * and contributing-source `painted` (image) or `rendered` (3D) counters when `content != painted`.
 *
 * Per-source slots live in immutable exponentially-sized blocks addressed by a fixed spine, so
 * slot growth never invalidates pointers or moves existing atomics, and hot-path increments are
 * lock-free and allocation-free.
 */
class PresentationPaintCounters
{
public:
    static constexpr std::size_t kInvalidSlotIndex = (std::numeric_limits<std::size_t>::max)();

    enum class ContributionOutcome
    {
        Superseded,
        Cancelled,
        StaleDiscarded
    };

    struct SourceCounters
    {
        std::atomic<std::uint64_t> painted{0};
        std::atomic<std::uint64_t> rendered{0};
        std::atomic<std::uint64_t> superseded{0};
        std::atomic<std::uint64_t> cancelled{0};
        std::atomic<std::uint64_t> staleDiscarded{0};
    };

    struct SourceSnapshot
    {
        std::string sourceId;
        std::uint64_t painted = 0;
        std::uint64_t rendered = 0;
        std::uint64_t superseded = 0;
        std::uint64_t cancelled = 0;
        std::uint64_t staleDiscarded = 0;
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
        if (!m_freeSlots.empty())
        {
            const std::size_t reused = m_freeSlots.back();
            m_freeSlots.pop_back();
            // Events that arrived after the release belong to the old source.
            clearCounts(*slotPtr(reused));
            m_sourceIds[reused] = sourceId;
            m_indexBySource.emplace(sourceId, reused);
            return reused;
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

    /**
     * Cold path: forgets a removed source and lets a later source use its slot. The index stays
     * valid, so a late event of the removed source is still safe to report.
     */
    void releaseSlot(const std::string& sourceId)
    {
        std::lock_guard<std::mutex> lock(m_slotMutex);
        const auto existing = m_indexBySource.find(sourceId);
        if (existing == m_indexBySource.end())
        {
            return;
        }
        m_freeSlots.push_back(existing->second);
        m_indexBySource.erase(existing);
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

    void noteSourceSuperseded(const std::size_t slotIndex) noexcept
    {
        m_supersededFrames.fetch_add(1, std::memory_order_relaxed);
        if (SourceCounters* counters = slotPtr(slotIndex))
        {
            counters->superseded.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void noteSourceCancelled(const std::size_t slotIndex) noexcept
    {
        if (SourceCounters* counters = slotPtr(slotIndex))
        {
            counters->cancelled.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void noteSourceStaleDiscarded(const std::size_t slotIndex) noexcept
    {
        if (SourceCounters* counters = slotPtr(slotIndex))
        {
            counters->staleDiscarded.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void noteSourceOutcome(
        const std::size_t slotIndex, const ContributionOutcome outcome) noexcept
    {
        switch (outcome)
        {
        case ContributionOutcome::Superseded:
            noteSourceSuperseded(slotIndex);
            break;
        case ContributionOutcome::Cancelled:
            noteSourceCancelled(slotIndex);
            break;
        case ContributionOutcome::StaleDiscarded:
            noteSourceStaleDiscarded(slotIndex);
            break;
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
    [[nodiscard]] std::uint64_t supersededFrames() const noexcept
    {
        return m_supersededFrames.load(std::memory_order_relaxed);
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
            const auto owner = m_indexBySource.find(m_sourceIds[index]);
            if (counters == nullptr || owner == m_indexBySource.end() || owner->second != index)
            {
                continue;
            }
            out.push_back({
                m_sourceIds[index],
                counters->painted.load(std::memory_order_relaxed),
                counters->rendered.load(std::memory_order_relaxed),
                counters->superseded.load(std::memory_order_relaxed),
                counters->cancelled.load(std::memory_order_relaxed),
                counters->staleDiscarded.load(std::memory_order_relaxed)
            });
        }
    }

    void resetCounts() noexcept
    {
        m_paintedFrames.store(0, std::memory_order_relaxed);
        m_renderedFrames.store(0, std::memory_order_relaxed);
        m_supersededFrames.store(0, std::memory_order_relaxed);
        m_paintCalls.store(0, std::memory_order_relaxed);
        const std::size_t count = m_slotCount.load(std::memory_order_acquire);
        for (std::size_t index = 0; index < count; ++index)
        {
            if (SourceCounters* counters = slotPtr(index))
            {
                clearCounts(*counters);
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

    static void clearCounts(SourceCounters& counters) noexcept
    {
        counters.painted.store(0, std::memory_order_relaxed);
        counters.rendered.store(0, std::memory_order_relaxed);
        counters.superseded.store(0, std::memory_order_relaxed);
        counters.cancelled.store(0, std::memory_order_relaxed);
        counters.staleDiscarded.store(0, std::memory_order_relaxed);
    }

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
    std::atomic<std::uint64_t> m_supersededFrames{0};
    std::atomic<std::uint64_t> m_paintCalls{0};
    std::atomic<std::size_t> m_slotCount{0};
    mutable std::mutex m_slotMutex;
    std::vector<std::string> m_sourceIds;
    std::unordered_map<std::string, std::size_t> m_indexBySource;
    std::vector<std::size_t> m_freeSlots;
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
    enum class TargetState { StaleTarget, Pending, Painted2D, Rendered3D, Superseded, Cancelled, SkippedHidden };
    using TargetObserver = std::function<void(TargetState)>;
    /** One observer, linked intrusively so moving, splicing and recycling never allocate. */
    struct Observer
    {
        std::uint64_t revision;
        TargetState result;
        TargetObserver callback;
        Observer* next = nullptr;
    };

    /**
     * Move-only FIFO of observers that own their nodes. Unlike `std::list`, constructing or moving
     * an empty batch allocates nothing (MSVC's `std::list` allocates a sentinel node for both), so a
     * paint or render callback can take, move and enqueue completed observers allocation-free.
     * Only `push_back` allocates; it is a cold-path call.
     */
    class ObserverBatch
    {
    public:
        ObserverBatch() noexcept = default;
        ObserverBatch(ObserverBatch&& other) noexcept
            : m_head(std::exchange(other.m_head, nullptr)), m_tail(std::exchange(other.m_tail, nullptr)) {}
        ObserverBatch& operator=(ObserverBatch&& other) noexcept
        {
            if (this != &other)
            {
                clear();
                m_head = std::exchange(other.m_head, nullptr);
                m_tail = std::exchange(other.m_tail, nullptr);
            }
            return *this;
        }
        ObserverBatch(const ObserverBatch&) = delete;
        ObserverBatch& operator=(const ObserverBatch&) = delete;
        ~ObserverBatch() { clear(); }

        [[nodiscard]] bool empty() const noexcept { return m_head == nullptr; }
        [[nodiscard]] Observer& front() noexcept { return *m_head; }
        /** Allocates one node. Cold path only. */
        void push_back(Observer&& value) { appendNode(new Observer(std::move(value))); }
        /** Appends an existing node, which this batch then owns. */
        void appendNode(Observer* node) noexcept
        {
            node->next = nullptr;
            if (m_tail != nullptr) m_tail->next = node; else m_head = node;
            m_tail = node;
        }
        /** Detaches and returns the first node; the caller owns it. */
        [[nodiscard]] Observer* popFront() noexcept
        {
            Observer* node = m_head;
            m_head = node->next;
            if (m_head == nullptr) m_tail = nullptr;
            node->next = nullptr;
            return node;
        }
        /** Appends every node of `other`, leaving it empty. */
        void splice(ObserverBatch& other) noexcept
        {
            if (other.m_head == nullptr) return;
            if (m_tail != nullptr) m_tail->next = other.m_head; else m_head = other.m_head;
            m_tail = other.m_tail;
            other.m_head = other.m_tail = nullptr;
        }
        template <typename Visitor>
        void forEach(Visitor&& visit) noexcept
        {
            for (Observer* node = m_head; node != nullptr; node = node->next) visit(*node);
        }
        /** Moves every node for which `pick` holds to the end of `out`, keeping order. */
        template <typename Predicate>
        void moveIf(Predicate&& pick, ObserverBatch& out) noexcept
        {
            Observer* previous = nullptr;
            Observer* node = m_head;
            while (node != nullptr)
            {
                Observer* const following = node->next;
                if (pick(*node))
                {
                    if (previous != nullptr) previous->next = following; else m_head = following;
                    if (m_tail == node) m_tail = previous;
                    out.appendNode(node);
                }
                else
                {
                    previous = node;
                }
                node = following;
            }
        }
        void clear() noexcept
        {
            while (m_head != nullptr) delete popFront();
        }

    private:
        Observer* m_head = nullptr;
        Observer* m_tail = nullptr;
    };

    void observe(ObserverBatch observer, bool hidden = false) noexcept
    {
        if (observer.empty()) return;
        auto& entry = observer.front();
        entry.result = targetState(entry.revision);
        if (hidden && entry.result == TargetState::Pending) entry.result = TargetState::SkippedHidden;
        m_observers.splice(observer);
    }
    [[nodiscard]] ObserverBatch takeCompleted() noexcept
    {
        ObserverBatch completed;
        m_observers.moveIf([](const Observer& node) { return node.result != TargetState::Pending; }, completed);
        return completed;
    }
    static void dispatch(ObserverBatch completed)
    {
        completed.forEach([](Observer& observer) { observer.callback(observer.result); });
    }
    void cancelObservations() noexcept
    {
        std::uint64_t last = std::max(m_pendingRevision, m_paintingRevision);
        for (const auto& entry : m_submitted) last = std::max(last, entry.revision);
        m_observers.forEach([](Observer& observer)
        {
            if (observer.result == TargetState::Pending) observer.result = TargetState::Cancelled;
        });
        if (last != 0U)
        {
            m_completedRevision = last;
            m_completedState = TargetState::Cancelled;
        }
        m_invalidatedThrough = m_nextRevision;
    }

    /**
     * Settles only the observers still Pending for the current pending or
     * painting revision. The revision and its contribution slots stay in
     * place, so a later successful paint or render still completes the
     * source contribution exactly once; observers registered afterwards for
     * the same revision remain Pending until that draw (or a later settle).
     * Allocation-free, like the paint/render completion callbacks.
     */
    [[nodiscard]] std::size_t settlePendingObservers(const TargetState state) noexcept
    {
        if (state == TargetState::Pending) return 0U;
        const std::uint64_t painting = m_paintingRevision;
        const std::uint64_t pending = m_pendingRevision;
        if (painting == 0U && pending == 0U) return 0U;
        std::size_t settled = 0;
        m_observers.forEach([painting, pending, state, &settled](Observer& observer)
        {
            if (observer.result == TargetState::Pending
                && (observer.revision == painting || observer.revision == pending))
            {
                observer.result = state;
                ++settled;
            }
        });
        return settled;
    }

    /**
     * Returns an encoded-but-never-submitted painting revision to pending so
     * the next successful draw completes it once. When a newer revision is
     * already pending, the painting revision is superseded instead: its
     * observers settle as Superseded and its slots are noted superseded.
     * Allocation-free.
     */
    void requeuePaintingRevision(PresentationPaintCounters* counters = nullptr) noexcept
    {
        if (m_paintingRevision == 0U) return;
        if (m_pendingRevision != 0U)
        {
            finish(m_paintingRevision, TargetState::Superseded);
            if (counters != nullptr)
            {
                for (const std::size_t slotIndex : m_painting)
                {
                    counters->noteSourceSuperseded(slotIndex);
                }
            }
            m_painting.clear();
            m_paintingRevision = 0U;
            return;
        }
        m_pending.swap(m_painting);
        m_pendingRevision = m_paintingRevision;
        m_paintingRevision = 0U;
        m_painting.clear();
    }

    [[nodiscard]] bool hasCurrentRevision() const noexcept
    {
        return m_pendingRevision != 0U || m_paintingRevision != 0U;
    }
    [[nodiscard]] std::uint64_t currentRevision() const noexcept
    {
        return m_pendingRevision != 0U ? m_pendingRevision : m_paintingRevision;
    }

    /** Bounded per-surface status for an exact conversion revision. GUI thread only. */
    [[nodiscard]] TargetState targetState(const std::uint64_t revision) const noexcept
    {
        if (!revision) return TargetState::StaleTarget;
        if (revision <= m_invalidatedThrough)
            return revision == m_completedRevision ? m_completedState : TargetState::StaleTarget;
        if (revision == m_completedRevision) return m_completedState;
        if (revision == m_pendingRevision || revision == m_paintingRevision) return TargetState::Pending;
        for (const auto& submitted : m_submitted)
            if (submitted.revision == revision) return TargetState::Pending;
        return TargetState::StaleTarget;
    }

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

    void submitConversion(
        const std::uint64_t revision,
        const std::size_t slotIndex,
        PresentationPaintCounters* counters = nullptr)
    {
        submitConversion(revision, &slotIndex, 1U, counters);
    }

    void submitConversion(
        const std::uint64_t revision,
        const std::size_t* slotIndices,
        const std::size_t count,
        PresentationPaintCounters* counters = nullptr)
    {
        if (revision == 0U)
        {
            return;
        }
        SubmittedSet* target = nullptr;
        bool evicted = false;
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
            evicted = true;
        }
        if (evicted)
        {
            finish(target->revision, TargetState::Superseded);
        }
        if (evicted && counters != nullptr)
        {
            for (const std::size_t oldSlot : target->slotIndices)
            {
                counters->noteSourceSuperseded(oldSlot);
            }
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

    void installRevision(
        const std::uint64_t revision,
        PresentationPaintCounters* counters = nullptr) noexcept
    {
        if (revision == 0U)
        {
            if (m_pendingRevision != 0U)
            {
                finish(m_pendingRevision, TargetState::Superseded);
                m_pendingRevision = 0U;
            }
            if (counters != nullptr)
            {
                for (const std::size_t slotIndex : m_pending)
                {
                    counters->noteSourceSuperseded(slotIndex);
                }
            }
            m_pending.clear();
            return;
        }
        for (SubmittedSet& entry : m_submitted)
        {
            if (entry.revision == revision)
            {
                if (m_pendingRevision != 0U && m_pendingRevision != revision)
                {
                    finish(m_pendingRevision, TargetState::Superseded);
                }
                m_pendingRevision = revision;
                if (counters != nullptr)
                {
                    for (const std::size_t slotIndex : m_pending)
                    {
                        counters->noteSourceSuperseded(slotIndex);
                    }
                }
                m_pending.swap(entry.slotIndices);
                entry.slotIndices.clear();
                entry.revision = 0U;
                return;
            }
        }
    }

    void discardSubmitted(
        const std::uint64_t revision,
        PresentationPaintCounters* counters = nullptr,
        const PresentationPaintCounters::ContributionOutcome outcome =
            PresentationPaintCounters::ContributionOutcome::Superseded) noexcept
    {
        if (revision == 0U)
        {
            return;
        }
        for (SubmittedSet& entry : m_submitted)
        {
            if (entry.revision == revision)
            {
                finish(revision, outcome == PresentationPaintCounters::ContributionOutcome::Superseded
                    ? TargetState::Superseded
                    : outcome == PresentationPaintCounters::ContributionOutcome::StaleDiscarded
                        ? TargetState::StaleTarget : TargetState::Cancelled);
                if (counters != nullptr)
                {
                    for (const std::size_t slotIndex : entry.slotIndices)
                    {
                        counters->noteSourceOutcome(slotIndex, outcome);
                    }
                }
                entry.slotIndices.clear();
                entry.revision = 0U;
                return;
            }
        }
    }

    void clearPending(
        PresentationPaintCounters* counters = nullptr,
        const PresentationPaintCounters::ContributionOutcome outcome =
            PresentationPaintCounters::ContributionOutcome::Cancelled) noexcept
    {
        if (m_pendingRevision != 0U)
        {
            finish(m_pendingRevision, outcome == PresentationPaintCounters::ContributionOutcome::Superseded
                ? TargetState::Superseded
                : outcome == PresentationPaintCounters::ContributionOutcome::StaleDiscarded
                    ? TargetState::StaleTarget : TargetState::Cancelled);
            m_pendingRevision = 0U;
        }
        if (counters != nullptr)
        {
            for (const std::size_t slotIndex : m_pending)
            {
                counters->noteSourceOutcome(slotIndex, outcome);
            }
        }
        m_pending.clear();
    }

    void beginPaintOrRender() noexcept
    {
        m_painting.swap(m_pending);
        m_pending.clear();
        m_paintingRevision = m_pendingRevision;
        m_pendingRevision = 0U;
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
        if (m_paintingRevision != 0U && drewNewContent)
        {
            finish(m_paintingRevision, TargetState::Painted2D);
        }
        m_paintingRevision = 0U;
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
        if (m_paintingRevision != 0U && drewNewContent)
        {
            finish(m_paintingRevision, TargetState::Rendered3D);
        }
        m_paintingRevision = 0U;
        m_painting.clear();
    }

private:
    void finish(std::uint64_t revision, TargetState state) noexcept
    {
        if (revision <= m_invalidatedThrough) return;
        m_completedRevision = revision;
        m_completedState = state;
        m_observers.forEach([revision, state](Observer& observer)
        {
            if (observer.revision == revision && observer.result == TargetState::Pending)
                observer.result = state;
        });
    }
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
    std::uint64_t m_invalidatedThrough = 0U;
    std::uint64_t m_pendingRevision = 0U;
    std::uint64_t m_paintingRevision = 0U;
    std::uint64_t m_completedRevision = 0U;
    TargetState m_completedState = TargetState::StaleTarget;
    ObserverBatch m_observers;
};

} // namespace graphics
