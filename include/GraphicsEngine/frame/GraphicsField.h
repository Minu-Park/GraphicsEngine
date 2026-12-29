#pragma once

/**
 * @file GraphicsField.h
 * @brief How a resource refers to stored samples and what their values mean.
 */

#include <cstdint>
#include <optional>
#include <string>

/** A channel of a source component in the same frame. */
struct GraphicsChannelRef
{
    /** Resource id of the source component. */
    std::string componentId;
    /** Index in the channels of the component. */
    std::uint32_t channel = 0U;

    [[nodiscard]] bool operator==(const GraphicsChannelRef& other) const noexcept
    {
        return channel == other.channel && componentId == other.componentId;
    }
    [[nodiscard]] bool operator!=(const GraphicsChannelRef& other) const noexcept { return !(*this == other); }
};

/**
 * @brief One measured quantity. The calibrated value of a sample is `stored * scale + offset`.
 *
 * The samples stay as the producer stored them. A sample without a finite value, or beyond the received bytes, is
 * always invalid; the producer does not have to say so.
 */
struct GraphicsField
{
    GraphicsChannelRef samples;
    double scale = 1.0;
    double offset = 0.0;
    /** Stored value that marks an invalid sample. */
    std::optional<double> invalidValue;
    /** Zero marks an invalid sample. For a rule that `invalidValue` cannot express. */
    std::optional<GraphicsChannelRef> validity;
};
