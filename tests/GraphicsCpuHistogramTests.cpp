#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsCpuHistogram.h"
#include "GraphicsRangeFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <vector>

namespace {

template <typename T>
GraphicsImage paddedImage(GraphicsImagePixelFormat format, int width, int height, const std::vector<T>& values)
{
    assert(values.size() == static_cast<std::size_t>(width) * height);
    GraphicsFrameAssembler builder;
    GraphicsImage result;
    result.width = width;
    result.height = height;
    result.stride = width * sizeof(T) + 3U;
    result.pixelFormat = format;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(result.stride) * height, 0xFE);
    for (int y = 0; y < height; ++y)
        std::memcpy(bytes.data() + static_cast<std::size_t>(y) * result.stride,
            values.data() + static_cast<std::size_t>(y) * width, static_cast<std::size_t>(width) * sizeof(T));
    result.pixels = builder.adopt(std::move(bytes)).value();
    assert(result.isValid());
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
    const auto mono8 = paddedImage<std::uint8_t>(GraphicsImagePixelFormat::Mono8, 4, 3,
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
    GraphicsFrameAssembler builder;
    GraphicsImage widened;
    widened.width = 4;
    widened.height = 1;
    widened.stride = 11;
    widened.pixelFormat = GraphicsImagePixelFormat::Mono16;
    widened.pixels = builder.adopt(std::vector<std::uint8_t>{0x00, 0x00, 0x00, 0x02, 0xFF, 0x03,
        0xE8, 0xFD, 0xFE, 0xFE, 0xFE}).value();
    widened.declaredMonoSourceBits = 10;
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
    const auto wide = paddedImage<std::uint32_t>(GraphicsImagePixelFormat::Mono32, 3, 1,
        {16777216U, 16777217U, 4000000000U});
    const auto exact = GraphicsCpu::histogramRectangle(wide, {0.5, 0, 2, 1, 0}, codes).value();
    assert(exact.plan.observedDomain && exact.plan.discreteUnitBins);
    assert(exact.plan.bins == 2 && exact.binCounts == std::vector<std::uint64_t>({1, 1}));
    assert(exact.statistics.mean == 16777216.5 && exact.plan.binIndex(16777217.0) == 1);
    const auto signedImage = paddedImage<std::int32_t>(GraphicsImagePixelFormat::Mono32Signed, 2, 1, {-7, 8});
    const auto signedResult = GraphicsCpu::histogramRectangle(signedImage, {}, codes).value();
    assert(signedResult.plan.edge(0) == -7.5 && signedResult.binCounts[0] == 1 && signedResult.binCounts[15] == 1);

    HistogramBinPlanInput floating;
    floating.mode = HistogramBinMode::FixedCount;
    floating.requestedBins = 4;
    floating.domain = HistogramDomainRule::DeclaredUnlessObservedOutside;
    floating.declaredMaximum = 1.0;
    const auto f32 = paddedImage<float>(GraphicsImagePixelFormat::Mono32Float, 6, 1,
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
    GraphicsFrameAssembler builder;
    RangeFrame frame;
    frame.width = 4;
    frame.height = 1;
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.zScale = 2;
    frame.zOffset = -50;
    frame.zValues = builder.adopt(std::vector<float>{150, std::numeric_limits<float>::quiet_NaN(), 350, 400}).value();
    frame.validMask = builder.adopt(std::vector<std::uint8_t>{1, 1, 0, 1}).value();
    frame.intensity = builder.adopt(std::vector<float>{10, 20, 80, 40}).value();
    frame.intensityValidMask = builder.adopt(std::vector<std::uint8_t>{0, 1, 1, 0}).value();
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
    GraphicsFrameAssembler builder;
    RangeFrame frame;
    frame.width = 2;
    frame.height = 1;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xScale = 1.0;
    frame.yScale = 1.0;
    frame.zOffset = 1000.0;
    frame.zScale = 1.0e-6;
    frame.zValues = builder.adopt(std::vector<float>{0.0F, 1.0F}).value();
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
} // namespace

int main()
{
    clippedAndDeclaredCodeHistogram();
    observedWideAndFloatHistograms();
    calibratedDepthAndIndependentAuxiliaryMasks();
    rangeHistogramKeepsNanometrePitchAtOffset();
}
