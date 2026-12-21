#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <variant>
#include <vector>

namespace GraphicsRangeGeometry::detail
{
// Cell storage is chosen by the renderer adapter so its final arrays can be
// used directly; the prepared geometry and sample maps do not need VTK types.
/** Immutable after publication; shared between the worker cache and GUI binding. */
template<class PointIndex, class Index32, class Index64>
struct RangeSurfaceTopologyStorage
{
    using PointId = PointIndex;
    using Narrow = Index32;
    template <class Index> struct Cells { std::vector<Index> offsets, connectivity; };
    int width = 0, height = 0;
    bool explicitCoordinates = false;
    std::vector<std::uint8_t> renderable;
    std::vector<PointIndex> pointIds;
    std::vector<std::size_t> validIndices;
    std::variant<Cells<Index32>, Cells<Index64>> cells;
};

/** Owns arrays bound read-only by the GUI renderer; the source remains untouched. */
template<class TopologyType>
struct RangeSurfaceGeometryStorage
{
    using Topology = TopologyType;
    struct Range { bool valid = false; double minimum = 0, maximum = 1; };
    std::shared_ptr<Topology> topology;
    std::vector<float> xyz, heights, intensity, confidence;
    std::vector<std::uint8_t> rgb;
    Range heightRange, intensityRange, confidenceRange;
};
}
