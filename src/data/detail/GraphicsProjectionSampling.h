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

[[nodiscard]] inline double missingProjectionValue() noexcept
{
    return std::numeric_limits<double>::quiet_NaN();
}

inline void finishProjectionAxis(ProjectionAxis& axis,
                                 const std::vector<ProjectionCoordinates::Bin>* coordinates)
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
        bin.mean = bin.count > 0 ? bin.mean / static_cast<double>(bin.count) : missingProjectionValue();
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

struct NoProjectionCoordinates
{
    [[nodiscard]] std::pair<double, double> operator()(int, int) const noexcept
    {
        return {missingProjectionValue(), missingProjectionValue()};
    }
};

// One traversal of the original row-major samples per field, with no
// temporary pixel list. The Qt adapter supplies its own decoded-color reader
// through this private template rather than adding a second reducer.
template <typename ReadValue, typename ReadCoordinates = NoProjectionCoordinates>
[[nodiscard]] RectangleProjection projectRectangleSamples(
    const RectangleRoi& roi, int width, int height, ReadValue readValue,
    std::optional<GraphicsLengthUnit> coordinateUnit = std::nullopt,
    ReadCoordinates readCoordinates = {})
{
    RectangleProjection result;
    ProjectionCoordinates coordinates;
    visitRectangleSamples(roi, width, height, [&](int x, int y, int column, int row) {
        if (result.total == 0) {
            const auto columns = rectangleSlots(rectangleExtent(roi.width, width));
            const auto rows = rectangleSlots(rectangleExtent(roi.height, height));
            result.horizontal.bins.resize(static_cast<std::size_t>(columns));
            result.vertical.bins.resize(static_cast<std::size_t>(rows));
            if (coordinateUnit) {
                coordinates.horizontal.resize(static_cast<std::size_t>(columns));
                coordinates.vertical.resize(static_cast<std::size_t>(rows));
            }
        }
        ++result.total;
        auto& horizontal = result.horizontal.bins[static_cast<std::size_t>(column)];
        auto& vertical = result.vertical.bins[static_cast<std::size_t>(row)];
        ++horizontal.total;
        ++vertical.total;
        if (coordinateUnit) {
            const auto [px, py] = readCoordinates(x, y);
            if (!graphics_channel_detail::isFinite(px) || !graphics_channel_detail::isFinite(py)) {
                // A partially supported axis does not retain physical positions.
                coordinateUnit.reset();
            } else {
                auto& xBin = coordinates.horizontal[static_cast<std::size_t>(column)];
                auto& yBin = coordinates.vertical[static_cast<std::size_t>(row)];
                xBin.sum += px;
                yBin.sum += py;
                ++xBin.count;
                ++yBin.count;
            }
        }
        const double value = readValue(x, y);
        if (!graphics_channel_detail::isFinite(value)) return;
        ++result.count;
        horizontal.mean += value;
        vertical.mean += value;
        ++horizontal.count;
        ++vertical.count;
    });

    if (result.total != 0) {
        result.coordinateUnit = coordinateUnit;
        finishProjectionAxis(result.horizontal, coordinateUnit ? &coordinates.horizontal : nullptr);
        finishProjectionAxis(result.vertical, coordinateUnit ? &coordinates.vertical : nullptr);
    }
    return result;
}

} // namespace GraphicsCpu::detail
