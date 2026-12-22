#pragma once

// Private to the Viewer worker and its 3D adapter. A payload packed on the
// derived worker travels in one of these holders to the GUI thread, where the
// widget stamps its inspection revision and resource and installs it.
#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "graphics/rhi/RhiDrawCore.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// The worker cannot know the widget's next internal revision, so it packs
// with this placeholder; install replaces it on the GUI thread.
inline constexpr std::uint64_t kGraphicsViewerDeferredDrawRevision = 1;

struct GraphicsViewerPreparedDrawPayload
{
    std::optional<ge::rhi::DrawPayload> payload;
};

struct GraphicsViewerPreparedPointCloudDraw
{
    std::optional<ge::rhi::DrawPayload> payload;
};

// Packs the range Surface payload on the calling (worker) thread and releases
// the prepared arrays that only packing reads; the shared topology stays for
// picking and the topology cache.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packPreparedRangeDrawPayload(
    GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry& native,
    std::shared_ptr<const RangeFrame> source, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    holder->payload = ge::rhi::makeDrawPayload(
        native, std::move(source), kGraphicsViewerDeferredDrawRevision, cancelled);
    std::vector<float>{}.swap(native.xyz);
    std::vector<float>{}.swap(native.heights);
    std::vector<float>{}.swap(native.intensity);
    std::vector<float>{}.swap(native.confidence);
    std::vector<std::uint8_t>{}.swap(native.rgb);
    return holder;
}

// Packs the organized PointCloud payload on the calling (worker) thread and
// releases the cloud spans that only packing reads.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedPointCloudDraw> packPreparedPointCloudDraw(
    PointCloudData& cloud, std::shared_ptr<const RangeFrame> source,
    std::vector<std::size_t>&& rowPointStarts, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedPointCloudDraw>();
    holder->payload = ge::rhi::makeDrawPayload(cloud,
        ge::rhi::OrganizedSource{std::move(source), std::move(rowPointStarts),
            kGraphicsViewerDeferredDrawRevision, {}, {}},
        cancelled);
    cloud = PointCloudData{};
    return holder;
}
