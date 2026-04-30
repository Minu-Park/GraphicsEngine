#pragma once

/**
 * @file AnalysisDataBuilder.h
 * @brief Builds analysis plot/statistics data from source images or original RangeFrame values.
 *
 * Keeps Histogram, LineProfile, ProjectionProfile, and Statistics calculation
 * out of widgets. Range2D LineProfile samples the original RangeFrame channel,
 * not the display Grayscale16 image.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QImage>

class AnalysisDataBuilder final
{
public:
    [[nodiscard]] static AnalysisData fromImage(const QImage& image, const AnalysisRequest& request);
    [[nodiscard]] static AnalysisData fromRangeFrame(const RangeFrame& frame,
                                                     RangeFrameChannel channel,
                                                     const AnalysisRequest& request);
};
