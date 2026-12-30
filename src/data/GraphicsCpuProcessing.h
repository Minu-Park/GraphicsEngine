#pragma once

#include "data/GraphicsImageReader.h"

#include "GraphicsEngineCpuExport.h"
#include "data/GraphicsRangeReader.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/analysis/HistogramBinPlan.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace GraphicsCpu {

// Pixel coordinates are relative to the original immutable payload. Raw is
// the stored mono/CFA code; Luma is encoded Y for YCbCr422 or BT.601 on the
// native RGB component scale (without display scaling). Alpha is available
// only on alpha-bearing formats. A BiColor pixel has Green and RedOrBlue. Invalid layout, coordinate or channel
// returns nullopt; an in-bounds raw float can legitimately be NaN or infinite.
enum class AnalysisPixelChannel { Raw, Red, Green, Blue, Alpha, Luma, ChromaBlue, ChromaRed, RedOrBlue };

[[nodiscard]] GRAPHICSENGINECPU_EXPORT std::optional<double> sampleAnalysisPixel(
    const GraphicsImageReader& image, int x, int y, AnalysisPixelChannel channel) noexcept;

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
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<ImageAnalysis> analyze(
    const GraphicsImageReader& image, HistogramBinMode mode = HistogramBinMode::Automatic,
    int bins = 256, double binWidth = 0.0);

// A clockwise, source-pixel rectangle sampled at integer pixel centers.
// Nonpositive or nonfinite dimensions fall back to the source extent. If
// the center is nonfinite or either dimension is not strictly positive, use the
// source center. A nonfinite angle is treated as zero.
struct RectangleRoi
{
    double centerX = 0, centerY = 0;
    double width = 0, height = 0;
    double angleDegrees = 0;
};

struct SampleStatistics
{
    std::uint64_t total = 0, count = 0;
    double minimum = 0, maximum = 0, mean = 0, stddev = 0;
};

// Measure one image of single numbers. Selected pixels contribute to total; only
// finite values contribute to count and population statistics.
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<SampleStatistics> measureRectangle(
    const GraphicsImageReader& image, const RectangleRoi& roi) noexcept;

// Range is calibrated in the requested unit; the two auxiliary fields
// count native values with their own independent validity masks. A missing
// or invalid sample contributes to total but not count. An out-of-frame
// ROI produces zero observations; invalid frames/field options are refused.
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<SampleStatistics> measureRectangle(
    const GraphicsRangeReader& range, const RangeFrameChannel& field, GraphicsLengthUnit outputUnit,
    const RectangleRoi& roi) noexcept;

struct PixelLine { int x1 = 0, y1 = 0, x2 = 0, y2 = 0; };
struct ImageRect { int x = 0, y = 0, width = 0, height = 0; };
struct ImagePlacement { ImageRect source; int x = 0, y = 0; };

// Both source rectangles and destinations must be nonempty and in bounds. Matching
// unpacked scalar formats and bit interpretation are required. Uncovered pixels are
// zero, the second image wins overlap, and no conversion, resizing or clipping occurs.
// The returned tightly packed image owns one newly published allocation in context.
[[nodiscard]] GRAPHICSENGINECPU_EXPORT GraphicsResult<GraphicsImageHandle> compose(
    GraphicsFrameContext& context, int width, int height,
    const GraphicsImageReader& first, ImagePlacement firstPlacement,
    const GraphicsImageReader& second, ImagePlacement secondPlacement);

} // namespace GraphicsCpu
