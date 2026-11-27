#pragma once

/**
 * @file GraphicsPresentationConfig.h
 * @brief Public presentation capacity configuration and submission result types.
 *
 * These types describe the bounded ingress contract without depending on
 * DeviceSession, processing nodes, or device SDKs.
 */

#include "GraphicsPresentation.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

/** Queue policy selected by a presentation configuration. */
enum class GraphicsDisplayQueuePolicy
{
    LatestOnly,
    Ordered
};

/** Bounded presentation ingress limits. */
struct GraphicsPresentationConfig
{
    /** Smallest accepted pending FIFO depth. */
    static constexpr std::uint32_t kMinimumPendingFrames = 1U;
    /** Largest accepted pending FIFO depth. */
    static constexpr std::uint32_t kMaximumPendingFrames = 10U;
    /** Smallest accepted soft pending-byte cap (64 MiB). */
    static constexpr std::uint64_t kMinimumPendingBytes = 64ull << 20;
    /** Largest accepted soft pending-byte cap (16 GiB). */
    static constexpr std::uint64_t kMaximumPendingBytes = 16ull << 30;

    GraphicsDisplayQueuePolicy policy = GraphicsDisplayQueuePolicy::LatestOnly;
    /** Pending FIFO depth; kMinimumPendingFrames..kMaximumPendingFrames. */
    std::uint32_t maxPendingFrames = 2;
    /** Soft pending-byte cap; kMinimumPendingBytes..kMaximumPendingBytes. */
    std::uint64_t maxPendingBytes = 1ull << 30;
    /** Optional per-frame ceiling: 0 is unlimited; otherwise at least maxPendingBytes. */
    std::uint64_t hardFrameCeiling = 0;

    /** @brief Tests only an explicitly configured per-frame ceiling; zero disables it. */
    [[nodiscard]] bool exceedsFrameCeiling(const std::uint64_t frameBytes) const noexcept
    {
        return hardFrameCeiling != 0U && frameBytes > hardFrameCeiling;
    }

    [[nodiscard]] bool isValid() const noexcept
    {
        return maxPendingFrames >= kMinimumPendingFrames && maxPendingFrames <= kMaximumPendingFrames
            && maxPendingBytes >= kMinimumPendingBytes
            && maxPendingBytes <= kMaximumPendingBytes
            && (hardFrameCeiling == 0U || hardFrameCeiling >= maxPendingBytes);
    }

    [[nodiscard]] bool operator==(const GraphicsPresentationConfig& other) const noexcept
    {
        return policy == other.policy
            && maxPendingFrames == other.maxPendingFrames
            && maxPendingBytes == other.maxPendingBytes
            && hardFrameCeiling == other.hardFrameCeiling;
    }

    [[nodiscard]] bool operator!=(const GraphicsPresentationConfig& other) const noexcept
    {
        return !(*this == other);
    }
};

/** How the configured caps admit a frame of a given byte size. */
enum class GraphicsFrameAdmissionBand
{
    /** No frame size known yet. */
    Unknown,
    /** Within the pending byte cap; admitted subject to frame and byte caps. */
    Normal,
    /**
     * Above the pending byte cap, within any configured ceiling: admitted alone when
     * nothing else is pending (LatestOnly may replace its own only slot), and
     * rejected as oversize while another frame is pending.
     */
    Exclusive,
    /** Above an explicitly configured hard ceiling; always rejected as oversize. */
    Oversize
};

/** Classifies `frameBytes` against `config` using the scheduler admission rules. */
[[nodiscard]] inline GraphicsFrameAdmissionBand graphicsFrameAdmissionBand(
    const GraphicsPresentationConfig& config, const std::uint64_t frameBytes) noexcept
{
    if (frameBytes == 0U)
        return GraphicsFrameAdmissionBand::Unknown;
    if (config.exceedsFrameCeiling(frameBytes))
        return GraphicsFrameAdmissionBand::Oversize;
    if (frameBytes > config.maxPendingBytes)
        return GraphicsFrameAdmissionBand::Exclusive;
    return GraphicsFrameAdmissionBand::Normal;
}

/**
 * Frames of `frameBytes` the caps admit, independent of policy:
 * min(maxPendingFrames, maxPendingBytes / frameBytes) when Normal, 1 when
 * Exclusive, 0 when Oversize or Unknown.
 */
[[nodiscard]] inline std::uint32_t graphicsEffectiveDepth(
    const GraphicsPresentationConfig& config, const std::uint64_t frameBytes) noexcept
{
    switch (graphicsFrameAdmissionBand(config, frameBytes))
    {
    case GraphicsFrameAdmissionBand::Normal:
        return static_cast<std::uint32_t>(
            config.maxPendingBytes / frameBytes < config.maxPendingFrames
                ? config.maxPendingBytes / frameBytes
                : config.maxPendingFrames);
    case GraphicsFrameAdmissionBand::Exclusive:
        return 1U;
    case GraphicsFrameAdmissionBand::Oversize:
    case GraphicsFrameAdmissionBand::Unknown:
        break;
    }
    return 0U;
}

/**
 * Upper bound of retained frame bytes: the pending bound plus the in-flight
 * and current frames (2 * frameBytes). The pending bound is maxPendingBytes,
 * or frameBytes itself in the Exclusive band where one such frame may be
 * pending alone. Saturates at the uint64 maximum.
 */
[[nodiscard]] inline std::uint64_t graphicsWorstCaseRetainedBytes(
    const GraphicsPresentationConfig& config, const std::uint64_t frameBytes) noexcept
{
    constexpr std::uint64_t maximum = ~std::uint64_t(0);
    const std::uint64_t pendingBound =
        graphicsFrameAdmissionBand(config, frameBytes) == GraphicsFrameAdmissionBand::Exclusive
            ? frameBytes : config.maxPendingBytes;
    const std::uint64_t leases = frameBytes > maximum / 2U ? maximum : frameBytes * 2U;
    return pendingBound > maximum - leases ? maximum : pendingBound + leases;
}

/** Terminal or admission status for one presentation submission. */
enum class GraphicsSubmitStatus
{
    Accepted,
    ReplacedPending,
    RejectedCapacity,
    Oversize,
    UnregisteredSource,
    Stale,
    InvalidPayload,
    WrongStorageDomain,
    ShuttingDown
};

/** Result of one scheduler submission. */
struct GraphicsSubmitResult
{
    GraphicsSubmitStatus status = GraphicsSubmitStatus::ShuttingDown;
    GraphicsDisplayQueuePolicy admittedAs = GraphicsDisplayQueuePolicy::LatestOnly;
    std::uint64_t configEpoch = 0;
    std::uint64_t admissionSequence = 0;
    std::chrono::nanoseconds admissionWait{0};

    [[nodiscard]] bool admitted() const noexcept
    {
        return status == GraphicsSubmitStatus::Accepted
            || status == GraphicsSubmitStatus::ReplacedPending;
    }
};

/**
 * @brief Optional routing and completion fields for the unified setFrame ingress.
 *
 * `sourceId` empty targets the single implicit source. `routeToken` invalidates
 * a producer that has been replaced before admission or GUI application.
 * `onApplied` runs on the GUI thread after the primary apply, including a
 * hidden-view skip.
 */
struct GraphicsSubmitOptions
{
    std::string sourceId;
    std::optional<GraphicsPresentationRouteToken> routeToken;
    std::uint64_t frameSequence = 0;
    std::function<void()> onApplied;
    /** Runs on the GUI thread only for an applied primary payload. */
    std::function<void()> onPresented;
};

/** Readback of the requested and currently effective ingress configuration. */
struct GraphicsPresentationConfigState
{
    GraphicsPresentationConfig requested;
    GraphicsPresentationConfig effective;
    std::uint64_t configEpoch = 0;
    bool pending = false;
    /** "ordered-drain" or "latest-drain" while a policy barrier is pending. */
    std::string pendingReason;
    std::uint64_t lastFrameBytes = 0;
    /** graphicsEffectiveDepth(requested, lastFrameBytes); see its bands. */
    std::uint32_t effectiveDepthForLastFrame = 0;
    /** graphicsWorstCaseRetainedBytes(requested, lastFrameBytes). */
    std::uint64_t worstCaseRetainedBytes = 0;
    /**
     * maxPendingFrames + 2, plus one LatestOnly slot per registered source and
     * one for the unnamed source when the configured policy is LatestOnly.
     * Follows the configured policy only: LatestOnly slots created by an
     * explicit-mode submission under an Ordered configuration are not counted.
     */
    std::uint32_t worstCaseProducerLeases = 0;
};
