#include "PlotSeriesSummary.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace PlotSeriesSummary
{
bool hasAuthoritativeHistogramCounts(const AnalysisSeries& series)
{
    return series.hasExactBins
        && !series.binCounts.isEmpty()
        && series.x.size() == series.binCounts.size()
        && series.binEdges.size() == series.binCounts.size() + 1;
}

int valueCount(const AnalysisSeries& series)
{
    return hasAuthoritativeHistogramCounts(series)
        ? std::min(series.x.size(), series.binCounts.size())
        : std::min(series.x.size(), series.y.size());
}

bool hasExactBinEdges(const AnalysisSeries& series)
{
    const int count = valueCount(series);
    return series.hasExactBins && count > 0 && series.binEdges.size() == count + 1;
}

double ordinate(const AnalysisSeries& series, const int index)
{
    if (index < 0 || index >= valueCount(series))
    {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return hasAuthoritativeHistogramCounts(series)
        ? static_cast<double>(series.binCounts[index])
        : series.y[index];
}

std::optional<double> finiteMean(const QVector<double>& values)
{
    long double mean = 0.0L;
    std::uint64_t count = 0;
    for (const double value : values)
    {
        if (!std::isfinite(value))
        {
            continue;
        }

        ++count;
        mean += (static_cast<long double>(value) - mean)
            / static_cast<long double>(count);
    }

    if (count == 0U)
    {
        return std::nullopt;
    }

    return static_cast<double>(mean);
}

RangeSummary summarizeRange(const AnalysisSeries& series, const double minX, const double maxX)
{
    const int count = valueCount(series);
    const bool hasWeights = series.sampleCounts.size() == count;
    const bool hasTotals = series.totalSampleCounts.size() == count;
    RangeSummary summary;
    long double compensation = 0.0L;
    for (int index = 0; index < count; ++index)
    {
        const bool exactHistogram = series.hasExactBins
            && series.binEdges.size() == count + 1;
        const bool outsideRange = exactHistogram
            ? (minX == maxX
                   ? (minX == series.binEdges.back()
                          ? index != count - 1
                          : minX < series.binEdges[index]
                              || minX >= series.binEdges[index + 1])
                   : series.x[index] < minX || series.x[index] >= maxX)
            : (series.x[index] < minX || series.x[index] > maxX);
        if (!std::isfinite(series.x[index]) || outsideRange)
        {
            continue;
        }

        const std::uint64_t weight = hasWeights ? series.sampleCounts[index] : 1U;
        summary.totalSampleCount += hasTotals ? series.totalSampleCounts[index] : weight;
        const double value = ordinate(series, index);
        if (!std::isfinite(value))
        {
            continue;
        }
        if (weight == 0U)
        {
            continue;
        }
        const long double weighted = static_cast<long double>(value)
            * static_cast<long double>(weight);
        const long double adjusted = weighted - compensation;
        const long double next = summary.sum + adjusted;
        compensation = (next - summary.sum) - adjusted;
        summary.sum = next;
        ++summary.pointCount;
        summary.sampleCount += weight;
    }

    return summary;
}
}
