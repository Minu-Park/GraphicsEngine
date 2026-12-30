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
        const long double delta = static_cast<long double>(value) - mean;
        const auto divisor = static_cast<long double>(count);
        if (std::isfinite(delta)) {
            mean += delta / divisor;
        } else {
            // Only opposite signs can overflow a difference of finite values.
            // Weight each term before adding, rather than forming that difference.
            mean = mean * (static_cast<long double>(count - 1) / divisor)
                + static_cast<long double>(value) / divisor;
        }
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
    long double sum = 0.0L;
    bool scaled = false;
    constexpr int exponent = std::numeric_limits<std::uint64_t>::digits + 2;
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
        const auto term = [&]() {
            const long double ordinate = value;
            return (scaled ? std::scalbn(ordinate, -exponent) : ordinate)
                * static_cast<long double>(weight);
        };
        long double adjusted = term() - compensation;
        long double next = sum + adjusted;
        long double nextCompensation = (next - sum) - adjusted;
        if (!scaled && (!std::isfinite(next) || !std::isfinite(nextCompensation))) {
            // Retain the compensated reduction in a domain wide enough for
            // any finite double ordinate and the full uint64 sample count.
            scaled = true;
            sum = std::scalbn(sum, -exponent);
            compensation = std::scalbn(compensation, -exponent);
            adjusted = term() - compensation;
            next = sum + adjusted;
            nextCompensation = (next - sum) - adjusted;
        }
        compensation = nextCompensation;
        sum = next;
        ++summary.pointCount;
        summary.sampleCount += weight;
    }

    constexpr auto limit = static_cast<long double>(std::numeric_limits<double>::max());
    if (summary.sampleCount != 0U) {
        const auto average = sum / static_cast<long double>(summary.sampleCount);
        const auto restoredMean = scaled ? std::scalbn(average, exponent) : average;
        const auto boundedMean = std::clamp(restoredMean, -limit, limit);
        if (std::isfinite(boundedMean)) summary.weightedMean = static_cast<double>(boundedMean);
    }
    const auto restoredSum = scaled ? std::scalbn(sum, exponent) : sum;
    summary.sum = std::abs(restoredSum) <= limit
        ? restoredSum : std::numeric_limits<long double>::quiet_NaN();
    return summary;
}
}
