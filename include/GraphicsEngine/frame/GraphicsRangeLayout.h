#pragma once

/**
 * @file GraphicsRangeLayout.h
 * @brief Channels of a RangeFrame and their placement in one memory block.
 */

#include "GraphicsAllocation.h"
#include "GraphicsWriteLayout.h"

#include <cstddef>
#include <cstdint>
#include <limits>

/** @brief Channels a Range has besides its Z samples; combine them with `|`. */
enum class GraphicsRangeChannel : std::uint16_t
{
    None = 0U,
    /** An X and a Y coordinate for every sample. */
    XY = 1U << 0U,
    ValidMask = 1U << 1U,
    Intensity = 1U << 2U,
    IntensityValidMask = 1U << 3U,
    Confidence = 1U << 4U,
    ConfidenceValidMask = 1U << 5U,
    /** Unscaled 16-bit sensor codes of the range, intensity and confidence samples. */
    RangeRaw = 1U << 6U,
    IntensityRaw = 1U << 7U,
    ConfidenceRaw = 1U << 8U,
    /** Three bytes per sample. */
    Rgb = 1U << 9U
};

[[nodiscard]] constexpr GraphicsRangeChannel operator|(
    const GraphicsRangeChannel left, const GraphicsRangeChannel right) noexcept
{
    return static_cast<GraphicsRangeChannel>(
        static_cast<std::uint16_t>(left) | static_cast<std::uint16_t>(right));
}

constexpr GraphicsRangeChannel& operator|=(GraphicsRangeChannel& left, const GraphicsRangeChannel right) noexcept
{
    return left = left | right;
}

[[nodiscard]] constexpr bool hasGraphicsRangeChannel(
    const GraphicsRangeChannel channels, const GraphicsRangeChannel channel) noexcept
{
    return (static_cast<std::uint16_t>(channels) & static_cast<std::uint16_t>(channel)) != 0U;
}

/**
 * @brief Existing dense native-endian Float32 planes of an organized Range.
 *
 * Each supplied plane holds width * height samples in row-major order with no
 * gaps or row padding. The pointers need not be aligned; unaligned samples are
 * copied as bytes. A null pointer leaves the channel to the writable shape
 * specified by addRange(). The planes must remain readable until publish().
 * Interleaved, integer and other converted samples use the writable shape API.
 */
struct GraphicsRangeSource
{
    int width = 0;
    int height = 0;
    const void* z = nullptr;
    const void* x = nullptr;
    const void* y = nullptr;
    const void* intensity = nullptr;
    const void* confidence = nullptr;
};

namespace graphics_frame_detail
{
/** @brief Channels a RangeFrame conversion produces besides the mandatory Z samples. */
struct GraphicsRangeFrameChannels
{
    bool x = false;
    bool y = false;
    bool validMask = false;
    bool intensityValidMask = false;
    bool confidenceValidMask = false;
    bool intensity = false;
    bool confidence = false;
    bool rangeRaw = false;
    bool intensityRaw = false;
    bool confidenceRaw = false;
    /** Three bytes per sample. */
    bool rgb = false;
};

/** @brief Frame shape and the channels the conversion writes. */
struct GraphicsRangeFrameLayout
{
    int width = 0;
    int height = 0;
    GraphicsRangeFrameChannels channels;
};

struct GraphicsRangeWriteLayout
{
    struct Channel { bool present = false; std::size_t offset = 0, bytes = 0, alignment = 1; };
    GraphicsRangeFrameLayout source;
    std::size_t count = 0, totalBytes = 0, alignment = alignof(float);
    Channel z;
    Channel x;
    Channel y;
    Channel validMask;
    Channel intensityValidMask;
    Channel confidenceValidMask;
    Channel intensity;
    Channel confidence;
    Channel rangeRaw;
    Channel intensityRaw;
    Channel confidenceRaw;
    Channel rgb;
};

[[nodiscard]] inline GraphicsResult<GraphicsRangeWriteLayout> planGraphicsRangeWrite(const GraphicsRangeFrameLayout& layout) noexcept
{
    if (layout.width <= 0 || layout.height <= 0) return GraphicsFrameError::InvalidInput;
    const auto width = static_cast<std::size_t>(layout.width);
    const auto height = static_cast<std::size_t>(layout.height);
    if (height > (std::numeric_limits<std::size_t>::max)() / width) return GraphicsFrameError::Capacity;
    GraphicsRangeWriteLayout plan;
    plan.source = layout;
    plan.count = width * height;
    if (plan.count > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return GraphicsFrameError::Capacity;
    auto add = [&](GraphicsRangeWriteLayout::Channel& channel, bool present, std::size_t size, std::size_t alignment, bool first = false) {
        channel.present = present; channel.alignment = alignment;
        if (!first && !appendGraphicsAligned(plan.totalBytes, 9U, 1U)) return false;
        if (present && plan.count > (std::numeric_limits<std::size_t>::max)() / size) return false;
        channel.bytes = present ? plan.count * size : 0U;
        if (!appendGraphicsAligned(plan.totalBytes, channel.bytes, alignment)) return false;
        channel.offset = plan.totalBytes - channel.bytes;
        return true;
    };
    if (!add(plan.z, true, sizeof(float), alignof(float), true)) return GraphicsFrameError::Capacity;
    if (!add(plan.x, layout.channels.x, sizeof(float), alignof(float))) return GraphicsFrameError::Capacity;
    if (!add(plan.y, layout.channels.y, sizeof(float), alignof(float))) return GraphicsFrameError::Capacity;
    if (!add(plan.validMask, layout.channels.validMask, sizeof(std::uint8_t), alignof(std::uint8_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.intensityValidMask, layout.channels.intensityValidMask, sizeof(std::uint8_t), alignof(std::uint8_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.confidenceValidMask, layout.channels.confidenceValidMask, sizeof(std::uint8_t), alignof(std::uint8_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.intensity, layout.channels.intensity, sizeof(float), alignof(float))) return GraphicsFrameError::Capacity;
    if (!add(plan.confidence, layout.channels.confidence, sizeof(float), alignof(float))) return GraphicsFrameError::Capacity;
    if (!add(plan.rangeRaw, layout.channels.rangeRaw, sizeof(std::uint16_t), alignof(std::uint16_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.intensityRaw, layout.channels.intensityRaw, sizeof(std::uint16_t), alignof(std::uint16_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.confidenceRaw, layout.channels.confidenceRaw, sizeof(std::uint16_t), alignof(std::uint16_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.rgb, layout.channels.rgb, 3U, alignof(std::uint8_t))) return GraphicsFrameError::Capacity;
    return plan;
}
} // namespace graphics_frame_detail
