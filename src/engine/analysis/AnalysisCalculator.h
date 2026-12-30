#pragma once

#include "data/GraphicsImageReader.h"

#include "GraphicsEngineExport.h"

/**
 * @file AnalysisCalculator.h
 * @brief Builds analysis plot/statistics data from source images or original RangeFrame values.
 *
 * Keeps Histogram, LineProfile, ProjectionProfile, and Measure calculation
 * out of widgets. Range2D profiling samples the original RangeFrame channel,
 * not the display Grayscale16 image, and carries calibrated X/Y and value-unit
 * metadata through the analysis result.
 */

#include "data/GraphicsResourceHandle.h"
#include "graphics/data/GraphicsLengthDisplayUnit.h"
#include "engine/analysis/AnalysisTypes.h"
#include <GraphicsEngine/GraphicsFrame.h>

#include <QImage>

struct MeasurementSnapshot;

class GRAPHICSENGINE_EXPORT AnalysisCalculator final
{
public:
    /**
     * @brief Returns the reason an analysis mode/ROI-shape combination is unsupported.
     * @param request Analysis request to validate.
     * @return Empty text when supported, otherwise a stable user-facing reason.
     */
    [[nodiscard]] static QString unsupportedReason(const AnalysisRequest& request);

    /**
     * @brief Builds image analysis data for the requested mode and region.
     * @param image Source image to sample.
     * @param request Analysis mode, region, color view, and histogram bin request.
     * @return Plot or statistics data carrying the requested region identity.
     */
    [[nodiscard]] static AnalysisDataset fromImage(const QImage& image, const AnalysisRequest& request);

    /**
     * @brief Builds analysis data directly from a native image payload.
     * @param image Original producer payload, including its pixel layout metadata.
     * @param request Analysis mode, region, color view, and histogram bin request.
     * @return Plot or statistics data calculated from decoded native samples.
     * @note Display conversion is not used, so packed and wider source values
     *       remain available to metrology.
     */
    [[nodiscard]] static AnalysisDataset fromGraphicsImage(
        const GraphicsImageReader& image,
        const AnalysisRequest& request);

    /** Data-only analysis of an exact native image snapshot and its explicit coverage, if present. */
    [[nodiscard]] static AnalysisDataset fromSnapshotImage(
        const MeasurementSnapshot& snapshot, const AnalysisRequest& request);

    /**
     * @brief Builds calibrated RangeFrame analysis data for the requested mode and region.
     * @param frame Original range frame to sample.
     * @param channel RangeFrame channel to analyze.
     * @param request Analysis mode, region, color view, and histogram bin request.
     * @param displayUnit Unit used for displayed physical values.
     * @return Plot or statistics data carrying the requested region identity.
     */
    [[nodiscard]] static AnalysisDataset fromRangeFrame(const GraphicsRangeHandle& frame,
                                                     const RangeFrameChannel& channel,
                                                     const AnalysisRequest& request,
                                                     GraphicsLengthDisplayUnit displayUnit =
                                                         GraphicsLengthDisplayUnit::Automatic);
};
