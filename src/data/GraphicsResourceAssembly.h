#pragma once

/**
 * @file GraphicsResourceAssembly.h
 * @brief Adds a resource whose samples GraphicsEngine code placed itself, for example a file loader.
 *
 * A producer uses GraphicsFrameBuilder instead, which also provides the memory.
 */

#include "engine/GraphicsFrameInternals.h"

#include <GraphicsEngine/frame/GraphicsAddedSamples.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

/**
 * @brief The samples of one new Range, point cloud or surface: arrays with one value for each sample, row by row.
 *
 * Every add() sets the references in the resource that name the samples. The resource itself is added afterwards, with
 * the same id and group.
 */
class GraphicsResourceSamples final
{
public:
    using Channel = graphics_frame_detail::AddedChannel;

    GraphicsResourceSamples(GraphicsFrameAssembler& builder, const std::string_view resourceId,
                            const std::string_view groupId, const int width, const int height)
        : m_builder(&builder)
        , m_width(width)
        , m_height(height)
    {
        m_component = graphics_frame_detail::appendAddedSamples(builder.content(), resourceId, groupId);
    }

    /** For a point cloud or a surface, which has at most INT_MAX points. */
    GraphicsResourceSamples(GraphicsFrameAssembler& builder, const std::string_view resourceId,
                            const std::string_view groupId, const GraphicsPointSet& points)
        : GraphicsResourceSamples(builder, resourceId, groupId, static_cast<int>(points.pointCount), 1)
    {
    }

    template <typename T>
    void add(const GraphicsSpan<T>& samples, const GraphicsChannelRole role, GraphicsChannelRef& reference)
    {
        add(samples, {Channel{role, &reference}});
    }

    /** Several values side by side for each sample. */
    template <typename T>
    void add(const GraphicsSpan<T>& samples, const std::initializer_list<Channel> channels)
    {
        auto& component = m_builder->content().sourceComponents[m_component];
        const std::size_t part = graphics_frame_detail::declareAddedPart<T>(component, m_width, m_height, channels);
        component.payload.partBytes[part] = GraphicsFrameAssembler::asBytes(samples);
    }

    /** The coordinates of points, side by side. */
    template <typename T>
    void addXyz(const GraphicsSpan<T>& samples, GraphicsPointSet& points)
    {
        add(samples, {{GraphicsChannelRole::CoordinateA, &points.x.samples},
                      {GraphicsChannelRole::CoordinateB, &points.y.samples},
                      {GraphicsChannelRole::CoordinateC, &points.z.samples}});
    }

    /** Red, green and blue, side by side. */
    template <typename T>
    void addColor(const GraphicsSpan<T>& samples, GraphicsColorField& color)
    {
        add(samples, {{GraphicsChannelRole::Red, &color.red}, {GraphicsChannelRole::Green, &color.green},
                      {GraphicsChannelRole::Blue, &color.blue}});
    }

private:
    GraphicsFrameAssembler* m_builder;
    int m_width;
    int m_height;
    std::size_t m_component = 0U;
};

/** Three point indices for each triangle. The surface itself is added afterwards, with the same id and group. */
inline void addGraphicsTriangles(GraphicsFrameAssembler& builder, const std::string_view surfaceId,
                                 const std::string_view groupId, const GraphicsSpan<std::uint32_t>& indices,
                                 SurfaceMeshData& surface)
{
    using namespace graphics_frame_detail;
    surface.triangleCount = indices.size() / 3U;
    const std::size_t index = appendAddedSamples(builder.content(), surfaceId, groupId, kAddedTriangles);
    auto& component = builder.content().sourceComponents[index];
    const std::size_t part = declareAddedPart<std::uint32_t>(component, 3, static_cast<int>(surface.triangleCount),
                                                            {{GraphicsChannelRole::Index, &surface.triangles}});
    component.payload.partBytes[part] = GraphicsFrameAssembler::asBytes(indices);
}

/** Whether a resource refers to a source component, for its samples or as its origin. */
template <typename Payload>
[[nodiscard]] bool refersToGraphicsSource(const GraphicsResource<Payload>& resource, const std::string_view componentId)
{
    bool found = false;
    if constexpr (std::is_same_v<Payload, RangeFrame> || std::is_base_of_v<GraphicsPointSet, Payload>)
        graphics_frame_detail::forEachChannelRef(resource.payload, [&](const GraphicsChannelRef& reference) {
            found = found || reference.componentId == componentId;
        });
    for (const auto& alias : resource.descriptor.sampleAliases) found = found || alias.sourceComponentId == componentId;
    for (const auto& origin : resource.descriptor.derivedFromSources) found = found || origin.sourceComponentId == componentId;
    return found;
}

/** A Range that only has heights, before it belongs to a frame. NaN marks a missing height. */
struct GraphicsHeightGrid
{
    /** Everything except the reference to the heights. */
    RangeFrame range;
    /** `double` for heights that `float` would round. */
    std::variant<GraphicsSpan<float>, GraphicsSpan<double>> heights;

    [[nodiscard]] std::size_t size() const
    {
        return std::visit([](const auto& samples) { return samples.size(); }, heights);
    }
    [[nodiscard]] double height(const std::size_t index) const
    {
        return std::visit([index](const auto& samples) { return static_cast<double>(samples[index]); }, heights);
    }
};

inline void addGraphicsRange(GraphicsFrameAssembler& builder, const std::string_view id, GraphicsHeightGrid grid,
                             const std::string_view displayName, const std::string_view groupId = {})
{
    GraphicsResourceSamples samples(builder, id, groupId, grid.range.width, grid.range.height);
    std::visit([&](const auto& heights) { samples.add(heights, GraphicsChannelRole::CoordinateC, grid.range.z.samples); },
               grid.heights);
    builder.addRange(id, std::move(grid.range), displayName, groupId);
}
