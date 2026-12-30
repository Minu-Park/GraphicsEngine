#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsImageFixture.h"
#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuProcessing.h"
#include "data/detail/Bayer8RowDemosaic.h"
#include "data/detail/GraphicsAnalysisPixelReader.h"
#include "data/detail/GraphicsScalarImageSurface.h"
#include "GraphicsResourceFixture.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <string_view>
#include <vector>

void testCpuColorDecode();
void testCpuBgrAlignedSource();
void testCpuYcbcr420Source();
void testCpuRgbPlanarSource();
void testCpuRgbWordPlanarSource();

namespace {
template<class T>
GraphicsImageHandle image(GraphicsPixelFormat format, int width, int height, int stride, const std::vector<T>& values)
{
    auto result = publishedImage(paddedImage(format, width, height, stride, values));
    assert(result && values.size() == static_cast<std::size_t>(width) * height);
    return result;
}

void prepareExactScalarSurfaceCoordinatesAndSamples()
{
    using GraphicsGeometryDetail::prepareScalarImageSurface;
    const auto padded = image<std::uint32_t>(GraphicsPixelFormat::Mono32, 2, 2, 12,
        {4294967295U, 4294967294U, 7U, 13U});
    const auto surface = prepareScalarImageSurface(padded);
    assert(surface && surface->samples.size() == 4);
    const auto first = surface->pixel(padded, 0);
    const auto second = surface->pixel(padded, 1);
    const auto row2 = surface->pixel(padded, 2);
    assert(first && first->x == 0 && first->y == 0 && first->value == 4294967295.0);
    assert(second && second->x == 1 && second->y == 0 && second->value == 4294967294.0);
    assert(row2 && row2->x == 0 && row2->y == 1 && row2->value == 7);
    assert(!surface->pixel(padded, 4));

    const auto signed32 = image<std::int32_t>(GraphicsPixelFormat::Data32s, 2, 2, 8,
        {-2147483647, -2147483646, 0, 1});
    const auto signedSurface = prepareScalarImageSurface(signed32);
    assert(signedSurface && signedSurface->pixel(signed32, 0)->value == -2147483647.0);

    const auto missing = image<float>(GraphicsPixelFormat::Mono32f, 2, 2, 12,
        {-3.25F, std::numeric_limits<float>::quiet_NaN(), 1.5F, 2.75F});
    const auto holeSurface = prepareScalarImageSurface(missing);
    assert(holeSurface);
    assert((holeSurface->samples == std::vector<std::size_t>{0,2,3}));
    assert((holeSurface->pointIds == std::vector<std::int64_t>{0,-1,1,2}));
    std::vector<std::int64_t> triangles;
    holeSurface->visitTriangles([&](auto a, auto b, auto c) {
        triangles.insert(triangles.end(), {a,b,c});
    });
    assert((triangles == std::vector<std::int64_t>{0,2,1}));
    const auto picked = holeSurface->pixel(missing, 1);
    assert(picked && picked->x == 0 && picked->y == 1 && picked->value == 1.5);

    const auto line = image<std::uint8_t>(GraphicsPixelFormat::Mono8, 2, 1, 2, {5,6});
    assert(!prepareScalarImageSurface(line) && !holeSurface->pixel(line,1));

    // Explicit coverage excludes Unavailable and Unknown cells from vertices,
    // triangles and picking while a measured zero remains a vertex.
    ImageSamples covered;
    covered.width = 4;
    covered.height = 2;
    covered.format = GraphicsPixelFormat::Mono8;
    covered.bytes = {1, 2, 3, 4, 0, 6, 7, 8};
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    covered.addTo(builder);
    builder.content().images.back().descriptor.rasterCoverage = GraphicsRasterCoverageReport{
        std::nullopt,
        GraphicsRasterCoverage{std::vector<GraphicsRasterCoverageRegion>{
            {0, 0, 1, 2, GraphicsRasterSampleCoverage::Measured},
            {1, 0, 1, 1, GraphicsRasterSampleCoverage::Unavailable},
            {1, 1, 1, 1, GraphicsRasterSampleCoverage::Measured},
            {2, 0, 1, 1, GraphicsRasterSampleCoverage::Measured},
            {2, 1, 1, 1, GraphicsRasterSampleCoverage::Unknown},
            {3, 0, 1, 2, GraphicsRasterSampleCoverage::Measured}}}};
    const auto published = builder.publish();
    assert(published);
    const GraphicsImageHandle coveredImage(published.value(), published.value().images().front());
    const GraphicsImageReader coveredReader(coveredImage);
    const auto coverage = coveredImage.frame().imageRasterCoverage(coveredImage.descriptor().id);
    assert(coverage && coverage->report);
    const auto coveredSurface = prepareScalarImageSurface(
        coveredImage, nullptr, coverage->report);
    assert(coveredSurface);
    assert((coveredSurface->samples == std::vector<std::size_t>{0, 2, 3, 4, 5, 7}));
    assert((coveredSurface->pointIds == std::vector<std::int64_t>{0, -1, 1, 2, 3, 4, -1, 5}));
    std::vector<std::int64_t> coveredTriangles;
    coveredSurface->visitTriangles([&](auto a, auto b, auto c) {
        coveredTriangles.insert(coveredTriangles.end(), {a, b, c});
    });
    assert((coveredTriangles == std::vector<std::int64_t>{0, 4, 3, 1, 2, 5}));
    for (std::size_t point = 0; point < coveredSurface->samples.size(); ++point)
        assert(coveredSurface->pixel(coveredReader, point));
    // The excluded cells and the zero measured value are not picked there.
    assert(!coveredSurface->pixel(coveredReader, coveredSurface->samples.size()));
    const auto withoutReport = prepareScalarImageSurface(coveredImage);
    assert(withoutReport && withoutReport->samples.size() == 8);
    assert(withoutReport->pixel(coveredReader, 1)->value == 2.0);
}

void interpolatePrivateBayerRowsWithOddBorders()
{
    using Phase = GraphicsImageCfaPattern;
    constexpr std::array<std::uint8_t, 3> color{19, 73, 181};
    struct Pattern { Phase phase; std::array<unsigned, 4> order; };
    constexpr Pattern patterns[]{
        {Phase::RG, {0, 1, 1, 2}}, {Phase::GR, {1, 0, 2, 1}},
        {Phase::GB, {1, 2, 0, 1}}, {Phase::BG, {2, 1, 1, 0}},
    };
    constexpr unsigned width = 5, height = 3, stride = 7;
    std::array<std::uint8_t, 3 * width + 2> rgb{};
    for (const auto& pattern : patterns) {
        std::array<std::uint8_t, (height - 1) * stride + width> samples{};
        samples.fill(239);
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                samples[y * stride + x] = color[pattern.order[(y % 2) * 2 + x % 2]];
        const auto original = samples;
        const graphics::detail::Bayer8Rows rows{samples.data(), stride, width, height,
            graphics::detail::bayer8Cell(pattern.phase)};
        for (unsigned y = 0; y < height; ++y) {
            rgb.fill(253);
            graphics::detail::demosaicBayer8Row(rows, y, rgb.data() + 1);
            for (unsigned x = 0; x < width; ++x)
                assert(std::equal(color.begin(), color.end(), rgb.begin() + 1 + 3 * x));
            assert(rgb.front() == 253 && rgb.back() == 253);
        }
        assert(samples == original);
    }

    // Asymmetric data exercises rounded center interpolation as well as both
    // odd-width row borders, with padding excluded from the neighbor sums.
    const std::array<std::uint8_t, (height - 1) * stride + width> samples{
        20, 43, 70, 81, 100, 241, 242, 33, 60, 45, 90, 51, 243, 244, 48, 27, 56, 63, 84};
    const graphics::detail::Bayer8Rows rows{samples.data(), stride, width, height,
        graphics::detail::bayer8Cell(Phase::RG)};
    rgb.fill(253);
    graphics::detail::demosaicBayer8Row(rows, 1, rgb.data() + 1);
    constexpr std::array<std::uint8_t, 17> expected{
        253, 34, 33, 60, 49, 37, 60, 63, 45, 75, 78, 60, 90, 92, 51, 90, 253};
    assert(rgb == expected);
}

GraphicsImageHandle encodedImage(GraphicsPixelFormat format, int width, int height, int stride,
                                 const std::vector<std::uint8_t>& bytes)
{
    return publishedImage({width, height, format, bytes, stride});
}

void readsImageChannels()
{
    using Format = GraphicsPixelFormat;
    using Role = GraphicsChannelRole;
    ImageSamples pixels{1, 2, Format::BGR8a32, {2, 3, 5, 91, 92, 7, 11, 13, 93, 94}, 5};
    auto handle = publishedImage(pixels);
    const auto* const stored = imageBytes(handle).data();
    const GraphicsImageReader bgr(handle);
    handle.reset();
    assert(bgr.data() == stored && bgr.channelCount() == 3);
    assert(bgr.channel(0).role == Role::Blue && bgr.channel(2).role == Role::Red);
    assert(bgr.channel(2).firstBit == 16 && bgr.channel(2).step == 32);
    assert(bgr.stored(0, 0, 1) == 7 && bgr.stored(2, 0, 1) == 13);
    assert(std::isnan(bgr.stored(3, 0, 0)) && std::isnan(bgr.stored(1, -1, 0)));
    assert(std::isnan(bgr.stored(1, 1, 0)) && std::isnan(bgr.stored(1, 0, 2)));

    const GraphicsImageReader yuv(encodedImage(Format::YCbCr422_8_CbYCrY, 4, 1, 8,
        {19, 2, 23, 3, 29, 5, 31, 7}));
    assert(yuv.channel(1).role == Role::ChromaBlue && yuv.channel(1).columnsPerSample == 2);
    assert(yuv.stored(0, 3, 0) == 7 && yuv.stored(1, 1, 0) == 19 && yuv.stored(2, 2, 0) == 31);
    const GraphicsImageReader mosaic(encodedImage(Format::BayerRG12Packed, 3, 1, 5,
        {0x12, 0x43, 0x56, 0x78, 0x09}));
    assert(mosaic.info.cfa == GraphicsImageCfaPattern::RG && mosaic.channel(0).role == Role::Mosaic);
    assert(mosaic.stored(0, 0, 0) == 0x123 && mosaic.stored(0, 1, 0) == 0x564);
    assert(mosaic.stored(0, 2, 0) == 0x789);
    const GraphicsImageReader wide(image<std::uint32_t>(Format::Mono32, 2, 1, 8,
        {16777216U, 16777217U}));
    double sum = 0;
    wide.visit(0, [&](const auto& read) { sum = double(read(0, 0)) + read(1, 0); });
    assert(sum == 33554433.0);
    const GraphicsImageReader floats(image<float>(Format::Mono32f, 2, 1, 8,
        {1.25f, std::numeric_limits<float>::infinity()}));
    assert(floats.stored(0, 0, 0) == 1.25 && std::isnan(floats.stored(0, 1, 0)));
    // Samples that did not arrive are missing, whether the end cuts a row or whole rows.
    pixels.height = 3;
    const GraphicsImageReader withoutLastRow(publishedImage(pixels));
    assert(withoutLastRow.isValid() && withoutLastRow.data() == nullptr);
    assert(withoutLastRow.stored(2, 0, 1) == 13 && std::isnan(withoutLastRow.stored(0, 0, 2)));
    pixels.bytes.push_back(17);
    const GraphicsImageReader truncated(publishedImage(pixels));
    assert(truncated.isValid() && truncated.data() == nullptr);
    assert(truncated.stored(0, 0, 1) == 7 && truncated.stored(2, 0, 1) == 13
        && truncated.stored(0, 0, 2) == 17 && std::isnan(truncated.stored(1, 0, 2)));
}

void readsNativeAnalysisCodesWithoutDisplayScaling()
{
    using Channel = GraphicsCpu::AnalysisPixelChannel;
    using Format = GraphicsPixelFormat;
    using GraphicsCpu::sampleAnalysisPixel;

    // Three packed 12-bit pixels per row, with two bytes of stride padding.
    const auto packed = encodedImage(Format::Mono12p, 3, 2, 7,
        {0x09, 0xb0, 0x3a, 0xfb, 0x01, 0xfe, 0xfd,
         0x80, 0x12, 0x00, 0xfe, 0x0f, 0xfc, 0xfb});
    assert(sampleAnalysisPixel(packed, 0, 0, Channel::Raw) == 9);
    assert(sampleAnalysisPixel(packed, 1, 0, Channel::Raw) == 939);
    assert(sampleAnalysisPixel(packed, 2, 0, Channel::Raw) == 507);
    assert(sampleAnalysisPixel(packed, 0, 1, Channel::Raw) == 640);
    assert(sampleAnalysisPixel(packed, 1, 1, Channel::Raw) == 1);
    assert(sampleAnalysisPixel(packed, 2, 1, Channel::Raw) == 4094);
    assert(!sampleAnalysisPixel(packed, -1, 0, Channel::Raw));
    assert(!sampleAnalysisPixel(packed, 3, 1, Channel::Raw));
    assert(!sampleAnalysisPixel(packed, 0, 2, Channel::Raw));

    ImageSamples words{3, 1, Format::Unknown, {0x90, 0x00, 0xb0, 0x3a, 0xb0, 0x1f}, 6};
    words.arrangement = SampleArrangement{{GraphicsChannelRole::Luma}, 12U, 16U, true};
    assert(sampleAnalysisPixel(publishedImage(words), 1, 0, Channel::Raw) == 939);
    // The last word did not arrive completely.
    words.bytes.pop_back();
    assert(sampleAnalysisPixel(publishedImage(words), 1, 0, Channel::Raw) == 939);
    const auto missing = sampleAnalysisPixel(publishedImage(words), 2, 0, Channel::Raw);
    assert(!missing || std::isnan(*missing));

    const auto bgr = encodedImage(Format::BGR16, 1, 1, 8, {0x21, 0x43, 0x65, 0x87, 0xa9, 0xcb, 0xde, 0xad});
    assert(sampleAnalysisPixel(bgr, 0, 0, Channel::Red) == 52137);
    assert(sampleAnalysisPixel(bgr, 0, 0, Channel::Green) == 34661);
    assert(sampleAnalysisPixel(bgr, 0, 0, Channel::Blue) == 17185);
    const auto luma = sampleAnalysisPixel(bgr, 0, 0, Channel::Luma);
    assert(luma && std::abs(*luma - 37894.060) < 1e-9);
    assert(!sampleAnalysisPixel(bgr, 0, 0, Channel::Alpha));
    // Reusing a bound reader across rows preserves BGR ordering and source
    // precision while ignoring the bytes between rows.
    using GraphicsCpu::detail::AnalysisPixelReader;
    const auto bgr8 = encodedImage(Format::BGR8, 1, 2, 4, {181, 73, 19, 245, 91, 37, 201, 247});
    const AnalysisPixelReader bgrLuma(bgr8, Channel::Luma);
    assert(bgrLuma && std::abs(bgrLuma.sampleInBounds(0, 0) - 69.166) < 1e-9
           && std::abs(bgrLuma.sampleInBounds(0, 1) - 92.192) < 1e-9);
    assert(!AnalysisPixelReader(bgr8, Channel::Alpha));
    const auto rgba = encodedImage(Format::RGBa8, 1, 1, 4, {201, 37, 91, 5});
    assert(sampleAnalysisPixel(rgba, 0, 0, Channel::Alpha) == 5);

    const auto yuyv = encodedImage(Format::YCbCr422_8, 4, 1, 10, {17, 71, 29, 103, 41, 59, 53, 127, 248, 249});
    const auto uyvy = encodedImage(Format::YCbCr422_8_CbYCrY, 4, 1, 10, {71, 17, 103, 29, 59, 41, 127, 53, 246, 247});
    for (auto source : {&yuyv, &uyvy}) {
        assert(sampleAnalysisPixel(*source, 1, 0, Channel::Luma) == 29);
        assert(sampleAnalysisPixel(*source, 1, 0, Channel::ChromaBlue) == 71);
        assert(sampleAnalysisPixel(*source, 1, 0, Channel::ChromaRed) == 103);
        assert(sampleAnalysisPixel(*source, 3, 0, Channel::Luma) == 53);
        assert(sampleAnalysisPixel(*source, 3, 0, Channel::ChromaBlue) == 59);
        assert(sampleAnalysisPixel(*source, 3, 0, Channel::ChromaRed) == 127);
        assert(!sampleAnalysisPixel(*source, 3, 0, Channel::Red));
        const AnalysisPixelReader y(*source, Channel::Luma), cb(*source, Channel::ChromaBlue),
            cr(*source, Channel::ChromaRed);
        assert(y && cb && cr);
        assert(y.sampleInBounds(0, 0) == 17 && y.sampleInBounds(1, 0) == 29
               && y.sampleInBounds(2, 0) == 41 && y.sampleInBounds(3, 0) == 53);
        assert(cb.sampleInBounds(0, 0) == 71 && cb.sampleInBounds(1, 0) == 71
               && cb.sampleInBounds(2, 0) == 59 && cb.sampleInBounds(3, 0) == 59);
        assert(cr.sampleInBounds(0, 0) == 103 && cr.sampleInBounds(1, 0) == 103
               && cr.sampleInBounds(2, 0) == 127 && cr.sampleInBounds(3, 0) == 127);
    }

    const auto signedWords = image<std::int32_t>(Format::Data32s, 1, 1, 4,
        {(std::numeric_limits<std::int32_t>::min)()});
    assert(sampleAnalysisPixel(signedWords, 0, 0, Channel::Raw) == -2147483648.0);
    const auto floats = image<float>(Format::Mono32f, 3, 1, 12,
        {-0.25F, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()});
    assert(sampleAnalysisPixel(floats, 0, 0, Channel::Raw) == -0.25);
    const auto infinite = sampleAnalysisPixel(floats, 1, 0, Channel::Raw);
    const auto nan = sampleAnalysisPixel(floats, 2, 0, Channel::Raw);
    assert(infinite && std::isinf(*infinite) && nan && std::isnan(*nan));
    assert(!sampleAnalysisPixel(floats, 2, 0, Channel::Luma));
}

void analyzePaddedAndExact()
{
    auto mono = image<std::uint8_t>(GraphicsPixelFormat::Mono8, 2, 2, 5, {1, 3, 5, 9});
    const auto stats = GraphicsCpu::analyze(mono);
    assert(stats);
    const auto& result = stats.value();
    assert(result.total == 4 && result.count == 4);
    assert(result.minimum == 1.0 && result.maximum == 9.0 && result.mean == 4.5);
    assert(std::abs(result.stddev - std::sqrt(8.75)) < 1e-12);
    assert(result.histogram.discreteUnitBins && result.binCounts.size() == 256);
    assert(result.binCounts[1] == 1 && result.binCounts[3] == 1
        && result.binCounts[5] == 1 && result.binCounts[9] == 1 && result.binCounts[254] == 0);

    const auto wide = image<std::uint32_t>(GraphicsPixelFormat::Mono32, 2, 1, 12,
                                          {16777216U, 16777217U});
    const auto exact = GraphicsCpu::analyze(wide);
    assert(exact && exact.value().minimum == 16777216.0 && exact.value().maximum == 16777217.0);
    assert(exact.value().mean == 16777216.5 && exact.value().binCounts == std::vector<std::uint64_t>({1, 1}));

    const auto signedImage = image<std::int32_t>(GraphicsPixelFormat::Data32s, 2, 1, 12, {-7, 4});
    const auto signedStats = GraphicsCpu::analyze(signedImage, HistogramBinMode::FixedCount, 4);
    assert(signedStats && signedStats.value().minimum == -7.0 && signedStats.value().maximum == 4.0);
    assert(signedStats.value().binCounts.size() == 4 && signedStats.value().mean == -1.5);

    assert(GraphicsCpu::analyze(GraphicsImageHandle()).error() == GraphicsFrameError::InvalidInput);
}

void countInvalidFloatSamples()
{
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto floats = image<float>(GraphicsPixelFormat::Mono32f, 2, 2, 13, {-2, nan, infinity, 5});
    const auto stats = GraphicsCpu::analyze(floats);
    assert(stats && stats.value().total == 4 && stats.value().count == 2);
    assert(stats.value().minimum == -2.0 && stats.value().maximum == 5.0);
    assert(stats.value().mean == 1.5 && stats.value().stddev == 3.5);
    assert(stats.value().histogram.observedDomain);
    assert(std::accumulate(stats.value().binCounts.begin(), stats.value().binCounts.end(), 0ULL) == 2);

    const auto allInvalid = image<float>(GraphicsPixelFormat::Mono32f, 2, 1, 9, {nan, infinity});
    const auto empty = GraphicsCpu::analyze(allInvalid);
    assert(empty && empty.value().total == 2 && empty.value().count == 0);
    assert(!empty.value().histogram.valid && empty.value().binCounts.empty());
    assert(empty.value().histogram.binIndex(0.0) == -1);
}

void measureNativeScalarRectangles()
{
    const auto padded = image<std::uint8_t>(GraphicsPixelFormat::Mono8, 4, 3, 7,
        {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
    const auto rotated = GraphicsCpu::measureRectangle(padded, {0, 1, 3, 1.5, 45}).value();
    // Row-major samples [1, 5, 6, 9, 10], not any of the 0xFE padding.
    assert(rotated.total == 5 && rotated.count == 5 && rotated.minimum == 1 && rotated.maximum == 10);
    assert(std::abs(rotated.mean - 6.2) < 1e-12 && std::abs(rotated.stddev - std::sqrt(10.16)) < 1e-12);
    const auto wrapped = GraphicsCpu::measureRectangle(padded, {0, 1, 3, 1.5, 405}).value();
    const auto counterClockwise = GraphicsCpu::measureRectangle(padded, {0, 1, 3, 1.5, -45}).value();
    assert(wrapped.mean == rotated.mean && wrapped.stddev == rotated.stddev);
    assert(counterClockwise.count == 5 && std::abs(counterClockwise.mean - 4.6) < 1e-12);

    const auto edge = GraphicsCpu::measureRectangle(padded, {0, 0, 2, 2, 0}).value();
    assert(edge.count == 4 && edge.minimum == 1 && edge.maximum == 6 && edge.mean == 3.5);
    const auto empty = GraphicsCpu::measureRectangle(padded, {-25, 0, 2, 2, 0}).value();
    assert(empty.total == 0 && empty.count == 0 && empty.minimum == 0 && empty.maximum == 0);
    const auto enormous = GraphicsCpu::measureRectangle(padded, {1.5, 1, 1e100, 1e100, 0}).value();
    assert(enormous.total == 12 && enormous.mean == 6.5);

    const auto nan = (std::numeric_limits<double>::quiet_NaN)();
    const auto inf = (std::numeric_limits<double>::infinity)();
    const auto fallback = GraphicsCpu::measureRectangle(padded, {50, 1, nan, 1, nan}).value();
    assert(fallback.total == 4 && fallback.mean == 6.5);
    // Positive infinity keeps the supplied center but falls back in extent,
    // unlike NaN. Neither case is allowed to read outside the source.
    assert(GraphicsCpu::measureRectangle(padded, {50, 1, inf, 1, 0}).value().total == 0);

    auto samples = paddedImage<std::uint16_t>(GraphicsPixelFormat::Mono16, 2, 1, 7, {0x1234, 0xff00});
    samples.significantBits = 12;
    const auto mono = publishedImage(samples);
    const auto exact16 = GraphicsCpu::measureRectangle(mono, {}).value();
    assert(exact16.minimum == 0x1234 && exact16.maximum == 0xff00);
    const auto wide = image<std::uint32_t>(GraphicsPixelFormat::Mono32, 2, 1, 12, {16777216U, 16777217U});
    const auto exact32 = GraphicsCpu::measureRectangle(wide, {}).value();
    assert(exact32.minimum == 16777216.0 && exact32.maximum == 16777217.0 && exact32.mean == 16777216.5);
    const auto signedImage = image<std::int32_t>(GraphicsPixelFormat::Data32s, 2, 1, 12, {-7, 4});
    assert(GraphicsCpu::measureRectangle(signedImage, {}).value().mean == -1.5);
    const auto floating = image<float>(GraphicsPixelFormat::Mono32f, 2, 2, 13,
        {-2.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 5.0f});
    const auto partial = GraphicsCpu::measureRectangle(floating, {}).value();
    assert(partial.total == 4 && partial.count == 2 && partial.mean == 1.5 && partial.stddev == 3.5);
    const double large = 1e308;
    for (const double magnitude : {large, 1e-300, std::numeric_limits<double>::max()}) {
        const auto measured = image<double>(GraphicsPixelFormat::Data64f, 2, 1, 16,
            {-magnitude, magnitude});
        const auto stats = GraphicsCpu::measureRectangle(measured, {}).value();
        assert(stats.count == 2 && stats.total == 2 && stats.mean == 0);
        assert(std::isfinite(stats.stddev) && std::abs(stats.stddev / magnitude - 1) < 1e-14);
    }
    const auto sameSign = image<double>(GraphicsPixelFormat::Data64f, 2, 1, 16, {large, large});
    const auto sameSignStats = GraphicsCpu::measureRectangle(sameSign, {}).value();
    assert(sameSignStats.count == 2 && sameSignStats.mean == large && sameSignStats.stddev == 0);
    const auto invalidOnly = GraphicsCpu::measureRectangle(floating, {1, 0, 0.5, 0.5, 0}).value();
    assert(invalidOnly.total == 1 && invalidOnly.count == 0 && invalidOnly.mean == 0);

    assert(GraphicsCpu::measureRectangle(GraphicsImageHandle(), {}).error() == GraphicsFrameError::InvalidInput);
}

void measureCalibratedRangeFields()
{
    constexpr auto millimeters = GraphicsLengthUnit::Millimeter;
    RangeSamples range;
    range.width = 2;
    range.height = 2;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xScale = 250.0;
    range.yScale = 500.0;
    range.z.scale = 2.0;
    range.z.offset = -50.0;
    range.zValues = {100.0f, std::numeric_limits<float>::quiet_NaN(), 300.0f, 400.0f};
    range.validMask = {1, 1, 0, 1};
    range.intensityValues = {10, 20, 30, 40};
    range.intensityValidMask = {0, 1, 1, 0};
    range.confidenceValues = {1, 2, 3, 4};
    range.confidenceValidMask = {0, 0, 1, 0};
    range.scalarValues = {{"Width", {0.5F, 1.5F, 2.5F, 3.5F}, {}}, {"Reflectance", {7, 8, 9, 10}, {}}};
    const auto handle = publishedRange(range);

    const auto calibrated = GraphicsCpu::measureRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Range, millimeters, {}).value();
    assert(calibrated.total == 4 && calibrated.count == 2);
    assert(std::abs(calibrated.minimum - 0.15) < 1e-7 && std::abs(calibrated.maximum - 0.75) < 1e-7);
    assert(std::abs(calibrated.mean - 0.45) < 1e-7 && std::abs(calibrated.stddev - 0.3) < 1e-7);
    const auto intensity = GraphicsCpu::measureRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Intensity, millimeters, {}).value();
    const auto confidence = GraphicsCpu::measureRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Confidence, millimeters, {}).value();
    assert(intensity.total == 4 && intensity.count == 2 && intensity.mean == 25 && intensity.stddev == 5);
    assert(confidence.total == 4 && confidence.count == 1 && confidence.mean == 3);
    const auto excluded = GraphicsCpu::measureRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Range, millimeters, {20, 20, 1, 1, 0}).value();
    assert(excluded.total == 0 && excluded.count == 0);
    RangeSamples withoutIntensity = range;
    withoutIntensity.intensityValues = {};
    withoutIntensity.intensityValidMask = {};
    const auto absent = GraphicsCpu::measureRectangle(GraphicsRangeReader(publishedRange(withoutIntensity)),
        RangeFrameChannel::Intensity, millimeters, {}).value();
    assert(absent.total == 4 && absent.count == 0);
    // A scalar field is found by its name, wherever it is.
    const auto reflectance = GraphicsCpu::measureRectangle(GraphicsRangeReader(handle), RangeFrameChannel::scalar("Reflectance"),
                                                           millimeters, {}).value();
    assert(reflectance.count == 4 && reflectance.mean == 8.5 && reflectance.minimum == 7 && reflectance.maximum == 10);
    const auto unknown = GraphicsCpu::measureRectangle(GraphicsRangeReader(handle), RangeFrameChannel::scalar("Unknown"),
                                                       millimeters, {}).value();
    assert(unknown.total == 4 && unknown.count == 0);
    RangeSamples wrongSize = range;
    wrongSize.width = 3;
    assert(GraphicsCpu::measureRectangle(GraphicsRangeReader(publishedRange(wrongSize)), RangeFrameChannel::Range, millimeters, {}).error()
        == GraphicsFrameError::InvalidInput);
}

void composeCroppedOverlapAndLifetime()
{
    auto a = image<std::uint8_t>(GraphicsPixelFormat::Mono8, 3, 2, 5, {1, 2, 3, 4, 5, 6});
    auto b = image<std::uint8_t>(GraphicsPixelFormat::Mono8, 2, 2, 3, {11, 12, 13, 14});
    const auto* aBacking = imageBytes(a).data();
    const auto* bBacking = imageBytes(b).data();
    const GraphicsCpu::ImagePlacement first{{1, 0, 2, 2}, 0, 0}, second{{0, 0, 2, 2}, 1, 1};
    GraphicsEngine engine({1024});
    auto owner = engine.registerProducer({"compose test"}).value();
    assert(engine.stats().managedBytes == 0);
    auto result = GraphicsCpu::compose(owner.context(), 4, 3, a, first, b, second);
    assert(result);
    auto composite = std::move(result).value();
    const std::uint8_t expected[] = {2, 3, 0, 0, 5, 11, 12, 0, 0, 13, 14, 0};
    assert(GraphicsImageReader(composite).stride == 4 && imageBytes(composite).size() == sizeof(expected));
    assert(std::memcmp(imageBytes(composite).data(), expected, sizeof(expected)) == 0);
    assert(imageBytes(composite).data() != aBacking && imageBytes(composite).data() != bBacking);
    assert(imageBytes(a).data() == aBacking && imageBytes(b).data() == bBacking && imageBytes(a).data()[6] == 5 && imageBytes(b).data()[0] == 11);
    assert(imageBytes(composite).allocation()->state() == GraphicsAllocationState::Published);
    assert(engine.stats().managedBytes > 0);
    owner = GraphicsProducer{};
    assert(composite && imageBytes(composite).data()[10] == 14);
    composite = {};
    assert(engine.stats().managedBytes == 0);
}

void failCompositionWithoutAllocatingOrMutatingInputs()
{
    const auto mono = image<std::uint8_t>(GraphicsPixelFormat::Mono8, 2, 2, 4, {1, 2, 3, 4});
    const auto wide = image<std::uint16_t>(GraphicsPixelFormat::Mono16, 2, 2, 6, {4, 3, 2, 1});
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
    assert(imageBytes(mono)[0] == 1 && imageBytes(mono)[5] == 4);
}

void measureLargeOffsetTinyRangeAndTightRectangle()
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
    const GraphicsCpu::RectangleRoi all{0.5, 0.0, 2.0, 1.0, 0.0};
    const auto millimeters = GraphicsCpu::measureRectangle(
        GraphicsRangeReader(handle), RangeFrameChannel::Range, GraphicsLengthUnit::Millimeter, all).value();
    assert(millimeters.count == 2);
    assert(std::abs(millimeters.minimum - 1000.0) < 1e-12);
    assert(std::abs(millimeters.maximum - 1000.000001) < 1e-12);
    assert(std::abs((millimeters.mean - 1000.0) - 0.0000005) < 1e-12);
    const auto nanometers = GraphicsCpu::measureRectangle(
        GraphicsRangeReader(handle), RangeFrameChannel::Range, GraphicsLengthUnit::Nanometer, all).value();
    assert(std::abs(nanometers.minimum - 1.0e9) < 1e-6);
    assert(std::abs(nanometers.maximum - (1.0e9 + 1.0)) < 1e-6);

    // A tiny ROI over a large image keeps the exact source sample at its edge
    // and finds no samples outside the image.
    std::vector<std::uint8_t> pattern(64U * 32U);
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 64; ++x)
            pattern[static_cast<std::size_t>(y) * 64U + static_cast<std::size_t>(x)]
                = static_cast<std::uint8_t>((x + y) & 0xff);
    const auto large = image<std::uint8_t>(GraphicsPixelFormat::Mono8, 64, 32, 64, pattern);
    const auto corner = GraphicsCpu::measureRectangle(large, {63.0, 31.0, 1.0, 1.0, 0.0}).value();
    assert(corner.count == 1 && corner.mean == ((63 + 31) & 0xff));
    const auto outside = GraphicsCpu::measureRectangle(large, {200.0, 200.0, 1.0, 1.0, 0.0}).value();
    assert(outside.total == 0 && outside.count == 0);
}
}

void testUnpackImageCodes();
void testLowBitMonoSource();
void testSignedMonoSource();
void testDemosaicBayer();
void testDemosaicBayerPackings();

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--standard-ycbcr420")
    {
        testCpuYcbcr420Source();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--standard-bgr-aligned")
    {
        testCpuBgrAlignedSource();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--standard-rgb-planar")
    {
        testCpuRgbPlanarSource();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--standard-rgb-word-planar")
    {
        testCpuRgbWordPlanarSource();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--standard-signed-mono")
    {
        testSignedMonoSource();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--standard-low-bit-mono")
    {
        testLowBitMonoSource();
        return 0;
    }
    prepareExactScalarSurfaceCoordinatesAndSamples();
    interpolatePrivateBayerRowsWithOddBorders();
    readsImageChannels();
    readsNativeAnalysisCodesWithoutDisplayScaling();
    analyzePaddedAndExact();
    testCpuColorDecode();
    countInvalidFloatSamples();
    measureNativeScalarRectangles();
    measureCalibratedRangeFields();
    composeCroppedOverlapAndLifetime();
    failCompositionWithoutAllocatingOrMutatingInputs();
    measureLargeOffsetTinyRangeAndTightRectangle();
    testUnpackImageCodes();
    testLowBitMonoSource();
    testSignedMonoSource();
    testDemosaicBayer();
    testDemosaicBayerPackings();
}
