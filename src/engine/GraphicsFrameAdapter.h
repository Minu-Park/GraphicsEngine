#pragma once

/**
 * @file GraphicsFrameAdapter.h
 * @brief Thin compile-time adapter contract for source-specific converters.
 */

#include "engine/GraphicsFrame.h"

#include <cstddef>
#include <optional>

template <typename Derived, typename Source>
class GraphicsFrameAdapter
{
public:
    [[nodiscard]] std::optional<GraphicsFrame> convertFrame(
        const Source& source,
        const GraphicsFrameRequest& request) const
    {
        return static_cast<const Derived&>(*this).convertGraphicsFrame(source, request);
    }

protected:
    constexpr GraphicsFrameAdapter() noexcept = default;
    ~GraphicsFrameAdapter() = default;
};
