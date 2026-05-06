#pragma once

/**
 * @file Scene3DAdapter.h
 * @brief Thin compile-time adapter contract for source-specific 3D converters.
 */

#include "engine/GraphicsSceneTypes.h"

#include <cstddef>
#include <optional>

template <typename Derived, typename Source>
class Scene3DAdapter
{
public:
    [[nodiscard]] std::optional<GraphicsScene3D> convert(
        const Source& source,
        const std::size_t frameIndex,
        const GraphicsScene3DRequest& request) const
    {
        return static_cast<const Derived&>(*this).convertScene3D(source, frameIndex, request);
    }

protected:
    constexpr Scene3DAdapter() noexcept = default;
    ~Scene3DAdapter() = default;
};
