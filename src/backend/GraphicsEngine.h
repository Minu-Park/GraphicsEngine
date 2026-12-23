#pragma once

/**
 * @file GraphicsEngine.h
 * @brief Headless application-wide GraphicsEngine backend service.
 *
 * Owns managed frame-storage admission, per-producer and global budgets,
 * allocation-level accounting, pooled block reuse, and technical viewer
 * registration. Constructed explicitly as an RAII service with no singleton.
 */

#include "GraphicsEngineBackendExport.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsFrameImport.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace graphics_backend_detail {
class ManagedArena;
struct SharedArenaAccess;
}

/** Owner of a frame resource decision. */
enum class GraphicsResourceComponent : std::uint8_t { Host, Broker, Arena, Peer };

/** Cause established by the owner of a decision. */
enum class GraphicsResourceCause : std::uint8_t
{
    Unknown,
    SystemHeadroomPressure,
    ConfiguredLimit,
    RetainedBackingShortage,
    PlatformAllocation,
    MetadataExhaustion,
    InternalFailure
};

/** Native budget sample used by an arena decision. The timestamp uses the local steady clock. */
struct GraphicsResourceSample
{
    bool valid = false;
    std::chrono::steady_clock::time_point capturedAt{};
    std::uint64_t revision = 0;
};

/** Copied evidence from the deciding owner. Fixed budgets have no native sample. */
struct GraphicsResourceEvidence
{
    GraphicsResourceComponent component = GraphicsResourceComponent::Host;
    GraphicsResourceCause cause = GraphicsResourceCause::Unknown;
    std::optional<GraphicsResourceSample> sample;
    std::optional<std::size_t> globalMemoryBudgetBytes;
    std::optional<std::size_t> globalManagedBytes;
};

struct GraphicsProducerConfig
{
    std::string name;
    std::size_t reservedBytes = 0;
    /** Independent hard cap. An absent cap follows arena admission; an explicit zero is invalid. */
    std::optional<std::size_t> maxBytes = std::nullopt;
};

struct GraphicsViewerInfo
{
    std::string name;
};

struct GraphicsProducerStats
{
    std::uint64_t id = 0;
    std::string name;
    std::size_t reservedBytes = 0;
    /** Configured hard cap, or no value when only arena admission applies. */
    std::optional<std::size_t> maxBytes = std::nullopt;
    std::size_t writableBytes = 0;
    std::size_t publishedBytes = 0;
    std::size_t idleBytes = 0;
    std::size_t quarantinedBytes = 0;
    std::size_t adoptedBytes = 0;
    std::size_t borrowedBytes = 0;
    std::size_t managedBytes = 0;
    std::size_t mappedBytes = 0;
    std::size_t mappedIdleBytes = 0;
    std::size_t mappedRegions = 0;
    std::size_t grantedCredits = 0;
    /** Cumulative GraphicsProducer::importFrame() outcomes of this producer. */
    GraphicsImportCounters imports;
};

struct GraphicsEngineStats
{
    /** Fixed budget, or the Adaptive effective budget: max(floor, sampled ceiling), the floor when no valid sample applies. */
    std::size_t globalBudgetBytes = 0;
    /** Conservative, page-rounded commitment tracked by the adaptive arena. */
    std::size_t commitmentBytes = 0;
    /** Commitment still withheld for detached blocks awaiting destruction. */
    std::size_t destructionPendingBytes = 0;
    std::size_t writableBytes = 0;
    std::size_t publishedBytes = 0;
    std::size_t idleBytes = 0;
    std::size_t quarantinedBytes = 0;
    std::size_t adoptedBytes = 0;
    std::size_t borrowedBytes = 0;
    std::size_t managedBytes = 0;
    std::size_t mappedBytes = 0;
    std::size_t mappedIdleBytes = 0;
    std::size_t mappedRegions = 0;
    std::size_t grantedCredits = 0;
    std::size_t activeProducers = 0;
    std::size_t attachedViewers = 0;
    /** Cumulative GraphicsProducer::importFrame() outcomes of every producer, including retired ones. */
    GraphicsImportCounters imports;
    std::vector<GraphicsProducerStats> producers;
};

/**
 * Move-only RAII handle owning one registered producer's Managed frame context.
 *
 * The context carries a producer-owned GraphicsFrameContentPool of
 * GraphicsFrameContext::kLocalContentPoolCapacity slots: a Managed producer has
 * no slot or credit count of its own (its bound is a byte budget), so it uses the
 * same rule as GraphicsLocalFrameContextSource. Outstanding frames keep the pool
 * alive through its allocator after the producer is gone; a frame beyond the bound
 * takes the pool's counted heap fallback. Moving the producer moves the pool with
 * the context, and a moved-from producer has no context allocator and no pool.
 */
class GRAPHICSENGINEBACKEND_EXPORT GraphicsProducer final
{
public:
    GraphicsProducer() noexcept = default;
    GraphicsProducer(const GraphicsProducer&) = delete;
    GraphicsProducer& operator=(const GraphicsProducer&) = delete;
    GraphicsProducer(GraphicsProducer&& other) noexcept;
    GraphicsProducer& operator=(GraphicsProducer&& other) noexcept;
    ~GraphicsProducer();

    [[nodiscard]] std::uint64_t id() const noexcept { return m_id; }
    [[nodiscard]] const std::string& name() const noexcept { return m_name; }
    [[nodiscard]] bool isActive() const noexcept;
    [[nodiscard]] GraphicsFrameContext& context() noexcept { return m_context; }
    [[nodiscard]] const GraphicsFrameContext& context() const noexcept { return m_context; }

    /**
     * The single frame-level import boundary: makes @p frame usable by this producer's engine domain and
     * returns it. Every backing already admitted in the domain returns the same handle with no copy and no
     * new charge. A Published, immutable Local or external backing is bound into the domain in place and
     * charged once per block. A backing is copied into Managed storage only when ownership or shareability
     * requires it, and each copy records its GraphicsMaterializeReason in @p report and in stats().
     * Backings shared by several resources map to one result backing. All or nothing: on failure nothing
     * stays admitted or charged, and there is no unmanaged fallback. Fails with Disconnected for an inactive
     * or unregistered producer or a shut-down engine, Capacity, Allocation, or InvalidInput. The algorithm
     * is importGraphicsFrame() in engine/GraphicsFrameImport.h, which runs on the context so that callers
     * holding only a context share it; this method adds the connection check against the engine and the
     * stats accounting. @p report is reset and filled on success.
     */
    [[nodiscard]] GraphicsResult<GraphicsFrame> importFrame(const GraphicsFrame& frame,
                                                            const GraphicsImportOptions& options = {},
                                                            GraphicsImportReport* report = nullptr);

private:
    friend class GraphicsEngine;
    friend struct graphics_backend_detail::SharedArenaAccess;

    GraphicsProducer(std::uint64_t id, std::string name,
                     std::weak_ptr<graphics_backend_detail::ManagedArena> arena,
                     GraphicsFrameContext context) noexcept;
    void unregister() noexcept;

    std::uint64_t m_id = 0;
    std::string m_name;
    std::weak_ptr<graphics_backend_detail::ManagedArena> m_arena;
    GraphicsFrameContext m_context{nullptr};
};

/** Move-only RAII technical viewer registration; detaches on destruction. */
class GRAPHICSENGINEBACKEND_EXPORT GraphicsViewerRegistration final
{
public:
    GraphicsViewerRegistration() noexcept = default;
    GraphicsViewerRegistration(const GraphicsViewerRegistration&) = delete;
    GraphicsViewerRegistration& operator=(const GraphicsViewerRegistration&) = delete;
    GraphicsViewerRegistration(GraphicsViewerRegistration&& other) noexcept;
    GraphicsViewerRegistration& operator=(GraphicsViewerRegistration&& other) noexcept;
    ~GraphicsViewerRegistration();

    [[nodiscard]] std::uint64_t id() const noexcept { return m_id; }
    [[nodiscard]] const std::string& name() const noexcept { return m_name; }
    [[nodiscard]] bool isAttached() const noexcept;
    explicit operator bool() const noexcept { return isAttached(); }
    void detach() noexcept;

private:
    friend class GraphicsEngine;
    friend struct graphics_backend_detail::SharedArenaAccess;

    GraphicsViewerRegistration(std::uint64_t id, std::string name,
                               std::weak_ptr<graphics_backend_detail::ManagedArena> arena) noexcept;

    std::uint64_t m_id = 0;
    std::string m_name;
    std::weak_ptr<graphics_backend_detail::ManagedArena> m_arena;
};

/** Headless, non-QObject, RAII GraphicsEngine backend service. */
class GRAPHICSENGINEBACKEND_EXPORT GraphicsEngine final
{
public:
    struct Config
    {
        enum class BudgetMode : std::uint8_t { Fixed, Adaptive };
        /** Exact payload budget in Fixed mode; must be positive there and zero in Adaptive mode. */
        std::size_t globalBudgetBytes = 0;
        BudgetMode budgetMode = BudgetMode::Fixed;
        /**
         * Positive Adaptive floor: the byte budget Fixed mode would use. Commitments whose
         * resulting payload charge stays at or below the floor are always admitted; growth
         * above it follows the sampled budget. Must be zero in Fixed mode.
         */
        std::size_t adaptiveFloorBytes = 0;

        /** Enables native memory sampling above a positive floor budget. */
        [[nodiscard]] static Config adaptive(std::size_t floorBytes) noexcept
        {
            return {0U, BudgetMode::Adaptive, floorBytes};
        }
    };

    /** Whether native Adaptive budget mode is usable on the platform this build runs on. */
    enum class AdaptiveSupport : std::uint8_t
    {
        /** Native sampling and shared-backing provisioning are implemented and validated. */
        Supported,
        /** Shared-backing provisioning is not implemented; Adaptive shared allocation fails closed. */
        Unsupported,
        /** The platform has native sampling but has not been validated for Adaptive activation. */
        Unvalidated,
    };

    /**
     * Reports, without constructing an engine, whether `Config::adaptive(floorBytes)` may be activated on this platform.
     * A consumer that chooses the budget mode at startup selects Adaptive only for `Supported`; the engine itself
     * does not consult the result and never falls back to Fixed.
     */
    [[nodiscard]] static AdaptiveSupport adaptiveSupport() noexcept;

    explicit GraphicsEngine(Config config);
    /**
     * Runs shutdown: refuses new grants, waits without bound for Writable
     * allocations reserved by other threads to publish or abort, detaches
     * viewers, frees idle pools, and drops the arena. Callers must stop
     * producers before destruction; any Writable region held by the shutdown
     * thread itself is excluded from the wait to avoid self-deadlock.
     */
    ~GraphicsEngine();

    GraphicsEngine(const GraphicsEngine&) = delete;
    GraphicsEngine& operator=(const GraphicsEngine&) = delete;
    GraphicsEngine(GraphicsEngine&&) = delete;
    GraphicsEngine& operator=(GraphicsEngine&&) = delete;

    [[nodiscard]] GraphicsResult<GraphicsProducer> registerProducer(GraphicsProducerConfig config);
    [[nodiscard]] GraphicsViewerRegistration attachViewer(GraphicsViewerInfo info);
    [[nodiscard]] GraphicsEngineStats stats() const;
    /**
     * Marks the engine shutting down so new registerProducer() and allocation
     * grants return Disconnected while outstanding releases, aborts, and viewer
     * detaches continue working. Callers must stop active producers before
     * destroying the engine because ~GraphicsEngine() waits without bound for
     * other threads' open Writable regions.
     */
    void beginShutdown() noexcept;

private:
    friend struct graphics_backend_detail::SharedArenaAccess;

    GraphicsEngine(Config config, bool startNativeSampler);

    std::shared_ptr<graphics_backend_detail::ManagedArena> m_arena;
};
