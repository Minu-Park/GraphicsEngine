#ifdef NDEBUG
#undef NDEBUG
#endif

#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuProcessing.h"
#include "engine/GraphicsImageWriter.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <vector>

namespace {
template<class T>
GraphicsImage image(GraphicsImagePixelFormat format, int width, int height, int stride,
                    const std::vector<T>& values)
{
    assert(values.size() == static_cast<std::size_t>(width) * height);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(stride) * height, 0xFE);
    for (int y = 0; y < height; ++y) {
        std::memcpy(bytes.data() + static_cast<std::size_t>(y) * stride,
                    values.data() + static_cast<std::size_t>(y) * width,
                    static_cast<std::size_t>(width) * sizeof(T));
    }
    GraphicsImageWriterSource input;
    input.data = bytes.data();
    input.size = bytes.size();
    input.width = width;
    input.height = height;
    input.stride = stride;
    input.pixelFormat = format;
    GraphicsFrameBuilder builder;
    auto result = writeGraphicsImage(builder, input);
    assert(result.isValid());
    builder.addImage("test", result);
    const auto published = std::move(builder).publish();
    assert(published);
    return published.value().images().front().payload;
}

void analyzePaddedAndExact()
{
    auto mono = image<std::uint8_t>(GraphicsImagePixelFormat::Mono8, 2, 2, 5, {1, 3, 5, 9});
    const auto stats = GraphicsCpu::analyze(mono);
    assert(stats);
    const auto& result = stats.value();
    assert(result.total == 4 && result.count == 4);
    assert(result.minimum == 1.0 && result.maximum == 9.0 && result.mean == 4.5);
    assert(std::abs(result.stddev - std::sqrt(8.75)) < 1e-12);
    assert(result.histogram.discreteUnitBins && result.binCounts.size() == 256);
    assert(result.binCounts[1] == 1 && result.binCounts[3] == 1
        && result.binCounts[5] == 1 && result.binCounts[9] == 1 && result.binCounts[254] == 0);

    const auto wide = image<std::uint32_t>(GraphicsImagePixelFormat::Mono32, 2, 1, 12,
                                          {16777216U, 16777217U});
    const auto exact = GraphicsCpu::analyze(wide);
    assert(exact && exact.value().minimum == 16777216.0 && exact.value().maximum == 16777217.0);
    assert(exact.value().mean == 16777216.5 && exact.value().binCounts == std::vector<std::uint64_t>({1, 1}));

    const auto signedImage = image<std::int32_t>(GraphicsImagePixelFormat::Mono32Signed, 2, 1, 12, {-7, 4});
    const auto signedStats = GraphicsCpu::analyze(signedImage, HistogramBinMode::FixedCount, 4);
    assert(signedStats && signedStats.value().minimum == -7.0 && signedStats.value().maximum == 4.0);
    assert(signedStats.value().binCounts.size() == 4 && signedStats.value().mean == -1.5);

    mono.stride = 1;
    assert(GraphicsCpu::analyze(mono).error() == GraphicsFrameError::InvalidInput);
}

void countInvalidFloatSamples()
{
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto floats = image<float>(GraphicsImagePixelFormat::Mono32Float, 2, 2, 13, {-2, nan, infinity, 5});
    const auto stats = GraphicsCpu::analyze(floats);
    assert(stats && stats.value().total == 4 && stats.value().count == 2);
    assert(stats.value().minimum == -2.0 && stats.value().maximum == 5.0);
    assert(stats.value().mean == 1.5 && stats.value().stddev == 3.5);
    assert(stats.value().histogram.observedDomain);
    assert(std::accumulate(stats.value().binCounts.begin(), stats.value().binCounts.end(), 0ULL) == 2);

    const auto allInvalid = image<float>(GraphicsImagePixelFormat::Mono32Float, 2, 1, 9, {nan, infinity});
    const auto empty = GraphicsCpu::analyze(allInvalid);
    assert(empty && empty.value().total == 2 && empty.value().count == 0);
    assert(!empty.value().histogram.valid && empty.value().binCounts.empty());
    assert(empty.value().histogram.binIndex(0.0) == -1);
}

void composeCroppedOverlapAndLifetime()
{
    auto a = image<std::uint8_t>(GraphicsImagePixelFormat::Mono8, 3, 2, 5, {1, 2, 3, 4, 5, 6});
    auto b = image<std::uint8_t>(GraphicsImagePixelFormat::Mono8, 2, 2, 3, {11, 12, 13, 14});
    const auto* aBacking = a.data();
    const auto* bBacking = b.data();
    const GraphicsCpu::ImagePlacement first{{1, 0, 2, 2}, 0, 0}, second{{0, 0, 2, 2}, 1, 1};
    GraphicsEngine engine({1024});
    auto owner = engine.registerProducer({"compose test"}).value();
    assert(engine.stats().managedBytes == 0);
    auto result = GraphicsCpu::compose(owner.context(), 4, 3, a, first, b, second);
    assert(result);
    auto composite = std::move(result).value();
    const std::uint8_t expected[] = {2, 3, 0, 0, 5, 11, 12, 0, 0, 13, 14, 0};
    assert(composite.stride == 4 && composite.pixels.size() == sizeof(expected));
    assert(std::memcmp(composite.data(), expected, sizeof(expected)) == 0);
    assert(composite.data() != aBacking && composite.data() != bBacking);
    assert(a.data() == aBacking && b.data() == bBacking && a.data()[6] == 5 && b.data()[0] == 11);
    assert(composite.pixels.allocation()->state() == GraphicsAllocationState::Published);
    assert(engine.stats().managedBytes > 0);
    owner = GraphicsProducer{};
    assert(composite.isValid() && composite.data()[10] == 14);
    composite = {};
    assert(engine.stats().managedBytes == 0);
}

void failCompositionWithoutAllocatingOrMutatingInputs()
{
    const auto mono = image<std::uint8_t>(GraphicsImagePixelFormat::Mono8, 2, 2, 4, {1, 2, 3, 4});
    const auto wide = image<std::uint16_t>(GraphicsImagePixelFormat::Mono16, 2, 2, 6, {4, 3, 2, 1});
    GraphicsEngine engine({1024});
    auto owner = engine.registerProducer({"failure test"}).value();
    const GraphicsCpu::ImagePlacement full{{0, 0, 2, 2}, 0, 0};
    const auto invalidFormat = GraphicsCpu::compose(owner.context(), 2, 2, mono, full, wide, full);
    assert(invalidFormat.error() == GraphicsFrameError::InvalidInput);
    const auto overflow = GraphicsCpu::compose(owner.context(), (std::numeric_limits<int>::max)(), 2,
                                                wide, full, wide, full);
    assert(overflow.error() == GraphicsFrameError::Capacity);
    const GraphicsCpu::ImagePlacement wrongSource{{1, 1, 2, 2}, 0, 0};
    assert(GraphicsCpu::compose(owner.context(), 2, 2, mono, wrongSource, mono, full).error()
        == GraphicsFrameError::InvalidInput);
    const GraphicsCpu::ImagePlacement wrongDestination{{0, 0, 2, 2}, 1, 0};
    assert(GraphicsCpu::compose(owner.context(), 2, 2, mono, full, mono, wrongDestination).error()
        == GraphicsFrameError::InvalidInput);
    assert(GraphicsCpu::compose(owner.context(), 1000, 1000, mono, full, mono, full).error()
        == GraphicsFrameError::Capacity);
    assert(engine.stats().managedBytes == 0);
    assert(mono.data()[0] == 1 && mono.data()[mono.stride + 1] == 4);
}
}

int main()
{
    analyzePaddedAndExact();
    countInvalidFloatSamples();
    composeCroppedOverlapAndLifetime();
    failCompositionWithoutAllocatingOrMutatingInputs();
}
