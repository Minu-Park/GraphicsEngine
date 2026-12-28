#pragma once

/**
 * @file GraphicsRasterCoverage.h
 * @brief Proposed semantic coverage of a single known logical raster grid.
 *
 * A coverage value does not describe physical bytes, numerical validity,
 * admission, or a decoder. The owning resource supplies the grid and identity.
 * No coverage value means no coverage assertion, not explicit completeness.
 */
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

enum class GraphicsRasterSampleCoverage : std::uint8_t
{
    Unknown = 0,
    Measured = 1,
    Unavailable = 2
};

/** All samples in the associated grid have explicitly reported measurement coverage. */
struct GraphicsCompleteRasterCoverage {};

/** A reported rectangle in logical pixels. Regions describe disjoint areas of the same grid. */
struct GraphicsRasterCoverageRegion
{
    std::uint64_t column = 0;
    std::uint64_t row = 0;
    std::uint64_t width = 0;
    std::uint64_t height = 0;
    GraphicsRasterSampleCoverage state = GraphicsRasterSampleCoverage::Unknown;
};

/** Unreported cells of a region description remain Unknown. */
using GraphicsRasterCoverage = std::variant<std::vector<GraphicsRasterCoverageRegion>,
                                            GraphicsCompleteRasterCoverage>;

/**
 * Explicit coverage of the owning resource's raster grid. On an original source
 * component, an optional ordered part index identifies that part's declared
 * grid (zero is a real index). Without a part index, the value applies to the
 * owning component's declared grid, or the standalone / independently derived
 * image's own grid. Exact image aliases refer to the original coverage report
 * rather than storing a second report. Dimensions and source identity remain
 * on the owning resource; they are not repeated in this value.
 */
struct GraphicsRasterCoverageReport
{
    /** Initial SDK 1.0 rectangular metadata scope, not a per-pixel mask. */
    static constexpr std::size_t kMaximumRegions = 256U;

    std::optional<std::uint32_t> sourcePartIndex;
    GraphicsRasterCoverage coverage;
};

/** Borrowed coverage and its authoritative resource identity within a retained frame. */
struct GraphicsRasterCoverageView
{
    std::string_view resourceId;
    const GraphicsRasterCoverageReport* report = nullptr;
};

/**
 * @brief Return coverage at a logical cell of the associated grid.
 *
 * This pure value operation depends only on explicitly supplied coverage, not
 * on the pixels or their storage. Call only for cells of the associated grid.
 * Numerical validity (for example nonfinite Float32) is a separate fact.
 */
[[nodiscard]] inline GraphicsRasterSampleCoverage graphicsRasterCoverageAt(
    const GraphicsRasterCoverage& coverage, std::uint64_t column, std::uint64_t row)
{
    if (std::holds_alternative<GraphicsCompleteRasterCoverage>(coverage))
        return GraphicsRasterSampleCoverage::Measured;

    for (const auto& region : std::get<std::vector<GraphicsRasterCoverageRegion>>(coverage))
        if (column >= region.column && row >= region.row
            && column - region.column < region.width && row - region.row < region.height)
            return region.state;
    return GraphicsRasterSampleCoverage::Unknown;
}
