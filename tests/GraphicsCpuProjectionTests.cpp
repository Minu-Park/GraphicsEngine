#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsImageFixture.h"
#include "data/GraphicsCpuProjection.h"
#include "data/detail/GraphicsProjectionSampling.h"
#include "GraphicsResourceFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>

using GraphicsCpu::projectRectangle;
constexpr auto um = GraphicsLengthUnit::Micrometer;

namespace {
template<class T>
GraphicsSpan<T> store(std::initializer_list<T> data)
{
    GraphicsFrameAssembler builder;
    auto reservation = builder.reserve<T>(data.size());
    assert(reservation);
    std::copy(data.begin(), data.end(), reservation.value().data());
    return builder.seal(std::move(reservation).value());
}

template <typename T>
GraphicsImageHandle padded(GraphicsPixelFormat format, int width, int height, int stride, const T* values, std::size_t rowBytes)
{
    const std::vector<T> rows(values, values + rowBytes / sizeof(T) * static_cast<std::size_t>(height));
    auto result = publishedImage(paddedImage(format, width, height, stride, rows));
    assert(result);
    return result;
}

void preservesNativeIntegersAndCounts()
{
    // Adjacent codes above Float32's exact-integer envelope and poisoned row padding.
    const std::uint32_t data[] = {16777216, 16777217, 16777218, 16777219};
    const auto image = padded(GraphicsPixelFormat::Mono32, 2, 2, 13, data, 8);
    const auto result = projectRectangle(image, {0.5, 0.5, 2, 2, 0});
    assert(result && !result->coordinateUnit && result->total == 4 && result->count == 4);
    const auto& x = result->horizontal;
    const auto& y = result->vertical;
    assert(x.bins.size() == 2 && y.bins.size() == 2);
    assert(x.bins[0].position == 0.5 && x.bins[1].position == 1.5);
    assert(x.bins[0].mean == 16777217 && x.bins[1].mean == 16777218);
    assert(y.bins[0].mean == 16777216.5 && y.bins[1].mean == 16777218.5);
    assert(x.bins[0].count == 2 && x.bins[0].total == 2);
    assert(x.statistics.count == 2 && x.statistics.total == 2
        && x.statistics.stddev == 0.5 && x.statistics.mean == 16777217.5);
    const auto empty = projectRectangle(image, {20, 20, 2, 2, 45});
    assert(empty && empty->total == 0 && empty->horizontal.bins.empty());

    const std::uint8_t words[] = {0, 1, 255, 255, 1, 1, 253, 255};
    const auto mono16 = padded(GraphicsPixelFormat::Mono16, 2, 2, 7, words, 4);
    const auto sixteen = projectRectangle(mono16, {0.5, 0.5, 2, 2, 0});
    assert(sixteen && sixteen->horizontal.bins[0].mean == 256.5
        && sixteen->horizontal.bins[1].mean == 65534);
    assert(!projectRectangle(GraphicsImageHandle(), {}));
}

void separatesBinStatisticsAndInvalidSamples()
{
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const auto inf = std::numeric_limits<float>::infinity();
    const float data[] = {1, nan, 9, inf, 3, 8};
    const auto image = padded(GraphicsPixelFormat::Mono32f, 3, 2, 13, data, 12);
    const auto result = projectRectangle(image, {1, 0.5, 3, 2, 0});
    assert(result && result->total == 6 && result->count == 4);
    const auto& x = result->horizontal;
    assert(x.bins[0].mean == 1 && x.bins[0].count == 1 && x.bins[0].total == 2);
    assert(x.bins[1].mean == 3 && x.bins[1].count == 1 && x.bins[1].total == 2);
    assert(x.bins[2].mean == 8.5 && x.bins[2].count == 2 && x.bins[2].total == 2);
    assert(x.statistics.total == 3 && x.statistics.count == 3 && std::abs(x.statistics.mean - 12.5 / 3) < 1.0e-12);
    const auto& y = result->vertical;
    assert(y.bins[0].mean == 5 && y.bins[1].mean == 5.5 && y.statistics.mean == 5.25);
}

void extremeFiniteBinsRetainMeansAndStatistics()
{
    const double large = 1e308;
    const double constant[] = {large, large, large, large};
    const auto image = padded(GraphicsPixelFormat::Data64f, 2, 2, 16, constant, 16);
    const auto projected = projectRectangle(image, {0.5, 0.5, 2, 2, 0});
    assert(projected && projected->count == 4 && projected->total == 4);
    for (const auto* axis : {&projected->horizontal, &projected->vertical}) {
        assert(axis->bins.size() == 2);
        for (const auto& bin : axis->bins)
            assert(bin.count == 2 && bin.total == 2 && bin.mean == large);
        assert(axis->statistics.count == 2 && axis->statistics.mean == large
            && axis->statistics.stddev == 0);
    }
    const double mixed[] = {-large, large, -large, large};
    const auto signedImage = padded(GraphicsPixelFormat::Data64f, 2, 2, 16, mixed, 16);
    const auto signedProjection = projectRectangle(signedImage, {0.5, 0.5, 2, 2, 0});
    assert(signedProjection && signedProjection->count == 4);
    assert(signedProjection->horizontal.bins[0].mean == -large);
    assert(signedProjection->horizontal.bins[1].mean == large);
    assert(signedProjection->horizontal.statistics.count == 2);
    assert(signedProjection->horizontal.statistics.mean == 0);
    assert(signedProjection->horizontal.statistics.stddev == large);
    assert(signedProjection->vertical.bins[0].mean == 0);
    assert(signedProjection->vertical.bins[1].mean == 0);
    const double max = std::numeric_limits<double>::max();
    const double cancellation[] = {max, 1e-300, max, 1e-300, -max, 1e-300, -max, 1e-300};
    const auto variedImage = padded(GraphicsPixelFormat::Data64f, 2, 4, 16, cancellation, 16);
    const auto varied = projectRectangle(variedImage, {0.5, 1.5, 2, 4, 0});
    assert(varied && varied->count == 8);
    assert(varied->horizontal.bins[0].count == 4 && varied->horizontal.bins[0].mean == 0);
    assert(varied->horizontal.bins[1].count == 4 && varied->horizontal.bins[1].mean == 1e-300);

}

void calibratedAxesRetainIndependentFieldMasks()
{
    RangeSamples frame;
    frame.width = frame.height = 3;
    frame.lengthUnit = um;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    frame.xValues = {100, 103, 106, 92, 95, 98, 84, 87, 90};
    frame.yValues = {50, 54, 58, 56, 60, 64, 62, 66, 70};
    frame.zValues = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    frame.validMask = {0, 1, 1, 1, 1, 1, 1, 1, 1};
    frame.intensityValues = {101, 102, 103, 104, 105, 106, 107, 108, 109};
    frame.intensityValidMask = {1, 1, 1, 0, 1, 1, 1, 1, 1};
    frame.confidenceValues = {301, 302, 303, 304, 305, 306, 307, 308, 309};
    frame.confidenceValidMask = {0, 0, 0, 0, 0, 0, 0, 0, 0};
    const auto handle = publishedRange(frame);
    const GraphicsCpu::RectangleRoi rotated{1, 1, 3, 3, 90};
    const auto physical = projectRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Range, um, rotated);
    assert(physical && physical->coordinateUnit == um && physical->total == 9 && physical->count == 8);
    const auto& x = physical->horizontal.bins;
    const auto& y = physical->vertical.bins;
    assert(x.size() == 3 && y.size() == 3);
    assert(x[0].position == 5 && x[1].position == 15 && x[2].position == 25);
    assert(y[0].position == 2.5 && y[1].position == 7.5 && y[2].position == 12.5);
    assert(x[0].mean == 2.5 && x[2].mean == 8 && x[0].count == 2 && x[0].total == 3);
    assert(y[0].mean == 6 && y[1].mean == 5 && y[2].mean == 5.5);

    const auto intensity = projectRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Intensity, um, rotated);
    assert(intensity && intensity->coordinateUnit == um && intensity->count == 8);
    assert(intensity->horizontal.bins[0].mean == 102 && intensity->horizontal.bins[1].mean == 105.5);
    const auto confidence = projectRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Confidence, um, rotated);
    assert(confidence && confidence->coordinateUnit == um && confidence->total == 9 && confidence->count == 0);
    assert(confidence->vertical.statistics.total == 3 && confidence->vertical.statistics.count == 0);
    assert(std::isnan(confidence->vertical.bins[1].mean));

    const auto nan = std::numeric_limits<float>::quiet_NaN();
    RangeSamples nanFrame = frame;
    nanFrame.xValues = {100, 103, 106, 92, 95, 98, 84, 87, nan};
    const auto fallback = projectRectangle(GraphicsRangeReader(publishedRange(nanFrame)), RangeFrameChannel::Range, um, rotated);
    assert(fallback && !fallback->coordinateUnit && fallback->count == physical->count);
    for (unsigned i = 0; i < 3; ++i) {
        assert(fallback->horizontal.bins[i].position == i + 0.5);
        assert(fallback->vertical.bins[i].position == i + 0.5);
        assert(fallback->horizontal.bins[i].mean == x[i].mean);
        assert(fallback->vertical.bins[i].mean == y[i].mean);
    }
}

void calibratedBoundaryPreservesPhysicalDirections()
{
    RangeSamples frame;
    frame.width = frame.height = 3;
    frame.lengthUnit = um;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    frame.xValues = {100, 103, 106, 92, 95, 98, 84, 87, 90};
    frame.yValues = {50, 54, 58, 56, 60, 64, 62, 66, 70};
    frame.zValues = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    const auto handle = publishedRange(frame);
    const auto result = projectRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Range, um, {2, 2, 5, 5, 0});
    assert(result && result->coordinateUnit == um && result->count == 9);
    const auto& x = result->horizontal.bins;
    const auto& y = result->vertical.bins;
    assert(x.size() == 5 && y.size() == 5);
    for (unsigned i = 0; i < 3; ++i) {
        assert(std::abs(x[i].position - (2.5 + i * 5.0)) < 1e-9);
        assert(std::abs(y[i].position - (5.0 + i * 10.0)) < 1e-9);
    }

    // The analytic affine basis is u=(3,4), v=(-8,6). Check the
    // physically directed coordinate of every populated bin independently
    // of which grid neighbor the production path selected.
    for (const auto roi : {GraphicsCpu::RectangleRoi{2.5, 2, 5, 5, 0},
                          GraphicsCpu::RectangleRoi{-0.5, 0, 5, 5, 0},
                          GraphicsCpu::RectangleRoi{2, 1, 5, 5, 45},
                          GraphicsCpu::RectangleRoi{2, 0, 5, 5, 45},
                          GraphicsCpu::RectangleRoi{1, 1, 5, 5, 45}}) {
        const auto actual = projectRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Range, um, roi);
        const bool rotated = roi.angleDegrees != 0;
        const auto expected = GraphicsCpu::detail::projectRectangleSamples(roi, 3, 3,
            [](int, int) { return 1.0; }, um, [rotated](int x, int y) {
                if (!rotated) return std::pair{5.0 * x, 10.0 * y};
                return std::pair{(25.0 * x + 100.0 * y) / std::sqrt(125.0),
                                 (-25.0 * x + 100.0 * y) / std::sqrt(125.0)};
            });
        assert(actual && actual->coordinateUnit == um && actual->total == expected.total);
        for (const auto& [got, want] : {std::pair{&actual->horizontal, &expected.horizontal},
                                       std::pair{&actual->vertical, &expected.vertical}}) {
            assert(got->bins.size() == want->bins.size());
            for (size_t i = 0; i < got->bins.size(); ++i) {
                const double position = want->bins[i].position;
                if (std::isnan(position)) assert(std::isnan(got->bins[i].position));
                else assert(std::abs(got->bins[i].position - position) < 1e-9);
            }
        }
    }
}

void handlesUnevenSpacingAndPhysicallyUnsupportedBins()
{
    RangeSamples frame;
    frame.width = 3;
    frame.height = 1;
    frame.lengthUnit = um;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    frame.xValues = {0, 2, 7};
    frame.yValues = {100, 100, 100};
    frame.zValues = {1, 2, 3};
    const auto handle = publishedRange(frame);
    const auto result = projectRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Range, um, {1, 0, 5, 1, 0});
    assert(result && result->coordinateUnit == um && result->total == 3);
    const auto& x = result->horizontal.bins;
    assert(x.size() == 5 && std::isnan(x.front().position) && std::isnan(x.back().position));
    assert(x[1].position == 1 && x[2].position == 3 && x[3].position == 8);
    assert(x.front().total == 0 && x.back().count == 0 && std::isnan(x.back().mean));
    assert(result->vertical.bins.front().position == 0);
}

void calibratedUniformProjectionUsesTheActualRoiAngle()
{
    RangeSamples frame;
    frame.width = frame.height = 3;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.xScale = frame.yScale = 1.0;
    frame.zValues = {1, 2, 3, 4, 5, 6, 7, 8, 9};

    // At 20 degrees, a 3 x 1 rectangle has exactly the three middle-row
    // samples, one per local X bin. Its 1 x 3 counterpart has exactly the
    // three middle-column samples, one per local Y bin.
    constexpr double angle = 20.0;
    constexpr double radians = angle * 3.14159265358979323846 / 180.0;
    const double cosine = std::cos(radians);
    const double sine = std::sin(radians);
    const auto check = [&](double rotation, bool horizontal, double expectedSpacing) {
        const GraphicsCpu::RectangleRoi roi{1, 1, horizontal ? 3.0 : 1.0,
            horizontal ? 1.0 : 3.0, rotation};
        const auto handle = publishedRange(frame);
        const auto result = projectRectangle(GraphicsRangeReader(handle), RangeFrameChannel::Range,
                                             GraphicsLengthUnit::Millimeter, roi);
        assert(result && result->coordinateUnit == GraphicsLengthUnit::Millimeter
            && result->total == 3 && result->count == 3);
        const auto& axis = horizontal ? result->horizontal : result->vertical;
        assert(axis.bins.size() == 3);
        for (std::size_t i = 0; i < axis.bins.size(); ++i) {
            const auto& bin = axis.bins[i];
            assert(bin.count == 1 && bin.total == 1);
            assert(bin.mean == (horizontal ? 4.0 + i : 2.0 + 3.0 * i));
            const double expected = (static_cast<double>(i) + 0.5) * expectedSpacing;
            if (std::abs(bin.position - expected) >= 1e-12)
                std::fprintf(stderr, "rotated ROI bin %zu: actual %.15g mm, expected %.15g mm\n",
                             i, bin.position, expected);
            assert(std::abs(bin.position - expected) < 1e-12);
        }
    };
    // The physical projection of a one-millimetre grid step onto the
    // selected unit axis has length cos(20 degrees), not one millimetre.
    for (const double rotation : {angle, -angle}) {
        check(rotation, true, cosine);
        check(rotation, false, cosine);
    }

    // The same ROI geometry in an anisotropic calibration: physical local
    // directions have components (2*cos, sin) and (-2*sin, cos).
    // A reversed X calibration changes the direction of both the local
    // axis and the physical step, not the positive distance along the axis.
    for (const double pitch : {2.0, -2.0}) {
        frame.xScale = pitch;
        check(angle, true, 4.0 * cosine / std::sqrt(4.0 * cosine * cosine + sine * sine));
        check(angle, false, cosine / std::sqrt(4.0 * sine * sine + cosine * cosine));
    }
}

void calibratedProjectionKeepsNanometrePitchAtOffset()
{
    RangeSamples frame;
    frame.width = 2;
    frame.height = 1;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xOffset = 1000.0;
    frame.xScale = 1.0e-6;
    frame.yOffset = 2000.0;
    frame.yScale = 1.0e-6;
    frame.z.offset = 1000.0;
    frame.z.scale = 1.0e-6;
    frame.zValues = {0.0F, 1.0F};
    const auto handle = publishedRange(frame);
    const auto result = projectRectangle(
        GraphicsRangeReader(handle), RangeFrameChannel::Range, GraphicsLengthUnit::Millimeter, {0.5, 0.0, 2.0, 1.0, 0.0});
    assert(result && result->coordinateUnit == GraphicsLengthUnit::Millimeter);
    assert(result->total == 2 && result->count == 2);
    assert(result->horizontal.bins.size() == 2);
    assert(std::abs(result->horizontal.bins[0].mean - 1000.0) < 1e-12);
    assert(std::abs(result->horizontal.bins[1].mean - 1000.000001) < 1e-12);
    assert(std::abs(std::abs(result->horizontal.bins[1].position - result->horizontal.bins[0].position) - 1.0e-6) < 1e-12);
    assert(std::abs(result->vertical.bins[0].mean - 1000.0000005) < 1e-12);
}
} // namespace

int main()
{
    preservesNativeIntegersAndCounts();
    separatesBinStatisticsAndInvalidSamples();
    extremeFiniteBinsRetainMeansAndStatistics();
    calibratedAxesRetainIndependentFieldMasks();
    calibratedBoundaryPreservesPhysicalDirections();
    handlesUnevenSpacingAndPhysicallyUnsupportedBins();
    calibratedUniformProjectionUsesTheActualRoiAngle();
    calibratedProjectionKeepsNanometrePitchAtOffset();
}
