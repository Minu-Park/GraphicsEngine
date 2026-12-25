#pragma once

/**
 * @file GraphicsViewerTypes.h
 * @brief Qt-free payload ingress, source identity and observation types of GraphicsViewer.
 *
 * `GraphicsViewer::setFrame()` is the only external frame-data ingress. A call
 * names its source with a `GraphicsSourceBinding` resolved on the GUI thread by
 * `GraphicsViewer::sourceBinding()`, optionally fences the producer route and the
 * committed source revision, and observes the admitted ticket's single terminal
 * outcome through `GraphicsSubmitOptions::onOutcome`.
 *
 * The types are plain C++17 value types. They do not depend on Qt, device SDKs,
 * DeviceSession or processing nodes.
 */

#include <GraphicsEngine/GraphicsFrame.h>
#include "GraphicsPresentation.h"
#include "GraphicsPresentationConfig.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

/** Acquisition capacity requested by an explicit settings Apply. Revisions are scoped to a binding. */
struct GraphicsFrameResourceRequest
{
    std::uint32_t requestedFrameCapacity = 16;
    std::uint64_t requestRevision = 0;
    std::uint64_t bindingGeneration = 0;
    std::optional<std::uint64_t> peerEpoch;
};

/** How one acquisition source currently receives frames. */
enum class GraphicsFrameReceptionKind : std::uint8_t
{
    Unknown = 0,
    /** Direct into pre-registered fixed buffers. */
    Direct = 1,
    /** One copy into ordinary elastic frame memory. */
    Copy = 2
};

/** Per-source reception observation carried by GraphicsFrameResourceSnapshot. */
struct GraphicsFrameSourceSnapshot
{
    std::uint32_t sourceIndex = 0;
    /** UTF-8 display name of the source; empty when unnamed. */
    std::string sourceName;
    GraphicsFrameReceptionKind receptionKind = GraphicsFrameReceptionKind::Unknown;
    std::uint64_t bufferCount = 0;
    std::uint64_t bufferBytes = 0;
    /** Buffers currently held by the camera/producer; absent when not known. */
    std::optional<std::uint64_t> withDevice;
    /** Buffers currently held by readers; absent when not known. */
    std::optional<std::uint64_t> inUseByReaders;
    /** Free/available buffers; absent when not known. */
    std::optional<std::uint64_t> freeBuffers;
    std::uint64_t deliveredFrames = 0;
    std::uint64_t copiedOnShortageFrames = 0;
};

/** A copied frame resource observation supplied by the acquisition binding owner. */
struct GraphicsFrameResourceSnapshot
{
    std::uint64_t requestRevision = 0;
    std::uint64_t bindingGeneration = 0;
    std::optional<std::uint64_t> peerEpoch;
    std::uint64_t observationRevision = 0;
    /** True when the binding owner refused the frame-capacity request. */
    bool requestRefused = false;
    /** Frame capacity actually applied by the binding owner; absent when not yet reported. */
    std::optional<std::uint64_t> appliedFrameCapacity;
    std::optional<std::uint64_t> globalMemoryBudgetBytes;
    std::optional<std::uint64_t> allocatedMemoryBytes;
    std::vector<GraphicsFrameSourceSnapshot> sources;
};

/**
 * Identity of one registered source for the lifetime of one topology.
 *
 * `slot` is the position in the registered topology (slot 0 is the implicit
 * source that always exists). `incarnation` is never reused: re-registering the
 * topology, even with identical source IDs, invalidates every older handle.
 */
struct GraphicsSourceBinding
{
    std::uint32_t slot = 0;
    /** Zero never names a live binding. */
    std::uint64_t incarnation = 0;

    [[nodiscard]] bool valid() const noexcept { return incarnation != 0; }
    [[nodiscard]] friend bool operator==(const GraphicsSourceBinding& left,
                                         const GraphicsSourceBinding& right) noexcept
    {
        return left.slot == right.slot && left.incarnation == right.incarnation;
    }
    [[nodiscard]] friend bool operator!=(const GraphicsSourceBinding& left,
                                         const GraphicsSourceBinding& right) noexcept
    {
        return !(left == right);
    }
};

/**
 * One committed version of a source. Revision zero means no committed root in
 * the current incarnation and is usable as a compare-and-set predicate. Equality
 * compares the incarnation and the viewer-local commit serial only.
 */
struct GraphicsSourceRevision
{
    GraphicsSourceBinding source;
    std::uint64_t revision = 0;

    [[nodiscard]] friend bool operator==(const GraphicsSourceRevision& left,
                                         const GraphicsSourceRevision& right) noexcept
    {
        return left.source == right.source && left.revision == right.revision;
    }
    [[nodiscard]] friend bool operator!=(const GraphicsSourceRevision& left,
                                         const GraphicsSourceRevision& right) noexcept
    {
        return !(left == right);
    }
};

/** A resource qualified by its owning source; resource IDs are only unique inside one root. */
struct GraphicsResourceKey
{
    GraphicsSourceBinding source;
    std::string resourceId;

    [[nodiscard]] friend bool operator==(const GraphicsResourceKey& left,
                                         const GraphicsResourceKey& right) noexcept
    {
        return left.source == right.source && left.resourceId == right.resourceId;
    }
    [[nodiscard]] friend bool operator!=(const GraphicsResourceKey& left,
                                         const GraphicsResourceKey& right) noexcept
    {
        return !(left == right);
    }
};

/** Identity of one admitted request; the admission sequence is viewer-global and monotonic. */
struct GraphicsFrameTicket
{
    GraphicsSourceBinding source;
    std::uint64_t admissionSequence = 0;
};

/** Admission status of one `setFrame()` call. */
enum class GraphicsSubmitStatus
{
    Accepted,
    /** The request took an occupied LatestOnly slot; the displaced ticket reports `Superseded`. */
    ReplacedPending,
    InvalidPayload,
    WrongStorageDomain,
    UnregisteredSource,
    StaleBinding,
    StaleRoute,
    RevisionConflict,
    RejectedCapacity,
    /** Above the pending byte cap while another frame occupies the queue. */
    Oversize,
    ShuttingDown
};

/** Terminal outcome of one admitted ticket; exactly one is delivered per ticket. */
enum class GraphicsFrameOutcome
{
    Applied,
    Superseded,
    Cancelled,
    StaleBinding,
    StaleRoute,
    RevisionConflict
};

/**
 * Terminal receipt of an admitted ticket. `committed` and `root` are set for
 * `Applied` only and name the exact committed source revision and immutable root.
 * `Applied` is a data commit, not a paint: a hidden viewer commits the same way and
 * renders its current root when it is shown again.
 */
struct GraphicsFrameEvent
{
    GraphicsFrameTicket ticket;
    GraphicsFrameOutcome outcome = GraphicsFrameOutcome::Cancelled;
    std::optional<GraphicsSourceRevision> committed;
    std::shared_ptr<const GraphicsFrame> root;
};

/**
 * Optional source, fences and observer of one `setFrame()` call.
 *
 * `source` null selects the implicit source. `expectedRevision` makes the
 * request conditional: it is checked at admission, after every credit wait and
 * at the commit point, and a conditional request takes the non-coalescing
 * one-shot lane. `routeToken` invalidates a producer that was replaced.
 *
 * `onOutcome` runs once per admitted ticket and never for a refusal. It runs on
 * the GUI thread for an apply, a commit rejection or a GUI clear, and on the displacing
 * ingress thread for a `Superseded` ticket displaced from a worker call, and on
 * the shutdown caller for a worker shutdown cancellation. A worker-thread
 * handler must not touch widgets, including deleting the viewer; it requests
 * disposal on the GUI thread. Only a GUI-thread handler of a viewer that is not
 * already being destroyed may delete the viewer synchronously (see the
 * `GraphicsViewer` class documentation).
 */
struct GraphicsSubmitOptions
{
    std::optional<GraphicsSourceBinding> source;
    std::optional<GraphicsSourceRevision> expectedRevision;
    std::optional<GraphicsPresentationRouteToken> routeToken;
    std::function<void(const GraphicsFrameEvent&)> onOutcome;
};

/** Result of one `setFrame()` admission. A refusal carries no ticket and invokes no callback. */
struct GraphicsSubmitResult
{
    GraphicsSubmitStatus status = GraphicsSubmitStatus::ShuttingDown;
    std::optional<GraphicsFrameTicket> ticket;
    GraphicsDisplayQueuePolicy admittedAs = GraphicsDisplayQueuePolicy::LatestOnly;
    std::uint64_t configEpoch = 0;
    std::chrono::nanoseconds admissionWait{0};

    [[nodiscard]] bool admitted() const noexcept
    {
        return status == GraphicsSubmitStatus::Accepted
            || status == GraphicsSubmitStatus::ReplacedPending;
    }
};

/** One committed source: binding, revision, descriptor and the original immutable root. */
struct GraphicsSourceSnapshot
{
    GraphicsSourceRevision revision;
    GraphicsSourceDescriptor descriptor;
    std::shared_ptr<const GraphicsFrame> root;
};

/**
 * Immutable scene: populated sources in descriptor order with their shared
 * roots, plus the active qualified key if populated. No combined frame is built.
 */
struct GraphicsSceneSnapshot
{
    std::vector<GraphicsSourceSnapshot> sources;
    std::optional<GraphicsResourceKey> active;
};

/** Why the primary selection changed. */
enum class GraphicsPrimaryChange
{
    Replaced,
    Selection,
    Cleared
};

/** Posted after the transaction that changed the primary selection or cleared it. */
struct GraphicsPrimaryCommit
{
    GraphicsPrimaryChange change = GraphicsPrimaryChange::Cleared;
    /** Exact snapshot of the new primary source; empty when cleared. */
    std::optional<GraphicsSourceSnapshot> snapshot;
    /** Producer route of the frame that caused the change, if any. */
    std::shared_ptr<const GraphicsPresentationRouteState> route;
};
