#pragma once

// Private to the Viewer worker and its 3D adapter. The concrete layout stays
// out of GraphicsViewer.h so its interface does not vary with the renderer.
#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "engine/range/GraphicsViewerPreparedDraw.h"

#include <atomic>
#include <memory>
#include <optional>
#include <utility>

struct GraphicsViewerRangeTopology
{
    using Topology = GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry::Topology;
    std::shared_ptr<Topology> value;

    [[nodiscard]] static std::shared_ptr<Topology> previous(
        const std::shared_ptr<GraphicsViewerRangeTopology>& topology)
    {
        return topology ? topology->value : nullptr;
    }
};

struct GraphicsViewerPreparedRange
{
    // The deferred RHI path retains only topology; the optional compact
    // sample arrays used by the standalone materializer stay empty.
    GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry value;

    [[nodiscard]] GraphicsViewerRangeTopology topology() const
    {
        return GraphicsViewerRangeTopology{value.topology};
    }

    [[nodiscard]] std::pair<int, int> extent() const
    {
        return value.topology ? std::pair{value.topology->width, value.topology->height} : std::pair{0, 0};
    }

    /** True when the range had no valid sample, so the surface shows nothing. */
    [[nodiscard]] bool isEmpty() const
    {
        return !value.topology || value.topology->validIndices.empty();
    }

    static std::optional<GraphicsViewerPreparedRange> build(
        const GraphicsRangeHandle& frame, const std::shared_ptr<GraphicsViewerRangeTopology>& topology,
        const std::atomic<bool>* cancelled)
    {
        auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurfaceTopology(
            frame, GraphicsViewerRangeTopology::previous(topology), cancelled);
        if (!prepared) return std::nullopt;
        GraphicsViewerPreparedRange result;
        result.value.topology = std::move(prepared);
        return result;
    }
};
