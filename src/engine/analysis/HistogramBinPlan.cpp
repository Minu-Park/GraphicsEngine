#include "engine/analysis/HistogramBinPlan.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
constexpr int kMaximumHistogramBins = 65536;
constexpr double kMaximumHistogramBinsReal = 65536.0;

// Keep the established relative tolerance and operation order for range histograms.
// The scale-before-compare form is intentional for parity at rounding boundaries.
bool nearlyEqualRangeBounds(const double a, const double b) noexcept
{
    return std::abs(a - b) * 1000000000000.0 <= std::min(std::abs(a), std::abs(b));
}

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
    if (!valid || bins <= 0 || !(width > 0.0) || !std::isfinite(width)
        || !std::isfinite(minimum) || !std::isfinite(value))
    {
        return -1;
    }

    // Clamp in floating point. For a wide domain the difference may
    // overflow before division, although the in-domain quotient is finite.
    double normalized = (value - minimum) / width;
    if (!std::isfinite(normalized))
    {
        const double maximum = edge(bins);
        // Range fields keep their established skip rule for a value whose
        // quotient overflows outside the planned domain. An observed value
        // inside a representable wide layout is different: only the
        // intermediate subtraction overflowed, and it still belongs to a bin.
        if (rules == HistogramBinRules::RangeField && (value < minimum || value > maximum)) return -1;
        if (value <= minimum) return 0;
        if (value >= maximum) return bins - 1;
        normalized = value / width - minimum / width;
        if (!std::isfinite(normalized)) return -1;
    }
    const int estimate = static_cast<int>(std::clamp(
        normalized, 0.0, static_cast<double>(bins - 1)));
    // The published double edges, not a rounded quotient, own membership.
    // Correct a rounded boundary only when the fast estimate disagrees.
    if ((estimate == 0 || value >= edge(estimate))
        && (estimate == bins - 1 || value < edge(estimate + 1)))
        return estimate;

    int first = 0, last = bins;
    while (last - first > 1)
    {
        const int mid = first + (last - first) / 2;
        if (value < edge(mid)) last = mid;
        else first = mid;
    }
    return first;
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
        const double lower = minimum - 0.5;
        const double upper = maximum + 0.5;
        if (minimum - lower == 0.5 && upper - maximum == 0.5)
        {
            bins = exactBinCount;
            width = 1.0;
            minimum = lower;
            discreteBins = true;
        }
        else
        {
            // Double has no half-code edges at this offset. Use one
            // representable enclosing aggregate interval, not false unit
            // bins. This also keeps a constant wide integer visible.
            bins = 1;
            minimum = std::nextafter(minimum, -std::numeric_limits<double>::infinity());
            maximum = std::nextafter(maximum, std::numeric_limits<double>::infinity());
            width = maximum - minimum;
        }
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
        const double requiredBinsReal = std::ceil(std::isfinite(distance)
            ? distance / width : maximum / width - minimum / width);
        bins = requiredBinsReal >= kMaximumHistogramBinsReal
            ? kMaximumHistogramBins
            : std::max(1, static_cast<int>(requiredBinsReal));
        maximum = minimum + static_cast<double>(bins) * width;
        if (!std::isfinite(maximum))
            maximum = std::fma(static_cast<double>(bins), width, minimum);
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
            const double span = maximum - minimum;
            width = std::isfinite(span) ? span / static_cast<double>(bins)
                : maximum / static_cast<double>(bins) - minimum / static_cast<double>(bins);
        }
    }
    else if (!image)
    {
        const double span = maximum - minimum;
        if (std::isfinite(span) && (span <= 0.0 || nearlyEqualRangeBounds(minimum, maximum)))
        {
            if (!centeredConstantWindow(minimum, minimum, maximum))
            {
                return plan;
            }
        }
        const double distance = maximum - minimum;
        // Opposite finite extrema are not constant merely because their
        // difference overflows. At least two range bins permit a finite
        // width even when the entire observed span is wider than double.
        width = std::isfinite(distance) ? distance / static_cast<double>(bins)
            : maximum / static_cast<double>(bins) - minimum / static_cast<double>(bins);
    }
    else
    {
        width = (maximum - minimum + integralExtent) / static_cast<double>(bins);
    }

    if (!std::isfinite(minimum) || !std::isfinite(width) || width <= 0.0)
        return plan;
    plan.bins = bins;
    plan.minimum = minimum;
    plan.width = width;
    // Round an observed-domain width outward if its final edge misses the
    // actual maximum. An unrepresentable layout is refused below.
    if (observedDomain && plan.edge(bins) < input.observedMaximum)
        plan.width = std::nextafter(width, std::numeric_limits<double>::infinity());

    double previous = minimum;
    for (int bin = 1; bin <= bins; ++bin)
    {
        const double edge = plan.edge(bin);
        if (!std::isfinite(edge) || !(edge > previous))
            return HistogramBinPlan{false, input.rules};
        previous = edge;
    }
    if (observedDomain && (minimum > input.observedMinimum || previous < input.observedMaximum))
        return HistogramBinPlan{false, input.rules};
    plan.valid = true;
    plan.discreteUnitBins = discreteBins;
    plan.observedDomain = observedDomain;
    return plan;
}
