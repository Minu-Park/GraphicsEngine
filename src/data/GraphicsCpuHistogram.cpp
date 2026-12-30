#include "GraphicsCpuHistogram.h"

#include "data/detail/GraphicsHistogramReduction.h"
#include "engine/GraphicsImageScalar.h"
#include "data/detail/GraphicsRectangleSampling.h"

#include <cmath>
#include <limits>
#include <new>
#include <utility>

namespace GraphicsCpu {
namespace {

template <typename Visit>
GraphicsResult<HistogramAnalysis> accumulateHistogram(HistogramBinPlanInput request, const Visit& visit)
{
    HistogramAnalysis result;
    const auto reduced = detail::reduceHistogram(request, visit, [&](const HistogramBinPlan& plan) {
        try {
            result.binCounts.resize(static_cast<std::size_t>(plan.bins));
        } catch (const std::bad_alloc&) {
            return static_cast<std::uint64_t*>(nullptr);
        }
        return result.binCounts.data();
    });
    if (!reduced) return reduced.error();
    result.statistics = reduced.value().statistics;
    result.plan = reduced.value().plan;
    if (!result.plan.valid) return HistogramAnalysis{result.statistics, {}, {}};
    return result;
}


template<class Values>
GraphicsResult<HistogramAnalysis> imageHistogram(const GraphicsImageReader& image, const Values& values,
    HistogramBinPlanInput request, const RectangleRoi* roi)
{
    return accumulateHistogram(request, [&](auto&& add) {
        if (roi) {
            detail::visitRectangleSamples(*roi, image.width, image.height,
                [&](int x, int y, int, int) { add(values(x, y)); });
        } else {
            for (int y = 0; y < image.height; ++y)
                for (int x = 0; x < image.width; ++x)
                    add(values(x, y));
        }
    });
}

GraphicsResult<HistogramAnalysis> scalarHistogram(const GraphicsImageReader& image,
    HistogramBinPlanInput request, const RectangleRoi* roi)
{
    GraphicsResult<HistogramAnalysis> result = GraphicsFrameError::InvalidInput;
    image.visitScalar([&](const auto& values) { result = imageHistogram(image, values, request, roi); });
    return result;
}

} // namespace

GraphicsResult<HistogramAnalysis> histogramRectangle(const GraphicsImageReader& image, const RectangleRoi& roi,
                                                       HistogramBinPlanInput request)
{
    if (!graphicsImageHasScalar(image.info) || !image.isValid()
        || request.rules != HistogramBinRules::ImageChannel
        || (request.domain != HistogramDomainRule::Declared
            && request.domain != HistogramDomainRule::DeclaredUnlessObservedOutside
            && request.domain != HistogramDomainRule::ObservedCodes)
        || !std::isfinite(request.declaredMinimum) || !std::isfinite(request.declaredMaximum)
        || request.declaredMaximum < request.declaredMinimum
        || request.denseExactBinCount < 0 || request.denseExactBinCount > 65536)
        return GraphicsFrameError::InvalidInput;

    return scalarHistogram(image, request, &roi);
}

GraphicsResult<HistogramAnalysis> histogramRectangle(const GraphicsRangeReader& range, RangeFrameChannel field,
    GraphicsLengthUnit outputUnit, const RectangleRoi& roi, HistogramBinMode mode, int bins, double binWidth)
{
    if (!range || (field != RangeFrameChannel::Range
        && field != RangeFrameChannel::Intensity && field != RangeFrameChannel::Confidence))
        return GraphicsFrameError::InvalidInput;
    HistogramBinPlanInput request;
    request.rules = HistogramBinRules::RangeField;
    request.domain = HistogramDomainRule::ObservedValues;
    request.mode = mode;
    request.requestedBins = bins;
    request.requestedWidth = binWidth;
    GraphicsResult<HistogramAnalysis> result = GraphicsFrameError::InvalidInput;
    range.visit(field, outputUnit, [&](const auto& values) {
        result = accumulateHistogram(request, [&](auto&& add) {
            detail::visitRectangleSamples(roi, range.width(), range.height(),
                                          [&](int x, int y, int, int) { add(values(x, y)); });
        });
    });
    return result;
}

GraphicsResult<ImageAnalysis> analyze(const GraphicsImageReader& image, HistogramBinMode mode, int bins, double binWidth)
{
    if (!graphicsImageHasScalar(image.info) || !image.isValid())
        return GraphicsFrameError::InvalidInput;

    // The established full-frame API declares the storage lattice, unlike
    // the live ROI path whose caller supplies the selected field's lattice.
    const int bits = image.info.componentBits;
    const bool dense = bits <= 16 && image.info.type == GraphicsSampleType::Unsigned;
    const bool floating = image.info.type == GraphicsSampleType::Float;
    HistogramBinPlanInput request;
    request.mode = mode;
    request.requestedBins = bins;
    request.requestedWidth = binWidth;
    request.integralCodes = !floating;
    request.domain = dense ? HistogramDomainRule::Declared
        : floating ? HistogramDomainRule::DeclaredUnlessObservedOutside : HistogramDomainRule::ObservedCodes;
    request.denseExactBinCount = dense ? 1 << bits : 0;
    request.declaredMaximum = dense ? request.denseExactBinCount - 1.0 : 1.0;

    auto collected = scalarHistogram(image, request, nullptr);
    if (!collected) return collected.error();
    auto histogram = std::move(collected).value();
    const auto& stats = histogram.statistics;
    return ImageAnalysis{stats.total, stats.count, stats.minimum, stats.maximum, stats.mean, stats.stddev,
        histogram.plan, std::move(histogram.binCounts)};
}

} // namespace GraphicsCpu
