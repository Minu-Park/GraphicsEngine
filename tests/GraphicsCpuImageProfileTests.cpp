#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsCpuImageProfile.h"
#include "data/detail/GraphicsLineSampling.h"
#include "engine/GraphicsFrameInternals.h"

#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace {

using GraphicsCpu::PixelLine;
using GraphicsCpu::profileImageLine;
using Format = GraphicsImagePixelFormat;

GraphicsImage image(Format format, int width, int height, int stride, const std::vector<std::uint8_t>& bytes)
{
    GraphicsFrameAssembler builder;
    auto reservation = builder.reserve<std::uint8_t>(bytes.size());
    assert(reservation);
    std::memcpy(reservation.value().data(), bytes.data(), bytes.size());
    GraphicsImage result;
    result.width = width;
    result.height = height;
    result.stride = stride;
    result.pixelFormat = format;
    result.pixels = builder.seal(std::move(reservation).value());
    return result;
}

template<class T>
GraphicsImage padded(Format format, int width, int height, int stride, const std::vector<T>& values)
{
    assert(values.size() == static_cast<std::size_t>(width * height));
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(height * stride), 0xFE);
    for (int y = 0; y < height; ++y)
        std::memcpy(bytes.data() + y * stride, values.data() + y * width, width * sizeof(T));
    return image(format, width, height, stride, bytes);
}

void roundedReversedAndClampedPath()
{
    const auto frame = padded<std::int32_t>(Format::Mono32Signed, 5, 3, 23,
        {-2147483647 - 1, 1, 2, 3, 4, 5, -16777217, 16777217, 8, 9, 10, 11, 12, -73, 2147483647});
    const auto forward = profileImageLine(frame, {0, 0, 4, 2});
    const auto reverse = profileImageLine(frame, {9, 6, -9, -6});
    assert(forward && reverse);
    assert(forward->values == std::vector<double>({-2147483648., -16777217., 16777217., -73., 2147483647.}));
    assert(reverse->values == std::vector<double>({2147483647., -73., 16777217., -16777217., -2147483648.}));
    assert(reverse->line.x1 == 4 && reverse->line.y1 == 2 && reverse->line.x2 == 0 && reverse->line.y2 == 0);
    const double d = std::sqrt(2.);
    assert(forward->distance.size() == 5 && reverse->distance.size() == 5);
    assert(std::abs(forward->distance[1] - d) < 1e-12 && std::abs(reverse->distance[1] - 1.) < 1e-12);
    assert(std::abs(forward->distance.back() - (2 * d + 2)) < 1e-12
        && forward->distance.back() == reverse->distance.back());
    assert(forward->statistics.total == 5 && forward->statistics.count == 5
        && forward->statistics.minimum == -2147483648. && forward->statistics.maximum == 2147483647.);
    // The Welford mean uses a double-width long double on Apple arm64.
    assert(std::abs(forward->statistics.mean - (-74. / 5.)) < 1e-6);
}

void defaultAndCollapsedPaths()
{
    const auto frame = padded<std::uint8_t>(Format::Mono8, 3, 4, 5,
        {1, 2, 3, 11, 12, 13, 21, 22, 23, 31, 32, 33});
    const auto center = profileImageLine(frame, {});
    const auto collapsed = profileImageLine(frame, {11, 0, 12, 0});
    assert(center && center->line.y1 == 1 && center->line.y2 == 1);
    assert(center->values == std::vector<double>({11., 12., 13.}));
    assert(collapsed && collapsed->line.x1 == 2 && collapsed->line.x2 == 2
        && collapsed->line.y1 == 0 && collapsed->line.y2 == 0);
    assert(collapsed->values == center->values && collapsed->distance == std::vector<double>({0., 1., 2.}));
    // A line-selected ROI (not the profile) clamps once and visits just that
    // one endpoint. It must never inherit the profile's second null fallback.
    const auto roiPath = GraphicsCpu::detail::sampledLine({11, 0, 12, 0}, frame.width, frame.height);
    assert(roiPath.count == 1 && roiPath.line.x1 == 2 && roiPath.line.y1 == 0);
    const auto singleton = profileImageLine(padded<std::uint8_t>(Format::Mono8, 1, 3, 2, {7, 8, 9}), {});
    assert(singleton && singleton->values == std::vector<double>({8.}) && singleton->distance == std::vector<double>({0.}));
}

void scalarStorageAndNonfiniteValues()
{
    auto le = image(Format::Mono16, 2, 2, 5, {0x02, 0x01, 0x00, 0xF0, 0xEE, 0xAA, 0xBB, 0x0C, 0xAD, 0xEE});
    le.declaredMonoSourceBits = 12;
    const auto words = profileImageLine(le, {0, 0, 1, 1});
    assert(words && words->values == std::vector<double>({258., 44300.})); // whole 0xAD0C word
    const auto wide = profileImageLine(padded<std::uint32_t>(Format::Mono32, 2, 1, 9,
        {16777217U, 0xFFFFFFFFU}), {});
    assert(wide && wide->values == std::vector<double>({16777217., 4294967295.}));
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const auto inf = std::numeric_limits<float>::infinity();
    const auto floats = profileImageLine(padded<float>(Format::Mono32Float, 5, 1, 23, {-3.5f, nan, inf, -inf, 2.5f}), {});
    assert(floats && floats->distance == std::vector<double>({0., 1., 2., 3., 4.}));
    assert(floats->values[0] == -3.5 && std::isnan(floats->values[1]) && floats->values[2] == inf
        && floats->values[3] == -inf && floats->values[4] == 2.5);
    assert(floats->statistics.count == 2 && floats->statistics.total == 5
        && floats->statistics.mean == -.5 && floats->statistics.stddev == 3.);
    const auto invalid = profileImageLine(padded<float>(Format::Mono32Float, 3, 1, 13, {nan, inf, -inf}), {});
    assert(invalid && std::isnan(invalid->values[0]) && invalid->values[1] == inf
        && invalid->values[2] == -inf && invalid->statistics.count == 0 && invalid->statistics.total == 3
        && invalid->statistics.minimum == 0 && invalid->statistics.maximum == 0);
    le.stride = 1;
    assert(!profileImageLine(le, {}));
    assert(!profileImageLine(image(Format::BayerRG8, 2, 2, 2, {1, 2, 3, 4}), {}));
}

} // namespace

int main()
{
    roundedReversedAndClampedPath();
    defaultAndCollapsedPaths();
    scalarStorageAndNonfiniteValues();
}
