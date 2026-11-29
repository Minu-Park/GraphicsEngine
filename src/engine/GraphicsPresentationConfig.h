#pragma once

/**
 * @file GraphicsPresentationConfig.h
 * @brief Public presentation capacity configuration types.
 *
 * These types describe the bounded ingress contract without depending on
 * DeviceSession, processing nodes, or device SDKs. The payload ingress types
 * (`GraphicsSubmitOptions`, `GraphicsSubmitResult`, tickets and outcome events)
 * live in `GraphicsViewerTypes.h`.
 */

#include "GraphicsPresentation.h"

#include <cstdint>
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
    std::uint32_t maxPendingFrames = 4;
    /** Soft pending-byte cap; kMinimumPendingBytes..kMaximumPendingBytes. */
    std::uint64_t maxPendingBytes = 4ull << 30;
    [[nodiscard]] bool isValid() const noexcept
    {
        return maxPendingFrames >= kMinimumPendingFrames && maxPendingFrames <= kMaximumPendingFrames
            && maxPendingBytes >= kMinimumPendingBytes
            && maxPendingBytes <= kMaximumPendingBytes;
    }

    [[nodiscard]] bool operator==(const GraphicsPresentationConfig& other) const noexcept
    {
        return policy == other.policy
            && maxPendingFrames == other.maxPendingFrames
            && maxPendingBytes == other.maxPendingBytes;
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
     * Above the pending byte cap: admitted alone when
     * nothing else is pending (LatestOnly may replace its own only slot), and
     * refused as oversize while another frame is pending.
     */
    Exclusive,
};

/** Classifies `frameBytes` against `config` using the scheduler admission rules. */
[[nodiscard]] inline GraphicsFrameAdmissionBand graphicsFrameAdmissionBand(
    const GraphicsPresentationConfig& config, const std::uint64_t frameBytes) noexcept
{
    if (frameBytes == 0U)
        return GraphicsFrameAdmissionBand::Unknown;
    if (frameBytes > config.maxPendingBytes)
        return GraphicsFrameAdmissionBand::Exclusive;
    return GraphicsFrameAdmissionBand::Normal;
}

/**
 * Frames of `frameBytes` the caps admit, independent of policy:
 * min(maxPendingFrames, maxPendingBytes / frameBytes) when Normal, 1 when
 * Exclusive, 0 when Unknown.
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
