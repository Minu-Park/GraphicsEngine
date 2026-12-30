#pragma once

#include "data/GraphicsCpuProcessing.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

#include <numeric>

namespace GraphicsCpu::detail {

struct HistogramReduction
{
    SampleStatistics statistics;
    HistogramBinPlan plan;
};

// visit emits one value per observation in the same order on each traversal.
// Non-finite observations count toward total, not the statistics or bins.
// prepare returns the caller's zeroed sample counts, one per bin, or nullptr
// on allocation refusal. No samples or intermediate bin counts are owned here.
template <typename Visit, typename Prepare>
[[nodiscard]] GraphicsResult<HistogramReduction> reduceHistogram(
    HistogramBinPlanInput request, const Visit& visit, const Prepare& prepare)
{
    StatisticsAccumulator samples;
    const bool observe = request.domain != HistogramDomainRule::Declared;
    if (observe) {
        visit([&samples](double value) { samples.add(value); });
        if (samples.count == 0)
            return HistogramReduction{{samples.total}, {}};
        request.observedMinimum = samples.minimum;
        request.observedMaximum = samples.maximum;
    }

    const auto plan = planHistogramBins(request);
    if (!plan.valid) return GraphicsFrameError::InvalidInput;
    auto* const counts = prepare(plan);
    if (!counts) return GraphicsFrameError::Allocation;

    // Declared bounds need only one traversal. Observed bounds use the same
    // visitor twice without buffering samples or counting them twice.
    visit([&](double value) {
        if (!observe) samples.add(value);
        const int bin = plan.binIndex(value);
        if (bin >= 0) ++counts[bin];
    });
    if (samples.count == 0)
        return HistogramReduction{{samples.total}, {}};
    // Never publish a successful histogram with unaccounted finite samples.
    if (std::accumulate(counts, counts + plan.bins, std::uint64_t{0}) != samples.count)
        return GraphicsFrameError::InvalidInput;
    return HistogramReduction{{samples.total, samples.count, samples.minimum, samples.maximum,
        static_cast<double>(samples.mean), samples.standardDeviation()}, plan};
}

} // namespace GraphicsCpu::detail
