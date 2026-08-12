#pragma once

/**
 * @file AnalysisDataBuilder.h
 * @brief Builds analysis plot/statistics data from source images or original RangeFrame values.
 *
 * Keeps Histogram, LineProfile, ProjectionProfile, and Statistics calculation
 * out of widgets. Range2D profiling samples the original RangeFrame channel,
 * not the display Grayscale16 image, and carries calibrated X/Y and value-unit
 * metadata through the analysis result.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QImage>

class AnalysisDataBuilder final
{
public:
    [[nodiscard]] static AnalysisData fromImage(const QImage& image, const AnalysisRequest& request);
    [[nodiscard]] static AnalysisData fromRangeFrame(const RangeFrame& frame,
                                                     RangeFrameChannel channel,
                                                     const AnalysisRequest& request,
                                                     GraphicsLengthDisplayUnit displayUnit =
                                                         GraphicsLengthDisplayUnit::Automatic);
};
