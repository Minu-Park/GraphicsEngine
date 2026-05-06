#pragma once

/**
 * @file BlazeScene3DConverter.h
 * @brief Converts Basler blaze 3D grab containers into GraphicsEngine scene data.
 */

#include "engine/adapters/Scene3DAdapter.h"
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

[[nodiscard]] constexpr BlazeScene3DOptions blazeScene3DOptionsFromRequest(
    const GraphicsScene3DRequest& request,
    const bool flipVertical = false,
    const bool flipHorizontal = false,
    const bool rotatePointCloudAroundX180 = false) noexcept
{
    return BlazeScene3DOptions(flipVertical,
                               flipHorizontal,
                               rotatePointCloudAroundX180,
                               request.content,
                               request.includeRangeAuxiliaryChannels,
                               request.includePointCloudColors);
}

class BlazeScene3DConverter final
    : public Scene3DAdapter<BlazeScene3DConverter, Pylon::CPylonDataContainer>
{
public:
    using Scene3DAdapter<BlazeScene3DConverter, Pylon::CPylonDataContainer>::convert;

    [[nodiscard]] std::optional<GraphicsScene3D> convertScene3D(
        const Pylon::CPylonDataContainer& container,
        std::size_t frameIndex,
        const GraphicsScene3DRequest& request) const;
};

[[nodiscard]] std::optional<GraphicsScene3D> convertScene3D(
    const Pylon::CPylonDataContainer& container,
    std::size_t frameIndex,
    const GraphicsScene3DRequest& request);

[[nodiscard]] std::optional<GraphicsScene3D> convertScene3D(
    const Pylon::CPylonDataContainer& container,
    std::size_t frameIndex = 0,
    const BlazeScene3DOptions& options = {});
