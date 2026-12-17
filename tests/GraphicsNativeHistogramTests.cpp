// Keep contract checks active in Release, as in the other native suites.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "engine/analysis/HistogramBinPlan.h"

#include <cassert>
#include <initializer_list>
#include <limits>

namespace
{
void invalidLayoutsSkipSamples()
{
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto infinite = std::numeric_limits<double>::infinity();
    assert(HistogramBinPlan{}.binIndex(0.0) == -1);
    for (auto rules : {HistogramBinRules::ImageChannel, HistogramBinRules::RangeField})
    {
        HistogramBinPlan plan;
        plan.rules = rules;
        plan.valid = true;
        plan.bins = 2;
        plan.width = 1.0;
        assert(plan.binIndex(-1.0) == 0 && plan.binIndex(2.0) == 1);
        assert(plan.binIndex(nan) == -1 && plan.binIndex(infinite) == -1);
        for (double width : {0.0, -1.0, nan, infinite})
        {
            plan.width = width;
            assert(plan.binIndex(0.5) == -1);
        }
        plan.width = 1.0;
        plan.minimum = nan;
        assert(plan.binIndex(0.5) == -1);
        plan.minimum = 0.0;
        plan.bins = -1;
        assert(plan.binIndex(0.5) == -1);
    }
}

void exactWideImageCodes()
{
    HistogramBinPlanInput input;
    input.domain = HistogramDomainRule::ObservedCodes;
    input.observedMinimum = 16777216.0; // Adjacent codes are not both representable in float.
    input.observedMaximum = 16777218.0;
    input.integralCodes = true;
    const auto plan = planHistogramBins(input);
    assert(plan.valid && plan.bins == 3 && plan.discreteUnitBins && plan.observedDomain);
    assert(plan.minimum == 16777215.5 && plan.width == 1.0);
    assert(plan.center(1) == 16777217.0 && plan.edge(3) == 16777218.5);
    assert(plan.binIndex(16777217.0) == 1);
    assert(plan.binIndex(0.0) == 0 && plan.binIndex(16777250.0) == 2);
    assert(plan.binIndex(std::numeric_limits<double>::quiet_NaN()) == -1);
}

void floatImageDomainKeepsOrExpands()
{
    HistogramBinPlanInput input;
    input.domain = HistogramDomainRule::DeclaredUnlessObservedOutside;
    input.declaredMaximum = 1.0;
    input.observedMinimum = 0.25;
    input.observedMaximum = 0.75;
    input.requestedBins = 4;
    auto plan = planHistogramBins(input);
    assert(plan.valid && !plan.observedDomain && plan.minimum == 0.0 && plan.edge(4) == 1.0);
    input.observedMaximum = 2.25;
    plan = planHistogramBins(input);
    assert(plan.valid && plan.observedDomain && plan.minimum == 0.25 && plan.edge(4) == 2.25);
}

void rangeNearConstantAndPixelBoundary()
{
    HistogramBinPlanInput input;
    input.rules = HistogramBinRules::RangeField;
    input.domain = HistogramDomainRule::ObservedValues;
    input.requestedBins = 4;
    input.observedMinimum = 4096.0;
    input.observedMaximum = 4096.0 + 1e-9;
    const auto near = planHistogramBins(input);
    assert(near.valid && near.bins == 4 && near.minimum == 2048.0 && near.width == 1024.0);
    input.observedMaximum = 4096.0 + 1e-8;
    const auto separated = planHistogramBins(input);
    assert(separated.valid && separated.minimum == 4096.0 && separated.width > 0.0);
    assert(separated.edge(separated.bins) == input.observedMaximum);
    assert(separated.binIndex(input.observedMinimum) == 0);
    assert(separated.binIndex(input.observedMaximum) == 3);
    assert(separated.binIndex(std::numeric_limits<double>::infinity()) == -1);
}

void tooSmallWidthDoesNotOverflow()
{
    HistogramBinPlanInput input;
    input.rules = HistogramBinRules::RangeField;
    input.domain = HistogramDomainRule::ObservedValues;
    input.mode = HistogramBinMode::Width;
    input.observedMinimum = -4.0;
    input.observedMaximum = -2.0;
    input.requestedWidth = 1e-310;
    const auto plan = planHistogramBins(input);
    assert(plan.valid && plan.bins == 65536 && plan.width > 0.0);
    assert(plan.edge(plan.bins) >= input.observedMaximum);
    input.observedMaximum = -5.0;
    assert(!planHistogramBins(input).valid);
}
}

int main()
{
    invalidLayoutsSkipSamples();
    exactWideImageCodes();
    floatImageDomainKeepsOrExpands();
    rangeNearConstantAndPixelBoundary();
    tooSmallWidthDoesNotOverflow();
}
