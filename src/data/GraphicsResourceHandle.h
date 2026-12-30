#pragma once

/**
 * @file GraphicsResourceHandle.h
 * @brief One resource of a frame together with the frame that holds its samples.
 */

#include <GraphicsEngine/GraphicsFrame.h>

#include <string_view>
#include <utility>

// Loops over all samples of a resource call these functions, and MSVC does not always inline them there by itself.
#if defined(_MSC_VER)
#define GRAPHICSENGINE_SAMPLE_INLINE __forceinline
#else
#define GRAPHICSENGINE_SAMPLE_INLINE inline __attribute__((always_inline))
#endif

/**
 * @brief Keeps a resource usable after the function that received the frame returned.
 *
 * A resource only refers to its samples, which belong to the frame. Code that stores a resource or passes it to another
 * thread therefore uses this handle and not a pointer to the payload. A copy shares the frame and copies no samples,
 * but it keeps the memory of the whole frame in use. An empty handle has no resource.
 */
template <typename Payload>
class GraphicsResourceHandle final
{
public:
    GraphicsResourceHandle() noexcept = default;

    /** `resource` is an element of `frame`, not a copy of one. */
    GraphicsResourceHandle(GraphicsFrame frame, const GraphicsResource<Payload>& resource) noexcept
        : m_frame(std::move(frame))
        , m_resource(&resource)
    {
    }

    [[nodiscard]] explicit operator bool() const noexcept { return m_resource != nullptr; }
    [[nodiscard]] const Payload& operator*() const noexcept { return m_resource->payload; }
    [[nodiscard]] const Payload* operator->() const noexcept { return &m_resource->payload; }

    [[nodiscard]] const GraphicsResource<Payload>& resource() const noexcept { return *m_resource; }
    [[nodiscard]] const GraphicsResourceDescriptor& descriptor() const noexcept { return m_resource->descriptor; }
    [[nodiscard]] const GraphicsFrame& frame() const noexcept { return m_frame; }

    /** Whether there is a resource and it can be used. */
    [[nodiscard]] bool isValid() const { return m_resource != nullptr && m_resource->isValid(); }

    void reset() noexcept { *this = {}; }

    /** The same resource of the same frame. Equal samples in another frame are not the same resource. */
    [[nodiscard]] friend bool operator==(const GraphicsResourceHandle& left, const GraphicsResourceHandle& right) noexcept
    {
        return left.m_resource == right.m_resource;
    }
    [[nodiscard]] friend bool operator!=(const GraphicsResourceHandle& left, const GraphicsResourceHandle& right) noexcept
    {
        return !(left == right);
    }

private:
    GraphicsFrame m_frame;
    /** Inside the content that `m_frame` shares, which does not move or change. */
    const GraphicsResource<Payload>* m_resource = nullptr;
};

using GraphicsImageHandle = GraphicsResourceHandle<GraphicsImage>;
using GraphicsRangeHandle = GraphicsResourceHandle<RangeFrame>;
using GraphicsPointCloudHandle = GraphicsResourceHandle<PointCloudData>;
using GraphicsSurfaceHandle = GraphicsResourceHandle<SurfaceMeshData>;

/** The element of `resources`, a list of `frame`, with this id, or an empty handle. */
template <typename Payload>
[[nodiscard]] GraphicsResourceHandle<Payload> findGraphicsResource(
    const GraphicsFrame& frame, const GraphicsResourceView<GraphicsResource<Payload>> resources,
    const std::string_view id) noexcept
{
    for (const auto& resource : resources)
        if (resource.descriptor.id == id) return {frame, resource};
    return {};
}
