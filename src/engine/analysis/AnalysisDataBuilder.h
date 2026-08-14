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
    /**
     * @brief Builds image analysis data for the requested mode and region.
     * @param image Source image to sample.
     * @param request Analysis mode, region, color view, and histogram bin request.
     * @return Plot or statistics data carrying the requested region identity.
     */
    [[nodiscard]] static AnalysisData fromImage(const QImage& image, const AnalysisRequest& request);

    /**
     * @brief Builds calibrated RangeFrame analysis data for the requested mode and region.
     * @param frame Original range frame to sample.
     * @param channel RangeFrame channel to analyze.
     * @param request Analysis mode, region, color view, and histogram bin request.
     * @param displayUnit Unit used for displayed physical values.
     * @return Plot or statistics data carrying the requested region identity.
     */
    [[nodiscard]] static AnalysisData fromRangeFrame(const RangeFrame& frame,
                                                     RangeFrameChannel channel,
                                                     const AnalysisRequest& request,
                                                     GraphicsLengthDisplayUnit displayUnit =
                                                         GraphicsLengthDisplayUnit::Automatic);
};
