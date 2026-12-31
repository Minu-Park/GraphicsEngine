#pragma once

#include "data/GraphicsImageReader.h"

// Private to the Viewer worker and its 3D adapter. A payload packed on the
// derived worker travels in this holder to the GUI thread, where the widget
// stamps its inspection revision and resource and installs it.
#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "graphics/rhi/RhiDrawCore.h"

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
    std::optional<ge::rhi::DrawPayload> payload;
    /** Point count of a cloud or a directly supplied mesh. An organized cloud
     *  keeps it also when packing failed, because its spans were released;
     *  zero for a derived surface and for an invalid cloud. */
    std::size_t pointCount = 0;
    /** Triangle count of a directly supplied mesh, otherwise zero. */
    std::size_t triangleCount = 0;
    /** Reason of a failed packing that the user can act on, otherwise None. */
    GraphicsViewerDrawFailure failure = GraphicsViewerDrawFailure::None;

    /** A superseded result can only display actual geometry, not an empty result. */
    [[nodiscard]] bool isDrawable() const noexcept
    {
        return payload && !payload->vertices.empty();
    }
    /** Successful direct geometry measurement with no drawn points or triangles. */
    [[nodiscard]] bool isAcceptedEmpty() const noexcept
    {
        return payload && payload->isAcceptedEmpty();
    }
};

// The worker cannot know the widget's next internal revision, so it packs
// with this placeholder; install replaces it on the GUI thread.
inline constexpr std::uint64_t kGraphicsViewerDeferredDrawRevision = 1;

// Runs one packing into `holder`, adds the scalar field that `colors` show, and
// records why it produced nothing. An allocation failure is a packing failure,
// never an exception escaping the worker.
template<class Pack>
void packDrawPayload(GraphicsViewerPreparedDrawPayload& holder, const std::size_t vertices,
                     const std::size_t indices, const ScalarColors& colors,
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

// Packs the Range Surface directly from original samples and prepared
// topology on the worker thread. The topology stays for picking and caching.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packPreparedRangeDrawPayload(
    const GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry& native,
    GraphicsRangeHandle source, const ScalarColors& colors,
    const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    const std::size_t indices = native.topology
        ? std::visit([](const auto& cells) { return cells.connectivity.size(); }, native.topology->cells) : 0U;
    const std::size_t vertices = native.topology ? native.topology->validIndices.size() : 0U;
    packDrawPayload(*holder, vertices, indices, colors, cancelled, [&] {
        return ge::rhi::makeDrawPayload(
            native.topology, std::move(source), kGraphicsViewerDeferredDrawRevision, cancelled);
    });
    return holder;
}

// Packs the organized PointCloud directly from the Range and its row prefix.
// The point count is captured first so a failed packing still reports it.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packPreparedPointCloudDraw(
    GraphicsRangeHandle source,
    std::vector<std::size_t>&& rowPointStarts, const ScalarColors& colors,
    const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    holder->pointCount = rowPointStarts.empty() ? 0U : rowPointStarts.back();
    packDrawPayload(*holder, holder->pointCount, 0U, colors, cancelled, [&] {
        return ge::rhi::makeDrawPayload(
            ge::rhi::OrganizedSource{std::move(source), std::move(rowPointStarts),
                kGraphicsViewerDeferredDrawRevision, {}, {}},
            cancelled);
    });
    return holder;
}

// Packs geometry that a frame supplies directly on the calling (worker)
// thread. The payload keeps the frame for picking. The counts stay zero when
// packing fails, so the view is cleared.
[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectDraw(
    const GraphicsPointCloudHandle& cloud, const ScalarColors& colors, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    packDrawPayload(*holder, cloud->pointCount, 0U, colors, cancelled, [&] {
        return ge::rhi::makeDrawPayload(cloud, kGraphicsViewerDeferredDrawRevision, cancelled);
    });
    if (holder->payload) holder->pointCount = cloud->pointCount;
    return holder;
}

[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectDraw(
    const GraphicsSurfaceHandle& mesh, const ScalarColors& colors, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    packDrawPayload(*holder, mesh->pointCount, mesh->triangleCount * 3U, colors, cancelled, [&] {
        return ge::rhi::makeDrawPayload(mesh, kGraphicsViewerDeferredDrawRevision, cancelled);
    });
    if (holder->payload)
    {
        holder->pointCount = mesh->pointCount;
        holder->triangleCount = mesh->triangleCount;
    }
    return holder;
}

[[nodiscard]] inline std::shared_ptr<GraphicsViewerPreparedDrawPayload> packDirectDraw(
    const GraphicsImageHandle& image, const ScalarColors& colors, const std::atomic<bool>* cancelled)
{
    auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
    if (!image) return holder;
    const std::size_t samples = static_cast<std::size_t>((std::max)(image->width, 0))
        * static_cast<std::size_t>((std::max)(image->height, 0));
    packDrawPayload(*holder, samples, 0U, colors, cancelled, [&] {
        return ge::rhi::makeScalarImagePayload(image, kGraphicsViewerDeferredDrawRevision, cancelled);
    });
    return holder;
}
