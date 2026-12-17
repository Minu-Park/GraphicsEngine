#pragma once

#include "GraphicsEngineBackendExport.h"
#include "engine/GraphicsFrameContext.h"
#include "engine/GraphicsImage.h"
#include "engine/analysis/HistogramBinPlan.h"

#include <cstdint>
#include <vector>

namespace GraphicsCpu {

struct ImageAnalysis
{
    std::uint64_t total = 0;
    std::uint64_t count = 0;
    double minimum = 0, maximum = 0, mean = 0, stddev = 0;
    HistogramBinPlan histogram;
    std::vector<std::uint64_t> binCounts;
};

// Analyze stored scalar values, not display colors or row padding. Infinity and NaN
// count as observations but not finite measurements. An all-invalid image has no bins.
[[nodiscard]] GRAPHICSENGINEBACKEND_EXPORT GraphicsResult<ImageAnalysis> analyze(
    const GraphicsImage& image, HistogramBinMode mode = HistogramBinMode::Automatic,
    int bins = 256, double binWidth = 0.0);

struct ImageRect { int x = 0, y = 0, width = 0, height = 0; };
struct ImagePlacement { ImageRect source; int x = 0, y = 0; };

// Both source rectangles and destinations must be nonempty and in bounds. Matching
// unpacked scalar formats and bit interpretation are required. Uncovered pixels are
// zero, the second image wins overlap, and no conversion, resizing or clipping occurs.
// The returned tightly packed image owns one newly published allocation in context.
[[nodiscard]] GRAPHICSENGINEBACKEND_EXPORT GraphicsResult<GraphicsImage> compose(
    GraphicsFrameContext& context, int width, int height,
    const GraphicsImage& first, ImagePlacement firstPlacement,
    const GraphicsImage& second, ImagePlacement secondPlacement);

} // namespace GraphicsCpu
