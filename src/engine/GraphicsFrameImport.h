#pragma once

/**
 * @file GraphicsFrameImport.h
 * @brief Frame-level import: one pass that makes a published frame usable by a context.
 *
 * importGraphicsFrame() is the single validate-and-bind algorithm behind GraphicsProducer::importFrame().
 * It lives on the context and its allocator, not on the backend, so a caller that holds only a
 * GraphicsFrameContext (a loader, or a transfer path that must not copy a Local input twice) shares
 * the same decisions as a producer.
 *
 * Per unique backing of the frame, the context's allocator classifies it (GraphicsImportAction):
 *  - Admitted: already in the context's domain; the frame is returned as the same handle.
 *  - Rebind: a Published, immutable, reference-counted backing nothing else claims and whose capacity
 *    is its whole block; it is bound into the domain in place, charged once per block, with its bytes
 *    untouched. A span-only owner borrow is not such a backing and is copied.
 *  - Materialize: copied into context storage because ownership, shareability or a caller-declared
 *    option requires it; the reason is recorded (GraphicsMaterializeReason).
 * Resources that alias one backing map to one admitted, re-bound or materialized backing, so aliasing
 * survives. The result is all-or-nothing: on any failure nothing stays admitted or charged.
 *
 * Bookkeeping uses a stack table of kGraphicsImportMaxBackings entries. The already-admitted path reads
 * the spans once and allocates nothing; a re-bind-only import returns the same handle and allocates
 * only the context's per-block admission record; a materializing import also allocates the
 * destination storage and one frame content. No arena lock is held across a copy.
 */

#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsFrameContext.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <utility>

/** Caller-declared policy of one import. */
struct GraphicsImportOptions
{
    /**
     * Copy canonical external backings instead of binding them, for a caller whose borrowed storage must
     * not be retained by the context (for example storage recycled by a pool). Adopted and Local heap
     * backings are unaffected: their ownership already moved into the frame. Span-only owner borrows are
     * always copied (GraphicsMaterializeReason::UnattributedBorrow) whatever this option says.
     */
    bool detachBorrowed = false;
};

/** Cumulative import counters; GraphicsProducerStats and GraphicsEngineStats carry the sum of imports. */
struct GraphicsImportCounters
{
    /** Imports that succeeded. */
    std::size_t frames = 0;
    /** Backings bound into the domain in place, and the capacity charged for them. */
    std::size_t reboundBackings = 0;
    std::size_t reboundBytes = 0;
    /** Backings copied into context storage (one copy each) and the sample bytes copied. */
    std::size_t materializedBackings = 0;
    std::size_t copyBytes = 0;
    /** Materialized backings per GraphicsMaterializeReason (index = enumerator). */
    std::array<std::size_t, kGraphicsMaterializeReasonCount> materializedByReason{};

    GraphicsImportCounters& operator+=(const GraphicsImportCounters& other) noexcept
    {
        frames += other.frames;
        reboundBackings += other.reboundBackings;
        reboundBytes += other.reboundBytes;
        materializedBackings += other.materializedBackings;
        copyBytes += other.copyBytes;
        for (std::size_t index = 0; index < materializedByReason.size(); ++index)
            materializedByReason[index] += other.materializedByReason[index];
        return *this;
    }
};

/** Outcome of one successful import. */
struct GraphicsImportReport : GraphicsImportCounters
{
    /**
     * True when no backing was materialized, so the input handle came back unchanged. Backings may still have
     * been re-bound by this call and charged; read reboundBackings and reboundBytes for the new charge.
     */
    bool sameFrame = false;

    [[nodiscard]] std::size_t materializedFor(const GraphicsMaterializeReason reason) const noexcept
    {
        return materializedByReason[static_cast<std::size_t>(reason)];
    }
};

namespace graphics_import_detail {

struct Entry
{
    const GraphicsAllocationRef* ref = nullptr;
    GraphicsImportAction action = GraphicsImportAction::Invalid;
    GraphicsMaterializeReason reason = GraphicsMaterializeReason::None;
    /** Referenced byte range [first, last) over every span of this backing. */
    std::uintptr_t first = 0;
    std::uintptr_t last = 0;
    /** Largest element alignment among the spans, a power of two. */
    std::size_t alignment = 1U;
    /** Source address that maps to destination offset zero: first, rounded down to the alignment. */
    std::uintptr_t originAddress = 0;
    /** Destination of a materialized backing. */
    GraphicsSpan<std::uint8_t> block;
};

struct Table
{
    std::array<Entry, kGraphicsImportMaxBackings> entries;
    std::size_t count = 0;

    [[nodiscard]] Entry* find(const GraphicsAllocation* const allocation) noexcept
    {
        for (std::size_t index = 0; index < count; ++index)
            if (entries[index].ref->get() == allocation) return &entries[index];
        return nullptr;
    }
};

/** Fast path: reads each span once; stops classifying at the first backing that is not admitted. */
struct AdmittedProbe final
{
    const GraphicsFrameContext* context = nullptr;
    bool admitted = true;
    GraphicsFrameError error = GraphicsFrameError::None;

    template <typename T>
    void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
    {
        if (span.empty() || error != GraphicsFrameError::None || !admitted) return;
        const GraphicsAllocationRef& allocation = span.allocation();
        if (!allocation)
        {
            error = GraphicsFrameError::InvalidInput;
            return;
        }
        const GraphicsImportDecision decision = context->classifyImport(*allocation.get());
        if (decision.action == GraphicsImportAction::Invalid) error = GraphicsFrameError::InvalidInput;
        else if (decision.action != GraphicsImportAction::Admitted) admitted = false;
    }
};

/** Builds the table of unique backings with their classification and referenced extent. */
struct Collect final
{
    Table* table = nullptr;
    const GraphicsFrameContext* context = nullptr;
    const GraphicsImportOptions* options = nullptr;
    GraphicsFrameError error = GraphicsFrameError::None;

    template <typename T>
    void operator()(const GraphicsSpan<T>& span, const std::size_t alignment, std::size_t) noexcept
    {
        if (span.empty() || error != GraphicsFrameError::None) return;
        const GraphicsAllocationRef& allocation = span.allocation();
        if (!allocation || allocation->base() == nullptr)
        {
            error = GraphicsFrameError::InvalidInput;
            return;
        }
        const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(span.data());
        const std::uintptr_t end = begin + span.sizeBytes();
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(allocation->base());
        if (begin < base || end < begin || end - base > allocation->capacity())
        {
            error = GraphicsFrameError::InvalidInput;
            return;
        }
        Entry* entry = table->find(allocation.get());
        if (entry == nullptr)
        {
            if (table->count == table->entries.size())
            {
                error = GraphicsFrameError::Capacity;
                return;
            }
            GraphicsImportDecision decision = context->classifyImport(*allocation.get());
            if (decision.action == GraphicsImportAction::Rebind && options->detachBorrowed
                && allocation->origin() == GraphicsAllocationOrigin::Borrowed)
            {
                decision = {GraphicsImportAction::Materialize, GraphicsMaterializeReason::DetachRequested};
            }
            if (decision.action == GraphicsImportAction::Invalid)
            {
                error = GraphicsFrameError::InvalidInput;
                return;
            }
            entry = &table->entries[table->count++];
            entry->ref = &allocation;
            entry->action = decision.action;
            entry->reason = decision.reason;
            entry->first = begin;
            entry->last = end;
        }
        if (begin < entry->first) entry->first = begin;
        if (end > entry->last) entry->last = end;
        if (alignment > entry->alignment) entry->alignment = alignment;
    }
};

/** Repoints every span of a materialized backing into its destination block at the same relative offset. */
struct Rewrite final
{
    Table* table = nullptr;
    bool ok = true;

    template <typename T>
    void operator()(GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
    {
        if (!ok || span.empty()) return;
        const Entry* const entry = table->find(span.allocation().get());
        if (entry == nullptr || entry->action != GraphicsImportAction::Materialize) return;
        const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(span.data());
        auto sliced = GraphicsFrameBuilder::slice<T>(entry->block, begin - entry->originAddress, span.size());
        if (!sliced)
        {
            ok = false;
            return;
        }
        span = std::move(sliced).value();
    }
};

} // namespace graphics_import_detail

/**
 * Makes @p frame usable by @p context: returns the same handle when every backing is already admitted,
 * otherwise a frame whose backings are all admitted, re-bound in place or materialized, as described in
 * the file comment. Typed failures only; there is no unmanaged fallback:
 *  - Disconnected: the context has no allocator, or its producer or backend is gone.
 *  - InvalidInput: an empty or malformed frame, a span outside its backing, or a backing that is
 *    still Writable or claimed by another admission in flight.
 *  - Capacity: the budget cannot hold the new charges, or the frame has more than
 *    kGraphicsImportMaxBackings distinct backings.
 *  - Allocation: the allocator refused storage or an admission record.
 * @p report, when given, is reset first and describes the import on success.
 */
[[nodiscard]] inline GraphicsResult<GraphicsFrame> importGraphicsFrame(
    GraphicsFrameContext& context, const GraphicsFrame& frame, const GraphicsImportOptions& options = {},
    GraphicsImportReport* const report = nullptr)
{
    using namespace graphics_import_detail;
    if (report != nullptr) *report = {};
    if (!context.isConnected()) return GraphicsFrameError::Disconnected;
    if (!frame.hasImage() && !frame.hasRangeFrame() && !frame.hasPointCloud() && !frame.hasSurfaceMesh())
        return GraphicsFrameError::InvalidInput;

    {
        AdmittedProbe probe{&context};
        graphics_frame_detail::forEachSpan(frame, probe);
        if (probe.error != GraphicsFrameError::None) return probe.error;
        if (probe.admitted)
        {
            if (report != nullptr)
            {
                report->frames = 1U;
                report->sameFrame = true;
            }
            return frame;
        }
    }

    Table table;
    {
        Collect collect{&table, &context, &options};
        graphics_frame_detail::forEachSpan(frame, collect);
        if (collect.error != GraphicsFrameError::None) return collect.error;
    }

    std::array<const GraphicsAllocationRef*, kGraphicsImportMaxBackings> rebinds{};
    std::size_t rebindCount = 0;
    std::size_t materializeCount = 0;
    for (std::size_t index = 0; index < table.count; ++index)
    {
        if (table.entries[index].action == GraphicsImportAction::Rebind)
            rebinds[rebindCount++] = table.entries[index].ref;
        else if (table.entries[index].action == GraphicsImportAction::Materialize)
            ++materializeCount;
    }

    GraphicsImportCounters counters;
    try
    {
        GraphicsFrameBuilder builder(context);

        // Copy first and outside every arena lock: a failure here has charged nothing that survives
        // the builder, because rebinding is committed only after all fallible steps.
        for (std::size_t index = 0; index < table.count; ++index)
        {
            Entry& entry = table.entries[index];
            if (entry.action != GraphicsImportAction::Materialize) continue;
            const std::uintptr_t origin = entry.first - entry.first % entry.alignment;
            const std::size_t pad = static_cast<std::size_t>(entry.first - origin);
            const std::size_t payload = static_cast<std::size_t>(entry.last - entry.first);
            auto reserved = builder.reserve<std::uint8_t>(pad + payload, entry.alignment);
            if (!reserved) return reserved.error();
            auto region = std::move(reserved).value();
            if (pad != 0U) std::memset(region.data(), 0, pad);
            std::memcpy(region.data() + pad, reinterpret_cast<const void*>(entry.first), payload);
            entry.block = builder.seal(std::move(region));
            entry.originAddress = origin;
            ++counters.materializedBackings;
            counters.copyBytes += payload;
            ++counters.materializedByReason[static_cast<std::size_t>(entry.reason)];
        }

        if (materializeCount != 0U)
        {
            builder.revise(frame);
            Rewrite rewrite{&table};
            graphics_frame_detail::forEachSpanMutable(builder.content(), rewrite);
            if (!rewrite.ok) return GraphicsFrameError::InvalidInput;
        }

        // Commit the in-place bindings atomically; only publish() remains and it neither allocates nor
        // fails for a content that was valid before the rewrite.
        if (rebindCount != 0U)
        {
            auto charged = context.rebindExternal(rebinds.data(), rebindCount);
            if (!charged) return charged.error();
            counters.reboundBackings = rebindCount;
            counters.reboundBytes = charged.value();
        }

        counters.frames = 1U;
        GraphicsResult<GraphicsFrame> result = frame;
        if (materializeCount != 0U) result = std::move(builder).publish();
        if (result && report != nullptr)
        {
            static_cast<GraphicsImportCounters&>(*report) = counters;
            report->sameFrame = materializeCount == 0U;
        }
        return result;
    }
    catch (const std::exception&)
    {
        return GraphicsFrameError::Allocation;
    }
}
