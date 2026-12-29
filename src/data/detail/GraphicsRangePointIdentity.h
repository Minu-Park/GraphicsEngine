#pragma once

#include "data/GraphicsRangeReader.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <iterator>
#include <optional>
#include <vector>

namespace GraphicsRangeGeometry::detail
{
// Shared counting pass for a materialized cloud and the renderer-only draw.
// The prefix identifies valid samples without allocating per-point positions.
[[nodiscard]] std::optional<std::vector<std::size_t>> buildPointRowStarts(
    const GraphicsRangeHandle& frame, const std::atomic<bool>* cancelled = nullptr);

// A compact derived cloud's row prefix is specific to the retained source
// frame and its geometry. Validate its shape before accepting that pair.
inline bool hasPointRowStarts(const RangeFrame& frame,
                             const std::vector<std::size_t>& rows,
                             const std::size_t pointCount) noexcept
{
    if (frame.width <= 0 || frame.height <= 0
        || rows.size() != static_cast<std::size_t>(frame.height) + 1U
        || rows.front() != 0U || rows.back() != pointCount)
    {
        return false;
    }

    const auto width = static_cast<std::size_t>(frame.width);
    return std::adjacent_find(rows.begin(), rows.end(), [width](auto a, auto b)
    {
        return b < a || b - a > width;
    }) == rows.end();
}

// These lookups borrow the same immutable frame and its checked row prefix.
// Match buildPointCloud's drawable samples; don't retain a second per-point
// index buffer. A lookup searches only the selected source row.
inline std::optional<std::size_t> sourceSampleForPoint(
    const GraphicsRangeReader& range, const std::vector<std::size_t>& rows, const std::size_t point) noexcept
{
    if (!range.hasPhysicalXY() || point >= rows.back())
        return std::nullopt;

    const auto next = std::upper_bound(rows.begin(), rows.end(), point);
    const auto y = static_cast<int>(std::distance(rows.begin(), next) - 1);
    std::size_t seen = rows[static_cast<std::size_t>(y)];
    for (int x = 0; x < range.width(); ++x)
        if (range.position(x, y) && seen++ == point)
            return static_cast<std::size_t>(y) * static_cast<std::size_t>(range.width()) + static_cast<std::size_t>(x);
    return std::nullopt;
}

inline std::optional<std::size_t> pointForSourceSample(
    const GraphicsRangeReader& range, const std::vector<std::size_t>& rows, const std::size_t sample) noexcept
{
    const auto width = static_cast<std::size_t>(range.width());
    if (!range.hasPhysicalXY() || sample / width >= static_cast<std::size_t>(range.height()))
        return std::nullopt;

    const auto y = static_cast<int>(sample / width);
    const auto column = static_cast<int>(sample % width);
    if (!range.position(column, y))
        return std::nullopt;

    std::size_t point = rows[static_cast<std::size_t>(y)];
    for (int x = 0; x < column; ++x)
        point += range.position(x, y) ? 1U : 0U;

    return point < rows[static_cast<std::size_t>(y) + 1U] ? std::optional<std::size_t>{point} : std::nullopt;
}
}
