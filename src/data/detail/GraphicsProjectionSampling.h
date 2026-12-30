#pragma once

#include "data/GraphicsCpuProjection.h"
#include "data/detail/GraphicsRectangleSampling.h"
#include "engine/analysis/GraphicsStatisticsAccumulator.h"

namespace GraphicsCpu::detail {

struct ProjectionCoordinates
{
    struct Bin {
        double sum = 0.0;
        std::uint64_t count = 0;
    };
    std::vector<Bin> horizontal;
    std::vector<Bin> vertical;
};

// Keep the original sum for ordinary source values. Only an overflowing
// bin needs a power-of-two scale; unrelated small-valued bins stay exact.
// At most uint64::digits extra exponent bits are needed for that many terms.
struct ProjectionValueSums
{
    std::vector<unsigned char> exponents;

    GRAPHICSENGINE_SAMPLE_INLINE void add(ProjectionBin& bin, const int index,
                                          const std::size_t binCount, const double value)
    {
        const int exponent = exponents.empty() ? 0 : exponents[index];
        const double term = exponent == 0 ? value : std::scalbn(value, -exponent);
        const double next = bin.mean + term;
        if (std::isfinite(next)) {
            bin.mean = next;
        } else {
            if (exponents.empty()) exponents.resize(binCount);
            exponents[index] = static_cast<unsigned char>(exponent + 1);
            bin.mean = bin.mean * 0.5 + term * 0.5;
        }
        ++bin.count;
    }

    [[nodiscard]] double mean(const ProjectionBin& bin, const std::size_t index) const noexcept
    {
        const auto average = bin.mean / static_cast<double>(bin.count);
        if (exponents.empty() || exponents[index] == 0) return average;
        // The average of finite values is bounded by the finite domain.
        constexpr double limit = std::numeric_limits<double>::max();
        return std::clamp(std::scalbn(average, exponents[index]), -limit, limit);
    }
};

[[nodiscard]] inline double missingProjectionValue() noexcept
{
    return std::numeric_limits<double>::quiet_NaN();
}

inline void finishProjectionAxis(ProjectionAxis& axis,
                                 const std::vector<ProjectionCoordinates::Bin>* coordinates,
                                 const ProjectionValueSums& values)
{
    double origin = 0.0;
    double spacing = 0.0;
    if (coordinates) {
        bool foundFirst = false;
        for (const auto& bin : *coordinates) {
            if (bin.count == 0) continue;
            const double mean = bin.sum / static_cast<double>(bin.count);
            if (foundFirst) {
                spacing = std::abs(mean - origin) * 0.5;
                break;
            }
            origin = mean;
            foundFirst = true;
        }
    }

    StatisticsAccumulator statistics;
    for (std::size_t index = 0; index < axis.bins.size(); ++index) {
        auto& bin = axis.bins[index];
        bin.mean = bin.count > 0 ? values.mean(bin, index) : missingProjectionValue();
        statistics.add(bin.mean);
        if (coordinates) {
            const auto& coordinate = (*coordinates)[index];
            if (coordinate.count > 0) {
                const double count = static_cast<double>(coordinate.count);
                // Preserve normalization's existing floating-point operation order.
                const double normalizedSum = (coordinate.sum / count - origin + spacing) * count;
                bin.position = normalizedSum / count;
            } else {
                bin.position = missingProjectionValue();
            }
        } else {
            bin.position = static_cast<double>(index) + 0.5;
        }
    }

    auto& result = axis.statistics;
    result.total = statistics.total;
    result.count = statistics.count;
    if (result.count > 0) {
        result.minimum = statistics.minimum;
        result.maximum = statistics.maximum;
        result.mean = static_cast<double>(statistics.mean);
        result.stddev = statistics.standardDeviation();
    }
}

/** Only a rectangle with samples has bins. This is a function of its own to keep the loop over the samples small. */
inline void createProjectionBins(const RectangleRoi& roi, const int width, const int height,
                                 RectangleProjection& result, ProjectionCoordinates* const coordinates)
{
    const auto columns = static_cast<std::size_t>(rectangleSlots(rectangleExtent(roi.width, width)));
    const auto rows = static_cast<std::size_t>(rectangleSlots(rectangleExtent(roi.height, height)));
    result.horizontal.bins.resize(columns);
    result.vertical.bins.resize(rows);
    if (coordinates == nullptr) return;
    coordinates->horizontal.resize(columns);
    coordinates->vertical.resize(rows);
}

struct NoProjectionCoordinates
{
    [[nodiscard]] std::pair<double, double> operator()(int, int) const noexcept
    {
        return {missingProjectionValue(), missingProjectionValue()};
    }
};

/** Adds one sample after the other to the bins of its column and its row. */
template <typename ReadValue, typename ReadCoordinates>
struct ProjectionCollector
{
    const ReadValue& readValue;
    const ReadCoordinates& readCoordinates;
    const RectangleRoi& roi;
    int width;
    int height;
    RectangleProjection& result;
    ProjectionCoordinates& coordinates;
    /** Whether every sample so far has a position. */
    bool located;
    std::uint64_t total = 0;
    ProjectionBin* columnBins = nullptr;
    ProjectionBin* rowBins = nullptr;
    ProjectionValueSums horizontalValues;
    ProjectionValueSums verticalValues;

    // Always part of the loop, whose state then stays in registers.
    GRAPHICSENGINE_SAMPLE_INLINE void operator()(const int x, const int y, const int column, const int row)
    {
        if (total++ == 0) {
            createProjectionBins(roi, width, height, result, located ? &coordinates : nullptr);
            columnBins = result.horizontal.bins.data();
            rowBins = result.vertical.bins.data();
        }
        ProjectionBin& horizontal = columnBins[column];
        ProjectionBin& vertical = rowBins[row];
        ++horizontal.total;
        ++vertical.total;
        if (located) {
            const auto [px, py] = readCoordinates(x, y);
            // A partially supported axis does not retain physical positions.
            located = graphics_channel_detail::isFinite(px) && graphics_channel_detail::isFinite(py);
            if (located) {
                auto& xBin = coordinates.horizontal[static_cast<std::size_t>(column)];
                auto& yBin = coordinates.vertical[static_cast<std::size_t>(row)];
                xBin.sum += px;
                yBin.sum += py;
                ++xBin.count;
                ++yBin.count;
            }
        }
        const auto value = static_cast<double>(readValue(x, y));
        if (!graphics_channel_detail::isFinite(value)) return;
        horizontalValues.add(horizontal, column, result.horizontal.bins.size(), value);
        verticalValues.add(vertical, row, result.vertical.bins.size(), value);
    }
};

// One traversal of the original row-major samples per field, with no
// temporary pixel list. The Qt adapter supplies its own decoded-color reader
// through this private template rather than adding a second reducer.
template <typename ReadValue, typename ReadCoordinates = NoProjectionCoordinates>
[[nodiscard]] RectangleProjection projectRectangleSamples(
    const RectangleRoi& roi, int width, int height, ReadValue readValue,
    const std::optional<GraphicsLengthUnit> coordinateUnit = std::nullopt,
    ReadCoordinates readCoordinates = {})
{
    RectangleProjection result;
    ProjectionCoordinates coordinates;
    ProjectionCollector<ReadValue, ReadCoordinates> collector{
        readValue, readCoordinates, roi, width, height, result, coordinates, coordinateUnit.has_value()};
    visitRectangleSamples(roi, width, height, collector);
    if (collector.total == 0) return result;

    result.total = collector.total;
    for (const auto& bin : result.vertical.bins) result.count += bin.count;
    if (collector.located) result.coordinateUnit = coordinateUnit;
    finishProjectionAxis(result.horizontal, collector.located ? &coordinates.horizontal : nullptr, collector.horizontalValues);
    finishProjectionAxis(result.vertical, collector.located ? &coordinates.vertical : nullptr, collector.verticalValues);
    return result;
}

} // namespace GraphicsCpu::detail
