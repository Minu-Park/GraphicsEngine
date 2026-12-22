#pragma once

// Private to the Viewer worker and its 3D adapter. The concrete layout stays
// out of GraphicsViewer.h so its interface does not vary with the renderer.
#include "engine/backends/GraphicsViewerBackendSelection.h"
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "engine/range/GraphicsViewerPreparedDraw.h"
#endif
#if !defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
#include "graphics/vtk/surface/RangeSurfaceGeometry.h"
#endif

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#if defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
using GraphicsViewerRangeStorage = std::variant<RangeSurfaceGeometry, GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry>;
using GraphicsViewerRangeTopologyStorage = std::variant<std::shared_ptr<RangeSurfaceTopology>,
    std::shared_ptr<GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry::Topology>>;
#elif defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
using GraphicsViewerRangeStorage = std::variant<GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry>;
using GraphicsViewerRangeTopologyStorage = std::variant<std::shared_ptr<GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry::Topology>>;
#else
using GraphicsViewerRangeStorage = std::variant<RangeSurfaceGeometry>;
using GraphicsViewerRangeTopologyStorage = std::variant<std::shared_ptr<RangeSurfaceTopology>>;
#endif

struct GraphicsViewerRangeTopology
{
    GraphicsViewerRangeTopologyStorage value;

    template<class Topology>
    static std::shared_ptr<Topology> previous(const std::shared_ptr<GraphicsViewerRangeTopology>& topology)
    {
        if (!topology) return {};
        const auto* previous = std::get_if<std::shared_ptr<Topology>>(&topology->value);
        return previous ? *previous : nullptr;
    }
};

struct GraphicsViewerPreparedRange
{
    GraphicsViewerRangeStorage value;

    [[nodiscard]] GraphicsViewerRangeTopology topology() const
    {
        return std::visit([](const auto& geometry) { return GraphicsViewerRangeTopology{geometry.topology}; }, value);
    }

    [[nodiscard]] std::pair<int, int> extent() const
    {
        return std::visit([](const auto& geometry) {
            return geometry.topology ? std::pair{geometry.topology->width, geometry.topology->height} : std::pair{0, 0};
        }, value);
    }

    static std::optional<GraphicsViewerPreparedRange> build(
        const RangeFrame& frame, const std::shared_ptr<GraphicsViewerRangeTopology>& topology,
        const std::atomic<bool>* cancelled)
    {
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
        if (configuredGraphicsViewerBackend() == GraphicsViewerBackend::Rhi) {
            using Native = GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry;
            auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(
                frame, GraphicsViewerRangeTopology::previous<Native::Topology>(topology), cancelled);
            if (geometry) return GraphicsViewerPreparedRange{std::move(*geometry)};
            return std::nullopt;
        }
#endif
#if !defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
        auto geometry = RangeSurfaceGeometry::build(
            frame, GraphicsViewerRangeTopology::previous<RangeSurfaceTopology>(topology), cancelled);
        if (geometry) return GraphicsViewerPreparedRange{std::move(*geometry)};
#endif
        return std::nullopt;
    }
};

#if !defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) && !defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
struct GraphicsViewerPreparedDrawPayload
{
};

struct GraphicsViewerPreparedPointCloudDraw
{
};
#endif
