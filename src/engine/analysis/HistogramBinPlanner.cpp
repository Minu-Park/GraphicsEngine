#include "engine/analysis/HistogramBinPlanner.h"

#include <QtNumeric>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
constexpr int kMaximumHistogramBins = 65536;
constexpr double kMaximumHistogramBinsReal = 65536.0;

/** @brief Aligns down to a width boundary only when that boundary is representable. */
double alignedMinimum(const double minimum, const double width) noexcept
{
    const double quotient = minimum / width;
    if (!std::isfinite(quotient))
    {
        // An overflowing quotient will reach the bin ceiling and use a wider
        // effective width. Keep the finite source boundary until then.
        return minimum;
    }
    const double aligned = std::floor(quotient) * width;
    return std::isfinite(aligned) && aligned <= minimum ? aligned : minimum;
}
}

int HistogramBinPlan::binIndex(const double value) const noexcept
{
    // Clamp in floating point: converting an out-of-range quotient to int is
    // undefined behavior.
    if (rules == HistogramBinRules::ImageChannel)
    {
        if (!std::isfinite(value))
        {
            return -1;
        }
        return static_cast<int>(std::clamp(
            (value - minimum) / width, 0.0, static_cast<double>(bins - 1)));
    }

    const double normalized = (value - minimum) / width;
    if (!std::isfinite(normalized))
    {
        return -1;
    }
    return static_cast<int>(std::clamp(normalized, 0.0, static_cast<double>(bins - 1)));
}

bool centeredConstantWindow(const double value, double& minimum, double& maximum) noexcept
{
    const double halfSpan = std::max(0.5, std::abs(value) * 0.5);
    minimum = value - halfSpan;
    maximum = value + halfSpan;
    if (!std::isfinite(minimum) || !std::isfinite(maximum) || !(maximum > minimum))
    {
        if (value > 0.0)
        {
            minimum = value * 0.5;
            maximum = value;
        }
        else
        {
            minimum = value;
            maximum = value * 0.5;
        }
    }
    const double span = maximum - minimum;
    return std::isfinite(span) && span > 0.0;
}

HistogramBinPlan planHistogramBins(const HistogramBinPlanInput& input) noexcept
{
    const bool image = input.rules == HistogramBinRules::ImageChannel;
    HistogramBinPlan plan;
    plan.rules = input.rules;

    // Domain.
    double minimum = input.declaredMinimum;
    double maximum = input.declaredMaximum;
    int observedExactBinCount = 0;
    bool observedDomain = false;
    switch (input.domain)
    {
    case HistogramDomainRule::Declared:
        break;
    case HistogramDomainRule::DeclaredUnlessObservedOutside:
        // D6: keep the declared [0, 1] bins only when every finite sample
        // lies inside it; otherwise bin the observed finite range.
        if (input.observedMinimum < minimum || input.observedMaximum > maximum)
        {
            minimum = input.observedMinimum;
            maximum = input.observedMaximum;
            if (!(maximum > minimum) && !centeredConstantWindow(minimum, minimum, maximum))
            {
                return plan;
            }
            observedDomain = true;
        }
        break;
    case HistogramDomainRule::ObservedCodes:
    {
        // A wide integer domain cannot always be materialized one code per
        // bin; the output is still an exact count of source samples.
        observedDomain = true;
        const double observedSpan = input.observedMaximum - input.observedMinimum + 1.0;
        const bool integralBounds = std::isfinite(observedSpan)
            && observedSpan >= 1.0
            && std::floor(input.observedMinimum) == input.observedMinimum
            && std::floor(input.observedMaximum) == input.observedMaximum;
        if (integralBounds && observedSpan <= kMaximumHistogramBinsReal)
        {
            observedExactBinCount = static_cast<int>(observedSpan);
        }
        minimum = input.observedMinimum;
        maximum = input.observedMaximum;
        break;
    }
    case HistogramDomainRule::ObservedValues:
        // Continuous fields have no declared domain.
        observedDomain = true;
        minimum = input.observedMinimum;
        maximum = input.observedMaximum;
        break;
    }

    if (!std::isfinite(minimum) || !std::isfinite(maximum) || maximum < minimum)
    {
        return plan;
    }

    // Mode.
    const int exactBinCount = input.denseExactBinCount > 0
        ? input.denseExactBinCount
        : observedExactBinCount;
    const bool useDiscreteBins = (input.mode == HistogramBinMode::Exact
                                  || input.mode == HistogramBinMode::Automatic)
        && exactBinCount > 0;
    const bool widthRequested = input.mode == HistogramBinMode::Width
        && std::isfinite(input.requestedWidth)
        && input.requestedWidth > 0.0;
    int bins = std::clamp(input.requestedBins, image ? 1 : 2, kMaximumHistogramBins);
    double width = 0.0;
    bool discreteBins = false;
    // Integral codes occupy [code, code + 1); a continuous field ends at its maximum.
    const double integralExtent = input.integralCodes ? 1.0 : 0.0;

    if (useDiscreteBins)
    {
        bins = exactBinCount;
        width = 1.0;
        minimum -= 0.5;
        maximum += 0.5;
        discreteBins = true;
    }
    else if (widthRequested && image)
    {
        width = input.requestedWidth;
        minimum = alignedMinimum(minimum, width);
        const double domainSpan = maximum - minimum + integralExtent;
        const double requiredBinsReal = std::ceil(domainSpan / width);
        const int requiredBins = requiredBinsReal >= kMaximumHistogramBinsReal
            ? kMaximumHistogramBins
            : std::max(1, static_cast<int>(requiredBinsReal));
        bins = std::min(kMaximumHistogramBins, requiredBins);
        if (requiredBinsReal >= kMaximumHistogramBinsReal)
        {
            width = domainSpan / static_cast<double>(bins);
        }
    }
    else if (widthRequested)
    {
        width = input.requestedWidth;
        if (!(maximum > minimum) && !(minimum + width > minimum))
        {
            // At a large offset a requested width may round back to the
            // constant itself. Give those samples a visible finite window.
            if (!centeredConstantWindow(minimum, minimum, maximum))
            {
                return plan;
            }
        }
        minimum = alignedMinimum(minimum, width);
        const double distance = std::max(0.0, maximum - minimum);
        const double requiredBinsReal = std::ceil(distance / width);
        bins = requiredBinsReal >= kMaximumHistogramBinsReal
            ? kMaximumHistogramBins
            : std::max(1, static_cast<int>(requiredBinsReal));
        maximum = minimum + static_cast<double>(bins) * width;
        if (maximum < input.observedMaximum)
        {
            if (bins < kMaximumHistogramBins)
            {
                maximum += width;
                ++bins;
            }
            else
            {
                maximum = std::nextafter(input.observedMaximum,
                                         std::numeric_limits<double>::infinity());
            }
        }
        if (requiredBinsReal >= kMaximumHistogramBinsReal && bins > 0)
        {
            // At the bin-count ceiling, report the width the edges actually
            // use rather than the requested resolution.
            width = (maximum - minimum) / static_cast<double>(bins);
        }
    }
    else if (!image)
    {
        const double span = maximum - minimum;
        if (!std::isfinite(span) || span <= 0.0 || qFuzzyCompare(minimum, maximum))
        {
            if (!centeredConstantWindow(minimum, minimum, maximum))
            {
                return plan;
            }
        }
        width = (maximum - minimum) / static_cast<double>(bins);
    }
    else
    {
        width = (maximum - minimum + integralExtent) / static_cast<double>(bins);
    }

    const double lastEdge = minimum + static_cast<double>(bins) * width;
    if (!std::isfinite(minimum) || !std::isfinite(width) || width <= 0.0
        || !std::isfinite(lastEdge) || !(lastEdge > minimum))
    {
        return plan;
    }
    plan.valid = true;
    plan.bins = bins;
    plan.minimum = minimum;
    plan.width = width;
    plan.discreteUnitBins = discreteBins;
    plan.observedDomain = observedDomain;
    return plan;
}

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
