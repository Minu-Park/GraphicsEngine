#pragma once

/**
 * @file GraphicsField.h
 * @brief How a resource refers to stored samples and what their values mean.
 */

#include "GraphicsNumber.h"

#include <cstdint>
#include <optional>
#include <string>

/** A channel of a source component in the same frame, or none. */
struct GraphicsChannelRef
{
    /** Resource id of the source component. Empty if there is no channel. */
    std::string componentId;
    /** Index in the channels of the component. */
    std::uint32_t channel = 0U;

    /** Whether it names a channel. The frame checks that the channel exists. */
    [[nodiscard]] explicit operator bool() const noexcept { return !componentId.empty(); }
    [[nodiscard]] bool operator==(const GraphicsChannelRef& other) const noexcept
    {
        return channel == other.channel && componentId == other.componentId;
    }
    [[nodiscard]] bool operator!=(const GraphicsChannelRef& other) const noexcept { return !(*this == other); }
};

/**
 * @brief One measured quantity, or none if `samples` names no channel. The calibrated value of a sample is `stored * scale + offset`.
 *
 * The samples stay as the producer stored them. A sample without a finite value, or beyond the received bytes, is
 * always invalid; the producer does not have to say so.
 */
struct GraphicsField
{
    GraphicsChannelRef samples;
    double scale = 1.0;
    double offset = 0.0;
    /** Stored value that marks an invalid sample, compared exactly. */
    std::optional<GraphicsNumber> invalidValue;
    /** Zero marks an invalid sample, and so does a mark that is missing or not finite. For a rule that `invalidValue` cannot express. */
    GraphicsChannelRef validity;

    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(samples); }
};

/** A color for each sample. */
struct GraphicsColorField
{
    GraphicsChannelRef red;
    GraphicsChannelRef green;
    GraphicsChannelRef blue;

    [[nodiscard]] explicit operator bool() const noexcept { return red || green || blue; }
};
