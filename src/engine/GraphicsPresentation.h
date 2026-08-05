#pragma once

/**
 * @file GraphicsPresentation.h
 * @brief Thread-safe presentation ingress contract for GraphicsEngine.
 *
 * The contract is deliberately independent of DeviceSession, processing
 * nodes, and device SDKs. Producers submit a neutral payload; GraphicsEngine
 * owns GUI-thread marshalling, bounded mailbox policy, and optional strict
 * presentation completion.
 */

#include "GraphicsSceneTypes.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <variant>

enum class GraphicsPresentationPolicy
{
    /** Every admitted frame is applied; worker callers wait for completion. */
    Strict,
    /** Keep one pending frame and replace it with the newest input. */
    LatestOnly
};

/** Statistics for the bounded latest-only GraphicsEngine presentation mailbox. */
struct GraphicsPresentationStats
{
    std::uint64_t input = 0;
    std::uint64_t coalesced = 0;
    std::uint64_t presented = 0;
    std::uint64_t staleDiscarded = 0;
    std::uint64_t queueDepth = 0;
    std::uint64_t maxQueueDepth = 0;
};

/**
 * A sensor-neutral frame accepted by GraphicsEngine's live presentation
 * ingress.
 *
 * `automaticDisplayMode` is an optional output-kind hint. GraphicsEngine
 * applies it only when the hint changes, so a user's manual mode selection is
 * preserved during a same-type stream. `onApplied` is a GUI-thread adapter
 * hook for host-owned side outputs; it runs after the primary setter has been
 * applied (or intentionally skipped for a hidden target) and before strict
 * presentation completion is acknowledged.
 */
struct GraphicsPresentationFrame
{
    std::variant<QImage, GraphicsImage, GraphicsScene3D> payload;
    std::optional<GraphicsDisplayMode> automaticDisplayMode;
    std::uint64_t frameSequence = 0;
    std::function<void()> onApplied;
};
