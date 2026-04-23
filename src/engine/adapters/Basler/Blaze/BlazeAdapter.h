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
    struct Options
    {
        constexpr Options(const bool flipVertical = false,
                          const bool flipHorizontal = false,
                          const bool rotatePointCloudAroundX180 = false,
                          const GraphicsSceneContent content = GraphicsSceneContent::All) noexcept
            : flipVertical(flipVertical)
            , flipHorizontal(flipHorizontal)
            , rotatePointCloudAroundX180(rotatePointCloudAroundX180)
            , content(content)
        {
        }

        bool flipVertical;
        bool flipHorizontal;
        bool rotatePointCloudAroundX180;
        GraphicsSceneContent content;
    };

    [[nodiscard]] static std::optional<GraphicsScenePayload> toScenePayload(
        const Pylon::CPylonDataContainer& container,
        std::size_t frameIndex = 0,
        const Options& options = {});
};
