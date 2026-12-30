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
 * image's own grid. An image without a report uses the one of the component with
 * its samples. Dimensions and source identity remain on the owning resource;
 * they are not repeated in this value. A frame refuses a report for a grid or a
 * part that its resource does not have, and one with a region outside the grid.
 */
struct GraphicsRasterCoverageReport
{
    /** Initial SDK 1.0 rectangular metadata scope, not a per-pixel mask. */
    static constexpr std::size_t kMaximumRegions = 256U;

    std::optional<std::uint32_t> sourcePartIndex;
    GraphicsRasterCoverage coverage;
};

/**
 * Validate the typed rectangular metadata contract, independently of sample
 * storage or the owning resource's grid. Edge-touching regions are disjoint.
 */
[[nodiscard]] inline bool graphicsRasterCoverageIsValid(const GraphicsRasterCoverage& coverage) noexcept
{
    if (std::holds_alternative<GraphicsCompleteRasterCoverage>(coverage)) return true;
    const auto* regions = std::get_if<std::vector<GraphicsRasterCoverageRegion>>(&coverage);
    if (!regions || regions->size() > GraphicsRasterCoverageReport::kMaximumRegions) return false;

    const auto overlaps = [](std::uint64_t startA, std::uint64_t lengthA,
                             std::uint64_t startB, std::uint64_t lengthB) {
        return startA <= startB ? startB - startA < lengthA : startA - startB < lengthB;
    };
    for (std::size_t index = 0; index < regions->size(); ++index)
    {
        const auto& region = (*regions)[index];
        switch (region.state)
        {
        case GraphicsRasterSampleCoverage::Unknown:
        case GraphicsRasterSampleCoverage::Measured:
        case GraphicsRasterSampleCoverage::Unavailable: break;
        default: return false;
        }
        if (region.width == 0 || region.height == 0) return false;
        for (std::size_t previous = 0; previous < index; ++previous)
        {
            const auto& other = (*regions)[previous];
            if (overlaps(region.column, region.width, other.column, other.width)
                && overlaps(region.row, region.height, other.row, other.height))
                return false;
        }
    }
    return true;
}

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
 * on the pixels or their storage. Call only with valid coverage and for cells of the associated grid.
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
