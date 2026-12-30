#pragma once

#include "data/GraphicsImageReader.h"

#include "GraphicsCpuProcessing.h"

namespace GraphicsCpu {

struct HistogramAnalysis
{
    SampleStatistics statistics;
    HistogramBinPlan plan;
    std::vector<std::uint64_t> binCounts;
};

// The caller supplies the selected channel's declared domain, integral/exact
// policy and requested bin layout. Observed bounds are derived only from
// points in the rectangle. An empty or fully invalid selection has no plan
// or bins, but retains its offered observation count. Scalar images are
// borrowed for the call; there is no sample-sized copy or scratch buffer.
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<HistogramAnalysis> histogramRectangle(
    const GraphicsImageReader& image, const RectangleRoi& roi, HistogramBinPlanInput request);

// A Range field uses its own validity mask. Width is already in the
// sampled values' unit (outputUnit for depth, native for auxiliary fields).
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<HistogramAnalysis> histogramRectangle(
    const GraphicsRangeReader& range, const RangeFrameChannel& field, GraphicsLengthUnit outputUnit, const RectangleRoi& roi,
    HistogramBinMode mode = HistogramBinMode::Automatic, int bins = 256, double binWidth = 0.0);

} // namespace GraphicsCpu
