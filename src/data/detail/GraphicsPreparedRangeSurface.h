#pragma once

#include "data/detail/GraphicsOrganizedQuad.h"
#include "data/detail/GraphicsRangeSurfaceStorage.h"
#include "data/GraphicsRangeReader.h"
#include "graphics/data/GraphicsFiniteRange.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace GraphicsRangeGeometry::detail
{
using NativeRangeSurfaceGeometry = RangeSurfaceGeometryStorage<
    RangeSurfaceTopologyStorage<std::int64_t, std::int32_t, std::int64_t>>;

// The renderer needs the original sample IDs and the same topology regardless
// of how vertices are materialized. Building topology alone does not produce
// duplicate compact measurement or coordinate arrays.
template<class Topology = NativeRangeSurfaceGeometry::Topology>
[[nodiscard]] std::shared_ptr<Topology> prepareRangeSurfaceTopology(
    const GraphicsRangeHandle& frameHandle, std::shared_ptr<Topology> previous = {},
    const std::atomic<bool>* cancelled = nullptr)
{
    using PointId = typename Topology::PointId;
    const auto stopped = [cancelled] { return cancelled && cancelled->load(std::memory_order_relaxed); };
    if (stopped() || !frameHandle || !frameHandle->canDeriveSurface()) return {};
    const RangeFrame& frame = *frameHandle;
    const GraphicsRangeReader range(frameHandle);
    const int width = frame.width, height = frame.height;
    const auto samples = static_cast<std::size_t>(width) * height;
    [[maybe_unused]] const bool parallel = samples >= 65536U;
    const bool explicitCoordinates = range.hasPhysicalXY() && !range.hasEvenXY();
    auto topology = std::make_shared<Topology>();
    topology->width = width; topology->height = height;
    topology->explicitCoordinates = explicitCoordinates;
    topology->renderable.resize(samples);
    auto* flags = topology->renderable.data();
    range.visitPositions([&](const auto& positions) {
        // Use a local variable: MSVC does not infer captures from OpenMP clauses.
        [[maybe_unused]] const bool parallelRows = parallel;
#pragma omp parallel for schedule(static) if(parallelRows)
        for (int y = 0; y < height; ++y) {
            if (stopped()) continue;
            for (int x = 0; x < width; ++x) {
                if ((x & 4095) == 0 && stopped()) break;
                flags[static_cast<std::size_t>(y) * width + x] = static_cast<bool>(positions(x, y));
            }
        }
    });
    if (stopped()) return {};
    if (previous && previous->width == width && previous->height == height
        && previous->explicitCoordinates == explicitCoordinates
        && previous->renderable == topology->renderable) {
        topology = std::move(previous);
    } else {
        std::vector<PointId> starts(static_cast<std::size_t>(height) + 1, 0);
#pragma omp parallel for schedule(static) if(parallel)
        for (int y = 0; y < height; ++y) {
            if (stopped()) continue;
            PointId count = 0;
            for (int x = 0; x < width; ++x) count += flags[static_cast<std::size_t>(y) * width + x] != 0;
            starts[static_cast<std::size_t>(y) + 1] = count;
        }
        if (stopped()) return {};
        for (int y = 0; y < height; ++y) starts[static_cast<std::size_t>(y) + 1] += starts[y];
        topology->pointIds.resize(samples);
        topology->validIndices.resize(static_cast<std::size_t>(starts.back()));
#pragma omp parallel for schedule(static) if(parallel)
        for (int y = 0; y < height; ++y) {
            if (stopped()) continue;
            PointId point = starts[y];
            for (int x = 0; x < width; ++x) {
                if ((x & 4095) == 0 && stopped()) break;
                const auto index = static_cast<std::size_t>(y) * width + x;
                topology->pointIds[index] = flags[index] ? point : -1;
                if (flags[index]) topology->validIndices[static_cast<std::size_t>(point++)] = index;
            }
        }
        if (stopped()) return {};
        const auto& ids = topology->pointIds;
        const auto visitRow = [&](int y, auto appendTriangle) {
            for (int x = 0; x + 1 < width; ++x) {
                if ((x & 4095) == 0 && stopped()) break;
                const auto index = static_cast<std::size_t>(y) * width + x;
                const auto a = ids[index], b = ids[index + 1], c = ids[index + width], d = ids[index + width + 1];
                GraphicsGeometryDetail::visitOrganizedQuadTriangles(a, b, c, d, appendTriangle);
            }
        };
        const int rows = std::max(0, height - 1);
        std::vector<PointId> cellStarts(static_cast<std::size_t>(rows) + 1, 0);
#pragma omp parallel for schedule(static) if(parallel)
        for (int y = 0; y < rows; ++y) {
            if (stopped()) continue;
            PointId count = 0;
            visitRow(y, [&](auto, auto, auto) { ++count; });
            cellStarts[static_cast<std::size_t>(y) + 1] = count;
        }
        if (stopped()) return {};
        for (int y = 0; y < rows; ++y) cellStarts[static_cast<std::size_t>(y) + 1] += cellStarts[y];
        const PointId count = cellStarts.back();
        constexpr auto narrowLimit = (std::numeric_limits<typename Topology::Narrow>::max)();
        if (starts.back() > narrowLimit || count > narrowLimit / 3)
            topology->cells.template emplace<1>();
        std::visit([&](auto& cells) {
            cells.offsets.resize(static_cast<std::size_t>(count) + 1);
            cells.connectivity.resize(static_cast<std::size_t>(count) * 3);
            // Use a local variable: MSVC does not infer captures from OpenMP clauses.
            [[maybe_unused]] const bool parallelCells = parallel;
#pragma omp parallel for schedule(static) if(parallelCells)
            for (int y = 0; y < rows; ++y) {
                if (stopped()) continue;
                PointId cell = cellStarts[y];
                visitRow(y, [&](PointId a, PointId b, PointId c) {
                    const auto at = static_cast<std::size_t>(cell) * 3;
                    cells.offsets[static_cast<std::size_t>(cell++)] = at;
                    cells.connectivity[at] = a; cells.connectivity[at + 1] = b; cells.connectivity[at + 2] = c;
                });
            }
            cells.offsets[static_cast<std::size_t>(count)] = count * 3;
        }, topology->cells);
    }
    if (stopped()) return {};
    return topology;
}

/** Reads the samples at `columns` and `rows`; an invalid one is NaN. */
inline void readSamples(const GraphicsFieldReader& field, const int* columns, const int* rows,
                        const std::ptrdiff_t count, float* output)
{
    field.visitAs<float, std::uint16_t>([&](const auto& values) {
        for (std::ptrdiff_t i = 0; i < count; ++i) output[i] = static_cast<float>(values(columns[i], rows[i]));
    });
}

// Explicit materialization for consumers that need independent compact
// geometry arrays. RHI packs positions and colors directly from the original
// Range and does not need these arrays.
template<class Geometry = NativeRangeSurfaceGeometry>
[[nodiscard]] std::optional<Geometry> prepareRangeSurface(
    const GraphicsRangeHandle& frameHandle, std::shared_ptr<typename Geometry::Topology> previous = {},
    const std::atomic<bool>* cancelled = nullptr, Geometry output = {})
{
    using Range = typename Geometry::Range;
    const auto stopped = [cancelled] { return cancelled && cancelled->load(std::memory_order_relaxed); };
    auto topology = prepareRangeSurfaceTopology(frameHandle, std::move(previous), cancelled);
    if (!topology || stopped()) return std::nullopt;
    const RangeFrame& frame = *frameHandle;
    const GraphicsRangeReader source(frameHandle);
    const int width = frame.width;
    const auto samples = static_cast<std::size_t>(width) * frame.height;
    [[maybe_unused]] const bool parallel = samples >= 65536U;
    output.topology = std::move(topology);
    const auto points = output.topology->validIndices.size();
    output.xyz.resize(points * 3); output.heights.resize(points);
    const bool intensity = bool(source.field(RangeFrameChannel::Intensity));
    const bool confidence = bool(source.field(RangeFrameChannel::Confidence));
    const bool rgb = bool(source.color());
    output.intensity.resize(intensity ? points : 0); output.confidence.resize(confidence ? points : 0);
    output.rgb.resize(rgb ? points * 3 : 0);
    // Same row-major points and fields as the synchronous renderer, with fewer
    // team launches. No additional simultaneous derived OpenMP job is allowed.
    source.visitPositions([&](const auto& positions) {
        // Use a local variable: MSVC does not infer captures from OpenMP clauses.
        [[maybe_unused]] const bool parallelBlocks = parallel;
#pragma omp parallel for schedule(static) if(parallelBlocks)
        for (std::ptrdiff_t block = 0; block < static_cast<std::ptrdiff_t>(points); block += 4096) {
            if (stopped()) continue;
            const auto count = std::min<std::ptrdiff_t>(4096, static_cast<std::ptrdiff_t>(points) - block);
            const auto* const indices = output.topology->validIndices.data() + block;
            std::array<int, 4096> columns, rows;
            for (std::ptrdiff_t i = 0; i < count; ++i) {
                columns[i] = static_cast<int>(indices[i] % width);
                rows[i] = static_cast<int>(indices[i] / width);
                const auto position = positions(columns[i], rows[i]);
                float* const xyz = output.xyz.data() + (block + i) * 3;
                xyz[0] = static_cast<float>(position.x);
                xyz[1] = static_cast<float>(position.y);
                xyz[2] = output.heights[block + i] = static_cast<float>(position.height);
            }
            if (intensity)
                readSamples(source.field(RangeFrameChannel::Intensity), columns.data(), rows.data(), count,
                            output.intensity.data() + block);
            if (confidence)
                readSamples(source.field(RangeFrameChannel::Confidence), columns.data(), rows.data(), count,
                            output.confidence.data() + block);
            if (rgb)
                for (std::ptrdiff_t i = 0; i < count; ++i) {
                    const GraphicsColorBytes color = source.color().at(columns[i], rows[i]);
                    auto* const target = output.rgb.data() + (block + i) * 3;
                    target[0] = color.red; target[1] = color.green; target[2] = color.blue;
                }
        }
    });
    if (stopped()) return std::nullopt;
    const auto rangeOf = [&](const std::vector<float>& values) -> std::optional<Range> {
        Range range;
        for (std::size_t offset = 0; offset < values.size(); offset += 4096U) {
            if (stopped()) return std::nullopt;
            double minimum, maximum;
            if (!scanFiniteRange(values.data() + offset, std::min<std::size_t>(4096U, values.size() - offset), minimum, maximum)) continue;
            if (!range.valid) { range.minimum = minimum; range.maximum = maximum; range.valid = true; }
            else { range.minimum = std::min(range.minimum, minimum); range.maximum = std::max(range.maximum, maximum); }
        }
        return range;
    };
    const auto h = rangeOf(output.heights), i = rangeOf(output.intensity), c = rangeOf(output.confidence);
    if (!h || !i || !c || stopped()) return std::nullopt;
    output.heightRange = *h; output.intensityRange = *i; output.confidenceRange = *c;
    return output;
}
}
