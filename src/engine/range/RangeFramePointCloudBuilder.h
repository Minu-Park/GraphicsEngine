#pragma once

/**
 * @file RangeFramePointCloudBuilder.h
 * @brief Builds display point cloud payloads from neutral RangeFrame data.
 */

#include "graphics/data/GraphicsData.h"

class RangeFramePointCloudBuilder final
{
public:
    [[nodiscard]] static bool canBuild(const RangeFrame& frame) noexcept;
    [[nodiscard]] static PointCloudData build(const RangeFrame& frame, bool includeColors = true);
};
