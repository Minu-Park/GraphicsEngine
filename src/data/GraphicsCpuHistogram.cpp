#include "GraphicsCpuHistogram.h"

#include "data/detail/GraphicsNativeScalarSampling.h"
#include "data/detail/GraphicsRangeSampling.h"
#include "data/detail/GraphicsRectangleSampling.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

#include <cmath>
#include <limits>
#include <new>
#include <utility>

namespace GraphicsCpu {
namespace {

template <typename Visit>
GraphicsResult<HistogramAnalysis> accumulateHistogram(HistogramBinPlanInput request, const Visit& visit)
{
    detail::StatisticsAccumulator accumulator;
    const bool observe = request.domain != HistogramDomainRule::Declared;
    HistogramAnalysis result;
    if (observe) {
        visit([&](double value) { accumulator.add(value); });
        if (accumulator.count == 0) {
            result.statistics.total = accumulator.total;
            return result;
        }
        request.observedMinimum = accumulator.minimum;
        request.observedMaximum = accumulator.maximum;
    }

    result.plan = planHistogramBins(request);
    if (!result.plan.valid) return GraphicsFrameError::InvalidInput;
    try {
        result.binCounts.resize(static_cast<std::size_t>(result.plan.bins));
    } catch (const std::bad_alloc&) {
        return GraphicsFrameError::Allocation;
    }
    // A declared lattice needs no preliminary pass. Once the bounds have
    // been observed, count bins in a second traversal without caching pixels.
    visit([&](double value) {
        if (!observe) accumulator.add(value);
        const int bin = result.plan.binIndex(value);
        if (bin >= 0) ++result.binCounts[static_cast<std::size_t>(bin)];
    });
    if (accumulator.count == 0) {
        HistogramAnalysis empty;
        empty.statistics.total = accumulator.total;
        return empty;
    }
    result.statistics = {accumulator.total, accumulator.count, accumulator.minimum, accumulator.maximum,
        static_cast<double>(accumulator.mean), accumulator.standardDeviation()};
    return result;
}

} // namespace

GraphicsResult<HistogramAnalysis> histogramRectangle(const GraphicsImage& image, const RectangleRoi& roi,
                                                       HistogramBinPlanInput request)
{
    if (!graphicsImageHasScalar(image.pixelFormat) || !image.isValid()
        || request.rules != HistogramBinRules::ImageChannel
        || (request.domain != HistogramDomainRule::Declared
            && request.domain != HistogramDomainRule::DeclaredUnlessObservedOutside
            && request.domain != HistogramDomainRule::ObservedCodes)
        || !std::isfinite(request.declaredMinimum) || !std::isfinite(request.declaredMaximum)
        || request.declaredMaximum < request.declaredMinimum
        || request.denseExactBinCount < 0 || request.denseExactBinCount > 65536)
        return GraphicsFrameError::InvalidInput;

    return accumulateHistogram(request, [&](auto&& add) {
        detail::visitRectangleSamples(roi, image.width, image.height, [&](int x, int y, int, int) {
            add(detail::nativeScalarValueAt(image, x, y));
        });
    });
}

GraphicsResult<HistogramAnalysis> histogramRectangle(const RangeFrame& frame, RangeFrameChannel field,
    GraphicsLengthUnit outputUnit, const RectangleRoi& roi, HistogramBinMode mode, int bins, double binWidth)
{
    if (!frame.isValid() || (field != RangeFrameChannel::Range
        && field != RangeFrameChannel::Intensity && field != RangeFrameChannel::Confidence))
        return GraphicsFrameError::InvalidInput;
    HistogramBinPlanInput request;
    request.rules = HistogramBinRules::RangeField;
    request.domain = HistogramDomainRule::ObservedValues;
    request.mode = mode;
    request.requestedBins = bins;
    request.requestedWidth = binWidth;
    return accumulateHistogram(request, [&](auto&& add) {
        detail::visitRectangleSamples(roi, frame.width, frame.height, [&](int x, int y, int, int) {
            add(detail::rangeValueAt(frame, field, x, y, outputUnit).value_or(
                std::numeric_limits<double>::quiet_NaN()));
        });
    });
}

GraphicsResult<ImageAnalysis> analyze(const GraphicsImage& image, HistogramBinMode mode, int bins, double binWidth)
{
    if (!graphicsImageHasScalar(image.pixelFormat) || !image.isValid())
        return GraphicsFrameError::InvalidInput;

    // The established full-frame API declares the storage lattice, unlike
    // the live ROI path whose caller supplies the selected field's lattice.
    const int bits = graphicsImagePixelFormatInfo(image.pixelFormat).componentBits;
    const bool dense = bits <= 16;
    const bool floating = image.pixelFormat == GraphicsImagePixelFormat::Mono32Float;
    HistogramBinPlanInput request;
    request.mode = mode;
    request.requestedBins = bins;
    request.requestedWidth = binWidth;
    request.integralCodes = !floating;
    request.domain = dense ? HistogramDomainRule::Declared
        : floating ? HistogramDomainRule::DeclaredUnlessObservedOutside : HistogramDomainRule::ObservedCodes;
    request.denseExactBinCount = dense ? 1 << bits : 0;
    request.declaredMaximum = dense ? request.denseExactBinCount - 1.0 : 1.0;

    auto collected = accumulateHistogram(request, [&](auto&& add) {
        for (int y = 0; y < image.height; ++y)
            for (int x = 0; x < image.width; ++x)
                add(graphicsImageScalarAt(image, x, y));
    });
    if (!collected) return collected.error();
    auto histogram = std::move(collected).value();
    const auto& stats = histogram.statistics;
    return ImageAnalysis{stats.total, stats.count, stats.minimum, stats.maximum, stats.mean, stats.stddev,
        histogram.plan, std::move(histogram.binCounts)};
}

} // namespace GraphicsCpu
