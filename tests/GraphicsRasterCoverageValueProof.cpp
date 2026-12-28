// Local design proof, not a registered runtime integration test.
#include "GraphicsEngine/frame/GraphicsRasterCoverage.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <optional>
#include <vector>

int main()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;

    const std::optional<GraphicsRasterCoverage> absent;
    assert(!absent.has_value());

    const GraphicsRasterCoverage complete = GraphicsCompleteRasterCoverage{};
    for (std::uint64_t row = 0; row < 2; ++row)
        for (std::uint64_t column = 0; column < 5; ++column)
            assert(graphicsRasterCoverageAt(complete, column, row) == State::Measured);

    const GraphicsRasterCoverage coverage = Regions{
        {0, 0, 2, 2, State::Measured},
        {2, 0, 1, 2, State::Unavailable},
        {3, 0, 1, 1, State::Unknown}
    };
    constexpr std::array<State, 10> expected{
        State::Measured, State::Measured, State::Unavailable, State::Unknown, State::Unknown,
        State::Measured, State::Measured, State::Unavailable, State::Unknown, State::Unknown
    };

    // Completely populated ordinary raster bytes. Coverage is independent of
    // sample value: measured zero, unavailable zero and unknown zero differ.
    std::array<std::uint8_t, 10> pixels{0, 42, 0, 0, 5, 6, 7, 255, 9, 10};
    const auto original = pixels;
    const auto copiedCoverage = coverage;
    for (std::uint64_t row = 0; row < 2; ++row)
        for (std::uint64_t column = 0; column < 5; ++column)
            assert(graphicsRasterCoverageAt(copiedCoverage, column, row) == expected[row * 5 + column]);

    assert(graphicsRasterCoverageAt(coverage, 0, 0) == State::Measured && pixels[0] == 0);
    assert(graphicsRasterCoverageAt(coverage, 2, 0) == State::Unavailable && pixels[2] == 0);
    assert(graphicsRasterCoverageAt(coverage, 3, 0) == State::Unknown && pixels[3] == 0);
    assert(graphicsRasterCoverageAt(coverage, 2, 1) == State::Unavailable && pixels[7] == 255);
    assert(pixels == original);

    const GraphicsRasterCoverage entirelyUnknown = Regions{};
    assert(graphicsRasterCoverageAt(entirelyUnknown, 0, 0) == State::Unknown);
    assert(graphicsRasterCoverageAt(complete, 2, 0) == State::Measured);
}
