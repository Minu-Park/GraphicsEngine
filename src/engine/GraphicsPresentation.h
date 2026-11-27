#pragma once

/**
 * @file GraphicsPresentation.h
 * @brief Thread-safe presentation ingress contract for GraphicsViewer.
 *
 * The contract is deliberately independent of DeviceSession, processing
 * nodes, and device SDKs. Producers submit a neutral payload; GraphicsViewer
 * owns GUI-thread marshalling, bounded ordered/latest admission, and optional
 * strict presentation completion.
 */

#include "GraphicsFrame.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

/** Stable identity and title for one independently updating presentation source. */
struct GraphicsSourceDescriptor
{
    unsigned int index = 0;
    std::string id;
    std::string displayName;
};

enum class GraphicsPresentationPolicy
{
    /**
     * Every admitted frame is applied. A non-GUI caller waits until the
     * corresponding paint/render completes. With Live analysis enabled this
     * includes paired analysis and adaptive UI slack; worker callers share the
     * bounded non-coalescing FIFO with Ordered. A GUI-thread caller applies
     * directly and returns without blocking its own event loop.
     */
    Strict,
    /** Keep one pending frame and replace it with the newest input. */
    LatestOnly,
    /** Keep one pending frame and preserve FIFO order. Workers block while full.
     *  GUI calls defer behind Strict/active presentation and return false if that slot is full.
     */
    Ordered
};

/**
 * Shared generation state for one producer-to-view presentation route.
 *
 * Advancing the generation invalidates every token issued for the previous
 * producer instance without clearing the view's currently applied content.
 */
class GraphicsPresentationRouteState final
{
public:
    [[nodiscard]] std::uint64_t advanceGeneration() noexcept
    {
        return _generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    }

    [[nodiscard]] std::uint64_t currentGeneration() const noexcept
    {
        return _generation.load(std::memory_order_acquire);
    }

private:
    std::atomic<std::uint64_t> _generation{0};
};

/** Identifies the producer generation that created one presentation frame. */
struct GraphicsPresentationRouteToken
{
    std::shared_ptr<const GraphicsPresentationRouteState> state;
    std::uint64_t generation = 0;

    [[nodiscard]] bool isCurrent() const noexcept
    {
        return state != nullptr
            && generation != 0
            && state->currentGeneration() == generation;
    }
};

/**
 * @brief Per-source presentation outcomes.
 *
 * `input` counts frames that passed shutdown and source-registry admission.
 * `rejected` counts the terminal rejections after that point (stale, invalid,
 * capacity, or oversize). `coalesced` counts a replaced LatestOnly slot and
 * `presented` counts an applied frame.
 */
struct GraphicsSourcePresentationStats
{
    std::string sourceId;
    std::uint64_t input = 0;
    std::uint64_t coalesced = 0;
    std::uint64_t rejected = 0;
    std::uint64_t presented = 0;
    /** New content painted for this source; a revision replaced before paint is not counted. */
    std::uint64_t painted = 0;
    /** New content rendered on the 3D VTK surface for this source; replaced revisions are not counted. */
    std::uint64_t rendered = 0;
    /**
     * Observation only. Submitted conversions, queued visible backend payloads, or installed
     * revisions for this source replaced before paint or render completion.
     */
    std::uint64_t superseded = 0;
    /** Submissions for this source skipped at GUI application because the GraphicsViewer target is hidden. */
    std::uint64_t skippedHidden = 0;
    /** Submissions or queued/in-flight conversions for this source dropped by clear, re-registration, or shutdown. */
    std::uint64_t cancelled = 0;
    /** Submissions or conversions for this source discarded because route, revision, mode, viewport, or display options became stale. */
    std::uint64_t staleDiscarded = 0;
};

/**
 * Statistics for the bounded GraphicsViewer presentation ingress.
 *
 * Every admitted input ends in exactly one outcome, so after the ingress is
 * idle: `input == presented + skipped + coalesced + staleDiscarded +
 * cancelled + rejectedCapacity + oversize + invalidPayload + queueDepth`.
 * `unregisteredSource` and shutdown rejections happen before input admission.
 * While frames are pending or a Strict frame is in flight, the difference is
 * at most `queueDepth` plus the in-flight Strict frames.
 */
struct GraphicsPresentationStats
{
    /** Frames that passed shutdown and source-registry admission. */
    std::uint64_t input = 0;
    /** LatestOnly frames replaced by a newer frame from the same source. */
    std::uint64_t coalesced = 0;
    /** Frames applied to the visible view. */
    std::uint64_t presented = 0;
    /** Frames whose producer route was invalidated before GUI application. */
    std::uint64_t staleDiscarded = 0;
    /** Pending frames dropped by clear, source re-registration, or shutdown. */
    std::uint64_t cancelled = 0;
    /** Frames reaching the GUI that were not applied: hidden target or rejected payload. */
    std::uint64_t skipped = 0;
    /** Frames currently pending in the Ordered and LatestOnly slots. */
    std::uint64_t queueDepth = 0;
    std::uint64_t maxQueueDepth = 0;
    /** Capacity rejections after the source and route checks. */
    std::uint64_t rejectedCapacity = 0;
    /** Frames refused because an above-cap frame requires exclusive occupancy. */
    std::uint64_t oversize = 0;
    /** Frames rejected because their explicit source was not registered. */
    std::uint64_t unregisteredSource = 0;
    /** Frames rejected because their payload was invalid. */
    std::uint64_t invalidPayload = 0;
    std::uint64_t wrongStorageDomain = 0;
    std::uint64_t admissionWaitCount = 0;
    std::uint64_t admissionWaitTotalNs = 0;
    std::uint64_t admissionWaitMaxNs = 0;
    /** Pending slots; storage already in flight or retained is not counted again. */
    std::uint64_t pendingBytes = 0;
    std::uint64_t peakPendingBytes = 0;
    /** Pending attribution exceeds the configured soft cap. */
    bool pendingOverCap = false;
    /** Peak pending bytes observed while a LatestOnly slot is replaced. */
    std::uint64_t peakTransientPendingBytes = 0;
    /**
     * Current applied frame plus Live-analysis retention. Storage that is only
     * in flight is in neither this total nor pendingBytes.
     */
    std::uint64_t retainedBytes = 0;
    /** Distinct bytes held by pending, in-flight, current and analysis entries. */
    std::uint64_t physicalBytes = 0;
    std::uint64_t peakRetainedBytes = 0;
    std::uint64_t oldestPendingAgeNs = 0;
    std::vector<GraphicsSourcePresentationStats> perSource;
    /**
     * Observation only. Sum over drawing surfaces (`ImageGraphicsView` and `VtkViewWidget`) of
     * paints or completed VTK renders that drew content newly installed in that view
     * (`ImageViewWidget::setImage` / `setTileImage` and `VtkViewWidget::finishGeometryUpdate`), so
     * each Grid view counts on its own while paints before async conversion completes and repaints
     * of a view's unchanged revision are excluded. Not part of the admission conservation identity.
     */
    std::uint64_t painted = 0;
    /** Observation only. Completed VTK renders that drew newly installed content. */
    std::uint64_t rendered = 0;
    /** Observation only. Conversions or installed revisions superseded/coalesced before paint or render completion. */
    std::uint64_t superseded = 0;
    /** Observation only. Admissions skipped at GUI application while the viewer target is hidden. */
    std::uint64_t skippedHidden = 0;
    /** Observation only. Every image-view paint and completed VTK render, including repaints. */
    std::uint64_t paintCalls = 0;
};

/**
 * A sensor-neutral frame accepted by GraphicsViewer's live presentation
 * ingress.
 *
 * `onApplied` is a GUI-thread adapter hook for host-owned side outputs. It runs
 * after the primary setter and paired Live results have been applied (or
 * intentionally skipped for a hidden target) and before strict presentation
 * completion is acknowledged. A paired Live commit invokes it exactly once.
 * `routeToken` is optional; when present, GraphicsViewer rejects the frame if its producer generation has
 * been invalidated before admission or GUI-thread application.
 */
struct GraphicsPresentationFrame
{
    GraphicsFrame payload;
    /** Empty targets the backward-compatible implicit single source. */
    std::string sourceId;
    std::optional<GraphicsPresentationRouteToken> routeToken;
    std::uint64_t frameSequence = 0;
    std::function<void()> onApplied;
    /** Runs on the GUI thread only when the primary payload was applied. */
    std::function<void()> onPresented;

    [[nodiscard]] bool isRouteCurrent() const noexcept
    {
        return !routeToken.has_value() || routeToken->isCurrent();
    }
};
