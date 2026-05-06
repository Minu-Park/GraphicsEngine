#pragma once

/**
 * @file BlazeScene3DConverter.h
 * @brief Converts Basler blaze 3D grab containers into GraphicsEngine scene data.
 */

#include "engine/GraphicsSceneTypes.h"

#include <pylon/PylonIncludes.h>

#include <cstddef>
#include <optional>

struct BlazeScene3DOptions
{
    constexpr BlazeScene3DOptions(const bool flipVertical = false,
                                  const bool flipHorizontal = false,
                                  const bool rotatePointCloudAroundX180 = false,
                                  const GraphicsScene3DContent content = GraphicsScene3DContent::All,
                                  const bool includeRangeAuxiliaryChannels = true,
                                  const bool includePointCloudColors = true) noexcept
        : flipVertical(flipVertical)
        , flipHorizontal(flipHorizontal)
        , rotatePointCloudAroundX180(rotatePointCloudAroundX180)
        , content(content)
        , includeRangeAuxiliaryChannels(includeRangeAuxiliaryChannels)
        , includePointCloudColors(includePointCloudColors)
    {
    }

    bool flipVertical;
    bool flipHorizontal;
    bool rotatePointCloudAroundX180;
    GraphicsScene3DContent content;
    bool includeRangeAuxiliaryChannels;
    bool includePointCloudColors;
};

[[nodiscard]] std::optional<GraphicsScene3D> convertScene3D(
    const Pylon::CPylonDataContainer& container,
    std::size_t frameIndex = 0,
    const BlazeScene3DOptions& options = {});
