#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsImageFixture.h"
#include "data/GraphicsCpuHistogram.h"
#include "GraphicsResourceFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <vector>

namespace {

template <typename T>
GraphicsImageHandle image(GraphicsPixelFormat format, int width, int height, const std::vector<T>& values)
{
    auto result = publishedImage(paddedImage(format, width, height, width * static_cast<int>(sizeof(T)) + 3, values));
    assert(result && values.size() == static_cast<std::size_t>(width) * height);
    return result;
}

HistogramBinPlanInput integralDeclared(int bits)
{
    HistogramBinPlanInput plan;
    plan.integralCodes = true;
    plan.denseExactBinCount = 1 << bits;
    plan.declaredMaximum = plan.denseExactBinCount - 1;
    return plan;
}

void clippedAndDeclaredCodeHistogram()
{
    const auto mono8 = image<std::uint8_t>(GraphicsPixelFormat::Mono8, 4, 3,
        {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
    const auto rotated = GraphicsCpu::histogramRectangle(mono8, {0, 1, 3, 1.5, 45}, integralDeclared(8)).value();
    assert(rotated.plan.valid && rotated.plan.discreteUnitBins && !rotated.plan.observedDomain);
    assert(rotated.plan.edge(0) == -0.5 && rotated.plan.edge(256) == 255.5);
    assert(rotated.statistics.total == 5 && rotated.statistics.count == 5);
    assert(std::abs(rotated.statistics.mean - 6.2) < 1e-12);
    for (const int value : {1, 5, 6, 9, 10}) assert(rotated.binCounts[value] == 1);
    assert(rotated.binCounts[254] == 0);
    assert(std::accumulate(rotated.binCounts.cbegin(), rotated.binCounts.cend(), std::uint64_t{0}) == 5);

    // Use explicit little-endian bytes. The selected field is 10-bit native
    // codes in 16-bit storage, not the full-frame API's storage lattice.
    const auto widened = publishedImage({4, 1, GraphicsPixelFormat::Mono16,
        {0x00, 0x00, 0x00, 0x02, 0xFF, 0x03, 0xE8, 0xFD, 0xFE, 0xFE, 0xFE}, 11, 10});
    const auto exact = GraphicsCpu::histogramRectangle(widened, {1, 0, 3, 1, 0}, integralDeclared(10)).value();
    assert(exact.plan.bins == 1024 && exact.plan.edge(1024) == 1023.5 && exact.statistics.count == 3);
    assert(exact.binCounts[0] == 1 && exact.binCounts[512] == 1 && exact.binCounts[1023] == 1);
    const auto legacy = GraphicsCpu::analyze(widened).value();
    assert(legacy.histogram.bins == 65536 && legacy.total == 4);

    auto impossible = integralDeclared(8);
    impossible.denseExactBinCount = (std::numeric_limits<int>::max)();
    assert(GraphicsCpu::histogramRectangle(mono8, {}, impossible).error() == GraphicsFrameError::InvalidInput);
}

void observedWideAndFloatHistograms()
{
    HistogramBinPlanInput codes;
    codes.domain = HistogramDomainRule::ObservedCodes;
    codes.integralCodes = true;
    const auto wide = image<std::uint32_t>(GraphicsPixelFormat::Mono32, 3, 1,
        {16777216U, 16777217U, 4000000000U});
    const auto exact = GraphicsCpu::histogramRectangle(wide, {0.5, 0, 2, 1, 0}, codes).value();
    assert(exact.plan.observedDomain && exact.plan.discreteUnitBins);
    assert(exact.plan.bins == 2 && exact.binCounts == std::vector<std::uint64_t>({1, 1}));
    assert(exact.statistics.mean == 16777216.5 && exact.plan.binIndex(16777217.0) == 1);
    for (const auto& signedImage : {image<std::int8_t>(GraphicsPixelFormat::Data8s, 2, 1, {-7, 8}),
                                   image<std::int16_t>(GraphicsPixelFormat::Data16s, 2, 1, {-7, 8}),
                                   image<std::int32_t>(GraphicsPixelFormat::Data32s, 2, 1, {-7, 8})})
    {
        const auto signedResult = GraphicsCpu::histogramRectangle(signedImage, {}, codes).value();
        assert(signedResult.plan.discreteUnitBins && signedResult.plan.edge(0) == -7.5);
        assert(signedResult.binCounts.size() == 16 && signedResult.binCounts[0] == 1 && signedResult.binCounts[15] == 1);
    }

    HistogramBinPlanInput floating;
    floating.mode = HistogramBinMode::FixedCount;
    floating.requestedBins = 4;
    floating.domain = HistogramDomainRule::DeclaredUnlessObservedOutside;
    floating.declaredMaximum = 1.0;
    const auto f32 = image<float>(GraphicsPixelFormat::Mono32f, 6, 1,
        {-100, 0.125f, 0.625f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 200});
    const auto inside = GraphicsCpu::histogramRectangle(f32, {2.5, 0, 4, 1, 0}, floating).value();
    assert(inside.statistics.total == 4 && inside.statistics.count == 2 && inside.statistics.mean == 0.375);
    assert(!inside.plan.observedDomain && inside.plan.edge(0) == 0 && inside.plan.edge(4) == 1);
    assert(inside.binCounts == std::vector<std::uint64_t>({1, 0, 1, 0}));
    const auto outside = GraphicsCpu::histogramRectangle(f32, {}, floating).value();
    assert(outside.statistics.total == 6 && outside.statistics.count == 4 && outside.plan.observedDomain);
    assert(outside.plan.edge(0) == -100.0 && outside.plan.edge(4) == 200.0);
    const auto invalid = GraphicsCpu::histogramRectangle(f32, {3.5, 0, 2, 1, 0}, floating).value();
    assert(invalid.statistics.total == 2 && invalid.statistics.count == 0 && !invalid.plan.valid && invalid.binCounts.empty());
    const auto empty = GraphicsCpu::histogramRectangle(f32, {-25, 0, 1, 1, 0}, floating).value();
    assert(empty.statistics.total == 0 && !empty.plan.valid && empty.binCounts.empty());
}

void calibratedDepthAndIndependentAuxiliaryMasks()
{
    RangeSamples frame;
    frame.width = 4;
    frame.height = 1;
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.z.scale = 2;
    frame.z.offset = -50;
    frame.zValues = {150, std::numeric_limits<float>::quiet_NaN(), 350, 400};
    frame.validMask = {1, 1, 0, 1};
    frame.intensityValues = {10, 20, 80, 40};
    frame.intensityValidMask = {0, 1, 1, 0};
    const auto handle = publishedRange(frame);
    constexpr auto millimeters = GraphicsLengthUnit::Millimeter;
    const auto depth = GraphicsCpu::histogramRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Range, millimeters, {},
                                                        HistogramBinMode::Width, 256, 0.25).value();
    assert(depth.statistics.total == 4 && depth.statistics.count == 2 && depth.statistics.mean == 0.5);
    assert(depth.plan.observedDomain && depth.plan.edge(0) == 0.25 && depth.plan.edge(2) == 0.75);
    assert(depth.binCounts == std::vector<std::uint64_t>({1, 1}));
    const auto aux = GraphicsCpu::histogramRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Intensity, millimeters, {},
                                                       HistogramBinMode::FixedCount, 1).value();
    assert(aux.statistics.total == 4 && aux.statistics.count == 2 && aux.statistics.mean == 50);
    assert(aux.plan.bins == 2 && aux.plan.edge(0) == 20 && aux.plan.edge(2) == 80);
    assert(aux.binCounts == std::vector<std::uint64_t>({1, 1}));
    const auto absent = GraphicsCpu::histogramRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Confidence, millimeters, {}).value();
    assert(absent.statistics.total == 4 && absent.statistics.count == 0 && absent.binCounts.empty());
    assert(!absent.plan.valid);
}

void rangeHistogramKeepsNanometrePitchAtOffset()
{
    RangeSamples frame;
    frame.width = 2;
    frame.height = 1;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xScale = 1.0;
    frame.yScale = 1.0;
    frame.z.offset = 1000.0;
    frame.z.scale = 1.0e-6;
    frame.zValues = {0.0F, 1.0F};
    const auto handle = publishedRange(frame);
    const auto histogram = GraphicsCpu::histogramRectangle(
        GraphicsRangeReader(handle), RangeFrameChannel::Range, GraphicsLengthUnit::Millimeter, {},
        HistogramBinMode::FixedCount, 2).value();
    assert(histogram.statistics.total == 2 && histogram.statistics.count == 2);
    assert(histogram.plan.valid && histogram.plan.observedDomain);
    assert(std::abs(histogram.plan.minimum - 1000.0) < 1e-12);
    assert(histogram.plan.edge(histogram.plan.bins) >= 1000.000001 - 1e-12);
    assert(histogram.binCounts == std::vector<std::uint64_t>({1, 1}));
}
// Values at and immediately above the exact-double integer boundary are
// complete, native scalar measurements, not a test of Reader rounding.
void imageHistogramAtWideExactOffsets()
{
    constexpr std::uint64_t offset = std::uint64_t{1} << 53;
    for (const auto mode : {HistogramBinMode::Exact, HistogramBinMode::Automatic})
    {
        for (const auto& values : {std::vector<std::uint64_t>{offset, offset + 2},
                                  std::vector<std::uint64_t>{offset, offset}})
        {
            const auto wide = image<std::uint64_t>(GraphicsPixelFormat::Data64, 2, 1, values);
            HistogramBinPlanInput codes;
            codes.domain = HistogramDomainRule::ObservedCodes;
            codes.integralCodes = true;
            codes.mode = mode;
            const auto roi = GraphicsCpu::histogramRectangle(wide, {}, codes);
            const auto full = GraphicsCpu::analyze(wide, mode);
            assert(roi && full);
            const auto& histogram = roi.value();
            assert(histogram.plan.valid && histogram.plan.observedDomain && !histogram.plan.discreteUnitBins);
            assert(histogram.statistics.total == 2 && histogram.statistics.count == 2);
            assert(histogram.statistics.minimum == static_cast<double>(values.front()));
            assert(histogram.statistics.maximum == static_cast<double>(values.back()));
            for (int bin = 0; bin < histogram.plan.bins; ++bin)
                assert(histogram.plan.edge(bin) < histogram.plan.edge(bin + 1));
            assert(std::accumulate(histogram.binCounts.cbegin(), histogram.binCounts.cend(), std::uint64_t{0}) == 2);
            for (const auto value : values)
            {
                const double code = static_cast<double>(value);
                const auto bin = histogram.plan.binIndex(code);
                assert(bin >= 0 && histogram.binCounts[bin] > 0);
                assert(histogram.plan.edge(bin) <= code && code < histogram.plan.edge(bin + 1));
            }
            assert(full.value().count == 2 && full.value().histogram.valid);
            assert(full.value().binCounts == histogram.binCounts);
        }
    }
}

void rangeHistogramCountsFiniteWideSpan()
{
    constexpr auto millimeters = GraphicsLengthUnit::Millimeter;
    for (const auto& values : {std::vector<double>{-2.0, 0.0, 1.5, 2.0},
                              std::vector<double>{-1e308, 0.0, 9e307, 1e308}})
    {
        RangeFrame range;
        range.width = static_cast<int>(values.size());
        range.height = 1;
        range.lengthUnit = millimeters;
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        GraphicsResourceSamples samples(builder, "wide-range", {}, range.width, range.height);
        auto copied = builder.copy(values.data(), values.size());
        assert(copied);
        samples.add(copied.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
        builder.addRange("wide-range", std::move(range));
        const auto frame = builder.publish();
        assert(frame);
        const auto handle = GraphicsRangeHandle(frame.value(), frame.value().ranges().front());
        for (const auto mode : {HistogramBinMode::Automatic, HistogramBinMode::FixedCount, HistogramBinMode::Width})
        {
            const auto result = GraphicsCpu::histogramRectangle(GraphicsRangeReader(handle),
                RangeFrameChannel::Range, millimeters, {}, mode, 4, values.back() / 2.0);
            assert(result);
            const auto& histogram = result.value();
            assert(histogram.statistics.total == values.size() && histogram.statistics.count == values.size());
            assert(histogram.statistics.minimum == values.front() && histogram.statistics.maximum == values.back());
            assert(histogram.plan.valid && histogram.plan.bins == 4);
            for (int b = 0; b < histogram.plan.bins; ++b)
                assert(std::isfinite(histogram.plan.edge(b)) && histogram.plan.edge(b) < histogram.plan.edge(b + 1));
            assert(std::isfinite(histogram.plan.edge(histogram.plan.bins)));
            assert(histogram.plan.edge(0) <= values.front() && histogram.plan.edge(histogram.plan.bins) >= values.back());
            assert(histogram.binCounts == std::vector<std::uint64_t>({1, 0, 1, 2}));
        }
    }
}

} // namespace

int main()
{
    clippedAndDeclaredCodeHistogram();
    observedWideAndFloatHistograms();
    calibratedDepthAndIndependentAuxiliaryMasks();
    rangeHistogramKeepsNanometrePitchAtOffset();
    rangeHistogramCountsFiniteWideSpan();
    imageHistogramAtWideExactOffsets();
}
