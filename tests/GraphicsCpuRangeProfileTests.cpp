#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsCpuRangeProfile.h"
#include "GraphicsResourceFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

using GraphicsCpu::profileRangeLine;
constexpr auto mm = GraphicsLengthUnit::Millimeter;

namespace {

template<class T>
GraphicsSpan<T> span(const std::array<T, 15>& data)
{
    GraphicsFrameAssembler builder;
    auto reservation = builder.reserve<T>(data.size());
    assert(reservation);
    std::copy(data.begin(), data.end(), reservation.value().data());
    return builder.seal(std::move(reservation).value());
}

RangeSamples diagonal(bool missingPhysical = false)
{
    // The rounded path (0,0) -> (4,2) visits indices 0,6,7,13,14.
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    std::array<float, 15> z{}, x{}, y{}, intensity{}, confidence{};
    std::array<std::uint8_t, 15> zMask, intensityMask, confidenceMask;
    zMask.fill(1);
    intensityMask.fill(1);
    confidenceMask.fill(1);
    z[0] = 2; z[6] = 500; z[7] = 6; z[13] = nan; z[14] = 14;
    x[6] = missingPhysical ? nan : 3000.f; x[7] = 3000.f;
    y[6] = y[7] = y[13] = 4000.f;
    zMask[6] = intensityMask[7] = confidenceMask[14] = 0;
    for (std::size_t i = 0; i < intensity.size(); ++i) {
        intensity[i] = 50 + static_cast<float>(i);
        confidence[i] = 100 - static_cast<float>(i);
    }
    RangeSamples frame;
    frame.width = 5;
    frame.height = 3;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.z.scale = 250;
    frame.z.offset = 500;
    frame.zValues.assign(z.begin(), z.end());
    frame.xValues.assign(x.begin(), x.end());
    frame.yValues.assign(y.begin(), y.end());
    frame.intensityValues.assign(intensity.begin(), intensity.end());
    frame.confidenceValues.assign(confidence.begin(), confidence.end());
    frame.validMask.assign(zMask.begin(), zMask.end());
    frame.intensityValidMask.assign(intensityMask.begin(), intensityMask.end());
    frame.confidenceValidMask.assign(confidenceMask.begin(), confidenceMask.end());
    return frame;
}

void roundedCalibratedPath()
{
    const auto handle = publishedRange(diagonal());
    const auto forward = profileRangeLine(GraphicsRangeReader(handle), RangeFrameChannel::Range, mm, {0, 0, 4, 2});
    assert(forward && forward->distanceUnit == mm && forward->endpoints);
    assert(forward->distance == std::vector<double>({0, 5, 5, 8, 12}));
    assert(forward->values.size() == 5 && forward->values[0] == 1 && std::isnan(forward->values[1])
        && forward->values[2] == 2 && std::isnan(forward->values[3]) && forward->values[4] == 4);
    const auto& stats = forward->statistics;
    assert(stats.total == 5 && stats.count == 3 && stats.minimum == 1 && stats.maximum == 4);
    assert(std::abs(stats.mean - 7. / 3.) < 1e-12 && std::abs(stats.stddev - std::sqrt(14.) / 3.) < 1e-12);

    const auto reverse = profileRangeLine(GraphicsRangeReader(handle), RangeFrameChannel::Range, mm, {4, 2, 0, 0});
    assert(reverse && reverse->distance == std::vector<double>({0, 4, 7, 7, 12}));
    assert(reverse->values[0] == 4 && std::isnan(reverse->values[1])
        && reverse->values[2] == 2 && std::isnan(reverse->values[3]) && reverse->values[4] == 1);
    assert(reverse->line.x1 == 4 && reverse->line.y1 == 2 && reverse->line.x2 == 0 && reverse->line.y2 == 0);
}

void missingPhysicalAndIndependentMasks()
{
    const auto handle = publishedRange(diagonal(true));
    const auto range = profileRangeLine(GraphicsRangeReader(handle), RangeFrameChannel::Range, mm, {0, 0, 4, 2});
    assert(range && !range->distanceUnit && !range->endpoints && range->distance.size() == 5);
    const double d = std::sqrt(2.);
    const double expected[] = {0., d, d + 1., 2. * d + 1., 2. * d + 2.};
    for (std::size_t i = 0; i < range->distance.size(); ++i)
        assert(std::abs(range->distance[i] - expected[i]) < 1e-12);
    assert(range->values[4] == 4 && std::isnan(range->values[1]));
    const auto intensity = profileRangeLine(GraphicsRangeReader(handle), RangeFrameChannel::Intensity, mm, {0, 0, 4, 2});
    assert(intensity && intensity->values[1] == 56 && std::isnan(intensity->values[2])
        && intensity->values[3] == 63 && intensity->statistics.count == 4);
    const auto confidence = profileRangeLine(GraphicsRangeReader(handle), RangeFrameChannel::Confidence, mm, {0, 0, 4, 2});
    assert(confidence && confidence->values[1] == 94 && confidence->values[3] == 87
        && std::isnan(confidence->values[4]) && confidence->statistics.count == 4);
}

void largeOffsetTinyPitchKeepsDistanceAndValues()
{
    RangeSamples frame;
    frame.width = 2;
    frame.height = 1;
    frame.lengthUnit = mm;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xOffset = 1000.0;
    frame.xScale = 1.0e-6;
    frame.yOffset = 2000.0;
    frame.yScale = 1.0e-6;
    frame.z.offset = 1000.0;
    frame.z.scale = 1.0e-6;
    frame.zValues = {0.0F, 1.0F};
    const auto handle = publishedRange(frame);
    const auto profile = profileRangeLine(GraphicsRangeReader(handle), RangeFrameChannel::Range, mm, {0, 0, 1, 0});
    assert(profile && profile->distanceUnit == mm && profile->endpoints);
    assert(profile->distance.size() == 2);
    assert(std::abs(profile->distance[0]) < 1e-15);
    assert(std::abs(profile->distance[1] - 1.0e-6) < 1e-12);
    assert(std::abs(profile->values[0] - 1000.0) < 1e-12);
    assert(std::abs(profile->values[1] - 1000.000001) < 1e-12);
    assert(std::abs((profile->endpoints->x2 - profile->endpoints->x1) - 1.0e-6) < 1e-12);
    assert(std::abs(profile->endpoints->x1 - 1000.0) < 1e-12);
}

void centerFallbackKeepsRequestedClampedEndpoints()
{
    auto frame = diagonal();
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xValues = {};
    frame.yValues = {};
    frame.xScale = 2000;
    frame.yScale = 3000;
    const auto handle = publishedRange(frame);
    const auto centered = profileRangeLine(GraphicsRangeReader(handle), RangeFrameChannel::Intensity, mm, {});
    assert(centered && centered->line.y1 == 1 && centered->line.y2 == 1);
    assert(centered->values.front() == 55 && centered->values.back() == 59);
    assert(centered->endpoints && centered->endpoints->x1 == 0 && centered->endpoints->y1 == 3
        && centered->endpoints->x2 == 8 && centered->endpoints->y2 == 3);
    const auto collapsed = profileRangeLine(GraphicsRangeReader(handle), RangeFrameChannel::Intensity, mm, {6, 0, 7, 0});
    assert(collapsed && collapsed->line.x1 == 4 && collapsed->line.y1 == 0
        && collapsed->line.x2 == 4 && collapsed->line.y2 == 0);
    assert(collapsed->endpoints && collapsed->endpoints->x1 == 8 && collapsed->endpoints->y1 == 0
        && collapsed->endpoints->x2 == 8 && collapsed->endpoints->y2 == 0);
    assert(collapsed->distance == centered->distance && collapsed->values.front() == 55
        && collapsed->values.back() == 59);
    frame.confidenceValues = {};
    frame.confidenceValidMask = {};
    const auto geometry = profileRangeLine(GraphicsRangeReader(publishedRange(frame)), RangeFrameChannel::Confidence, mm, {});
    assert(geometry && geometry->statistics.total == 5 && geometry->statistics.count == 0
        && std::isnan(geometry->values.front()));
    assert(!profileRangeLine(GraphicsRangeReader(GraphicsRangeHandle{}), RangeFrameChannel::Range, mm, {}));

    auto offPathEndpoint = diagonal();
    std::vector<float> x(15, 0.0F);
    x[4] = std::numeric_limits<float>::quiet_NaN();
    offPathEndpoint.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    offPathEndpoint.xValues = std::move(x);
    const auto pathOnly = profileRangeLine(GraphicsRangeReader(publishedRange(offPathEndpoint)), RangeFrameChannel::Intensity, mm, {6, 0, 7, 0});
    assert(pathOnly && pathOnly->distanceUnit == mm && !pathOnly->endpoints
        && pathOnly->distance.size() == 5 && pathOnly->values.front() == 55);
}

} // namespace

int main()
{
    roundedCalibratedPath();
    largeOffsetTinyPitchKeepsDistanceAndValues();
    missingPhysicalAndIndependentMasks();
    centerFallbackKeepsRequestedClampedEndpoints();
}
