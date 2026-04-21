#pragma once

/**
 * @file GraphDataBuilder.h
 * @brief Builds graph and statistics data from source images or original RangeFrame values.
 *
 * Keeps Histogram, LineProfile, ProjectionProfile, and StatisticsBar calculation
 * out of widgets. Range2D LineProfile samples the original RangeFrame channel,
 * not the display Grayscale16 image.
 */

#include "engine/graph/GraphTypes.h"

#include <QImage>

class GraphDataBuilder final
{
public:
    [[nodiscard]] static GraphData fromImage(const QImage& image, const GraphRequest& request);
    [[nodiscard]] static GraphData fromRangeFrame(const RangeFrame& frame,
                                                  RangeFrameChannel channel,
                                                  const GraphRequest& request);
};
