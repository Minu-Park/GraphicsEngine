#pragma once

/**
 * @file BlazeAdapter.h
 * @brief Converts Basler blaze 3D grab containers into GraphicsEngine scene data.
 */

#include "engine/GraphicsSceneTypes.h"

#include <pylon/PylonIncludes.h>

#include <optional>

class BlazeAdapter final
{
public:
    [[nodiscard]] static std::optional<GraphicsScenePayload> toScenePayload(
        const Pylon::CPylonDataContainer& container,
        std::size_t frameIndex = 0);
};
