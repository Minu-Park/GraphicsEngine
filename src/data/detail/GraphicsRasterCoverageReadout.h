#pragma once

#include <GraphicsEngine/frame/GraphicsRasterCoverage.h>

#include <cstdint>
#include <optional>

/** Semantic scalar readout of an already decoded image cell.
 * Coverage and decoded numerical validity remain independent. An absent
 * coverage report does not alter the existing valid-value behavior.
 */
struct GraphicsRasterScalarReadout
{
    std::optional<GraphicsRasterSampleCoverage> coverage;
    bool decodedValueValid = false;
    std::optional<double> measuredValue;
};

/** Uses explicit metadata and an existing decoder's optional valid scalar.
 * Neither this operation nor its result reads or modifies sample storage.
 * Statistics use measuredValue; readout may additionally distinguish the
 * reported coverage state, including an absent report and explicit Unknown.
 */
[[nodiscard]] inline GraphicsRasterScalarReadout graphicsRasterScalarReadout(
    const std::optional<GraphicsRasterCoverageView>& coverage,
    const std::uint64_t column,
    const std::uint64_t row,
    const std::optional<double> decodedValidValue)
{
    GraphicsRasterScalarReadout result;
    if (coverage && coverage->report)
        result.coverage = graphicsRasterCoverageAt(coverage->report->coverage, column, row);
    result.decodedValueValid = decodedValidValue.has_value();
    if (!result.coverage || *result.coverage == GraphicsRasterSampleCoverage::Measured)
        result.measuredValue = decodedValidValue;
    return result;
}
