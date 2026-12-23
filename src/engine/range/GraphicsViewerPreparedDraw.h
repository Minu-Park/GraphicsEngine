#pragma once

// Private to the Viewer worker and its 3D adapter. A payload packed on the
// derived worker travels in this holder to the GUI thread, where the widget
// stamps its inspection revision and resource and installs it. The holder is
// complete in every configuration so renderer-neutral code can read the
// point count; the packed payload member exists only where the RHI backend
// is compiled in.
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "graphics/rhi/RhiDrawCore.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <utility>
#include <vector>

/** Why geometry with valid data is not drawn. */
enum class GraphicsViewerDrawFailure
{
    None,
    TooLarge,
    NotEnoughMemory,
    Failed
};

struct GraphicsViewerPreparedDrawPayload
{
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
    std::optional<ge::rhi::DrawPayload> payload;
#endif
    /** Point count of a cloud or a directly supplied mesh. An organized cloud
     *  keeps it also when packing failed, because its spans were released;
     *  zero for a derived surface and for an invalid cloud. */
    std::size_t pointCount = 0;
    /** Triangle count of a directly supplied mesh, otherwise zero. */
    std::size_t triangleCount = 0;
    /** Reason of a failed packing that the user can act on, otherwise None. */
    GraphicsViewerDrawFailure failure = GraphicsViewerDrawFailure::None;

    /** False when packing failed; installing such a payload clears the view. */
    [[nodiscard]] bool isDrawable() const noexcept
    {
#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
        return payload.has_value();
#else
        return false;
#endif
    }
};

#if defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER) || defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
// The worker cannot know the widget's next internal revision, so it packs
// with this placeholder; install replaces it on the GUI thread.
inline constexpr std::uint64_t kGraphicsViewerDeferredDrawRevision = 1;

// Runs one packing into `holder`, adds the scalar field that `colors` show, and
// records why it produced nothing. An allocation failure is a packing failure,
// never an exception escaping the worker.
template<class Pack>
void packDrawPayload(GraphicsViewerPreparedDrawPayload& holder, const std::size_t vertices,
                     const std::size_t indices, const ColorMappingSettings& colors,
                     const std::atomic<bool>* cancelled, Pack&& pack)
{
    try {
        holder.payload = pack();
        if (holder.payload && !ge::rhi::selectScalars(*holder.payload, colors, cancelled)) holder.payload.reset();
    } catch (const std::bad_alloc&) {
        holder.payload = std::nullopt;
        holder.failure = GraphicsViewerDrawFailure::NotEnoughMemory;
        return;
    }
    if (!holder.payload && (vertices > ge::rhi::kMaximumDrawVertices || indices > ge::rhi::kMaximumDrawIndices))
        holder.failure = GraphicsViewerDrawFailure::TooLarge;
}

// Packs the range Surface payload on the calling (worker) thread and releases
// the prepared arrays that only packing reads; the shared topology stays for
// picking and the topology cache.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packPreparedRangeDrawPayload(
    GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry& native,
    std::shared_ptr<const RangeFrame> source, const ColorMappingSettings& colors,
    const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    const std::size_t indices = native.topology
        ? std::visit([](const auto& cells) { return cells.connectivity.size(); }, native.topology->cells) : 0U;
    packDrawPayload(*holder, native.xyz.size() / 3U, indices, colors, cancelled, [&] {
        return ge::rhi::makeDrawPayload(
            native, std::move(source), kGraphicsViewerDeferredDrawRevision, cancelled);
    });
    std::vector<float>{}.swap(native.xyz);
    std::vector<float>{}.swap(native.heights);
    std::vector<float>{}.swap(native.intensity);
    std::vector<float>{}.swap(native.confidence);
    std::vector<std::uint8_t>{}.swap(native.rgb);
    return holder;
}

// Packs the organized PointCloud payload on the calling (worker) thread and
// releases the cloud spans that only packing reads. The point count is
// captured first so a failed packing still reports the valid cloud size.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packPreparedPointCloudDraw(
    PointCloudData& cloud, std::shared_ptr<const RangeFrame> source,
    std::vector<std::size_t>&& rowPointStarts, const ColorMappingSettings& colors,
    const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    holder->pointCount = cloud.isValid() ? cloud.xyz.size() / 3U : 0;
    packDrawPayload(*holder, holder->pointCount, 0U, colors, cancelled, [&] {
        return ge::rhi::makeDrawPayload(cloud,
            ge::rhi::OrganizedSource{std::move(source), std::move(rowPointStarts),
                kGraphicsViewerDeferredDrawRevision, {}, {}},
            cancelled);
    });
    cloud = PointCloudData{};
    return holder;
}

// Packs geometry that a frame supplies directly on the calling (worker)
// thread. The payload shares the frame's immutable samples for picking. The
// counts stay zero when packing fails, so the view is cleared.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectDraw(
    const PointCloudData& cloud, const ColorMappingSettings& colors, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    packDrawPayload(*holder, cloud.xyz.size() / 3U, 0U, colors, cancelled, [&] {
        return ge::rhi::makeDrawPayload(cloud, kGraphicsViewerDeferredDrawRevision, cancelled);
    });
    if (holder->payload) holder->pointCount = cloud.xyz.size() / 3U;
    return holder;
}

[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectDraw(
    const SurfaceMeshData& mesh, const ColorMappingSettings& colors, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    packDrawPayload(*holder, mesh.xyz.size() / 3U, mesh.triangles.size(), colors, cancelled, [&] {
        return ge::rhi::makeDrawPayload(mesh, kGraphicsViewerDeferredDrawRevision, cancelled);
    });
    if (holder->payload)
    {
        holder->pointCount = mesh.xyz.size() / 3U;
        holder->triangleCount = mesh.triangles.size() / 3U;
    }
    return holder;
}

[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectDraw(
    const GraphicsImage& image, const ColorMappingSettings& colors, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    const std::size_t samples = static_cast<std::size_t>((std::max)(image.width, 0))
        * static_cast<std::size_t>((std::max)(image.height, 0));
    packDrawPayload(*holder, samples, 0U, colors, cancelled, [&] {
        return ge::rhi::makeScalarImagePayload(image, kGraphicsViewerDeferredDrawRevision, cancelled);
    });
    return holder;
}
#endif
