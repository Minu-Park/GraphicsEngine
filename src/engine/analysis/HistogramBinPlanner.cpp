#include "engine/analysis/HistogramBinPlanner.h"

void initializeHistogramSeries(const HistogramBinPlan& plan, AnalysisSeries& series)
{
    series.x.resize(plan.bins);
    series.y.fill(0.0, plan.bins);
    series.binEdges.resize(plan.bins + 1);
    series.binCounts.fill(0U, plan.bins);
    series.hasExactBins = true;
    series.hasDiscreteUnitBins = plan.discreteUnitBins;
    series.hasObservedDomain = plan.observedDomain;
    for (int bin = 0; bin <= plan.bins; ++bin)
    {
        series.binEdges[bin] = plan.edge(bin);
        if (bin < plan.bins)
        {
            series.x[bin] = series.binEdges[bin] + plan.width * 0.5;
        }
    }
}
