#pragma once

// Private to the Viewer worker and its 3D adapter. The concrete layout stays
// out of GraphicsViewer.h so its interface does not vary with the renderer.
#include "engine/backends/GraphicsViewerBackendSelection.h"
#include "engine/range/GraphicsViewerPreparedDraw.h"
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
#include "data/detail/GraphicsPreparedRangeSurface.h"
#endif
#if !defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
#include "graphics/vtk/surface/RangeSurfaceGeometry.h"
#endif

#include <atomic>
#include <cassert>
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

    /** True when the range had no valid sample, so the surface shows nothing. */
    [[nodiscard]] bool isEmpty() const
    {
        return std::visit([](const auto& geometry) {
            return !geometry.topology || geometry.topology->validIndices.empty();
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

// Packs the prepared Surface for the configured backend on the calling
// (worker) thread. Returns null when the configured backend is not RHI, so
// the VTK geometry flows to its renderer untouched.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packSurfaceForConfiguredBackend(
    GraphicsViewerPreparedRange& prepared, std::shared_ptr<const RangeFrame> source,
    const ColorMappingSettings& colors, const std::atomic<bool>* cancelled)
{
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
    if (configuredGraphicsViewerBackend() != GraphicsViewerBackend::Rhi) return nullptr;
    using Native = GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry;
    auto* native = std::get_if<Native>(&prepared.value);
    assert(native != nullptr); // build() above returns the native variant in RHI mode.
    return packPreparedRangeDrawPayload(*native, std::move(source), colors, cancelled);
#else
    (void)prepared;
    (void)source;
    (void)colors;
    (void)cancelled;
    return nullptr;
#endif
}

// Packs the organized PointCloud for the configured backend on the calling
// (worker) thread. Returns null when the configured backend is not RHI,
// leaving the cloud and its row starts for the VTK renderer.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packPointCloudForConfiguredBackend(
    PointCloudData& cloud, std::shared_ptr<const RangeFrame> source,
    std::vector<std::size_t>&& rowPointStarts, const ColorMappingSettings& colors,
    const std::atomic<bool>* cancelled)
{
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
    if (configuredGraphicsViewerBackend() != GraphicsViewerBackend::Rhi) return nullptr;
    return packPreparedPointCloudDraw(cloud, std::move(source), std::move(rowPointStarts), colors, cancelled);
#else
    (void)cloud;
    (void)source;
    (void)rowPointStarts;
    (void)colors;
    (void)cancelled;
    return nullptr;
#endif
}

/** True when the configured renderer takes directly supplied geometry packed by the worker. */
[[nodiscard]] inline bool packsDirectGeometryOnWorker()
{
    return configuredGraphicsViewerBackend() == GraphicsViewerBackend::Rhi;
}

// Packs a directly supplied cloud, mesh or image surface for the configured
// backend on the calling (worker) thread. Returns null when the configured
// backend is not RHI; the VTK renderer binds such data on the GUI thread.
template<class Geometry>
[[nodiscard]] std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectForConfiguredBackend(
    const Geometry& geometry, const ColorMappingSettings& colors, const std::atomic<bool>* cancelled)
{
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
    if (packsDirectGeometryOnWorker()) return packDirectDraw(geometry, colors, cancelled);
#endif
    (void)geometry;
    (void)colors;
    (void)cancelled;
    return nullptr;
}
