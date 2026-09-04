#pragma once

/**
 * @file GraphicsFrameAdapter.h
 * @brief Thin compile-time adapter contract for source-specific converters.
 */

#include "engine/GraphicsFrame.h"

#include <cstddef>
#include <functional>
#include <optional>

/** Neutral synchronous callback used by device-owned adapter streams. */
using GraphicsFrameCallback = std::function<void(GraphicsFrame&&, unsigned int sourceIndex)>;

template <typename Derived, typename Source>
class GraphicsFrameAdapter
{
public:
    [[nodiscard]] std::optional<GraphicsFrame> convertFrame(
        const Source& source,
        const GraphicsFrameRequest& request) const
    {
        auto result = static_cast<const Derived&>(*this).convertGraphicsFrame(source, request);
        if (!result.has_value() || !result->isValid())
        {
            return std::nullopt;
        }
        return result;
    }

protected:
    constexpr GraphicsFrameAdapter() noexcept = default;
    ~GraphicsFrameAdapter() = default;
};
