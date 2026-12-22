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

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <utility>
#include <vector>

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

// Packs the range Surface payload on the calling (worker) thread and releases
// the prepared arrays that only packing reads; the shared topology stays for
// picking and the topology cache. An allocation failure while packing is a
// packing failure (empty payload), never an exception escaping the worker.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packPreparedRangeDrawPayload(
    GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry& native,
    std::shared_ptr<const RangeFrame> source, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    try {
        holder->payload = ge::rhi::makeDrawPayload(
            native, std::move(source), kGraphicsViewerDeferredDrawRevision, cancelled);
    } catch (const std::bad_alloc&) {
        holder->payload = std::nullopt;
    }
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
    std::vector<std::size_t>&& rowPointStarts, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    holder->pointCount = cloud.isValid() ? cloud.xyz.size() / 3U : 0;
    try {
        holder->payload = ge::rhi::makeDrawPayload(cloud,
            ge::rhi::OrganizedSource{std::move(source), std::move(rowPointStarts),
                kGraphicsViewerDeferredDrawRevision, {}, {}},
            cancelled);
    } catch (const std::bad_alloc&) {
        holder->payload = std::nullopt;
    }
    cloud = PointCloudData{};
    return holder;
}

// Packs geometry that a frame supplies directly on the calling (worker)
// thread. The payload shares the frame's immutable samples for picking. The
// counts stay zero when packing fails, so the view is cleared.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectDraw(
    const PointCloudData& cloud, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    holder->payload = ge::rhi::makeDrawPayload(cloud, kGraphicsViewerDeferredDrawRevision, cancelled);
    if (holder->payload) holder->pointCount = cloud.xyz.size() / 3U;
    return holder;
}

[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectDraw(
    const SurfaceMeshData& mesh, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    holder->payload = ge::rhi::makeDrawPayload(mesh, kGraphicsViewerDeferredDrawRevision, cancelled);
    if (holder->payload)
    {
        holder->pointCount = mesh.xyz.size() / 3U;
        holder->triangleCount = mesh.triangles.size() / 3U;
    }
    return holder;
}

[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectDraw(
    const GraphicsImage& image, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    holder->payload = ge::rhi::makeScalarImagePayload(image, kGraphicsViewerDeferredDrawRevision, cancelled);
    return holder;
}
#endif
