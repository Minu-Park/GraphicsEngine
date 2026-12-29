#pragma once

/**
 * @file GraphicsRangeAssembly.h
 * @brief Adds a Range whose samples GraphicsEngine code placed itself, for example a file loader.
 *
 * A producer uses GraphicsFrameBuilder::Range instead, which also provides the memory.
 */

#include "engine/GraphicsFrameInternals.h"

#include <GraphicsEngine/frame/GraphicsAddedSamples.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

/**
 * @brief The samples of one new Range: arrays with one value for each sample, row by row.
 *
 * Every add() sets the references in the RangeFrame that name the samples. The Range itself is added afterwards, with
 * the same id and group.
 */
class GraphicsRangeSamples final
{
public:
    using Channel = graphics_frame_detail::AddedChannel;

    GraphicsRangeSamples(GraphicsFrameAssembler& builder, const std::string_view rangeId, const std::string_view groupId,
                         const int width, const int height)
        : m_builder(&builder)
        , m_width(width)
        , m_height(height)
    {
        GraphicsResourceDescriptor owner;
        owner.id = rangeId;
        owner.groupId = groupId;
        m_component = graphics_frame_detail::appendAddedSamples(builder.content(), owner);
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

private:
    GraphicsFrameAssembler* m_builder;
    int m_width;
    int m_height;
    std::size_t m_component = 0U;
};

/** Whether a resource refers to a source component, for its samples or as its origin. */
template <typename Payload>
[[nodiscard]] bool refersToGraphicsSource(const GraphicsResource<Payload>& resource, const std::string_view componentId)
{
    bool found = false;
    if constexpr (std::is_same_v<Payload, RangeFrame>)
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
    GraphicsSpan<float> heights;
};

inline void addGraphicsRange(GraphicsFrameAssembler& builder, const std::string_view id, GraphicsHeightGrid grid,
                             const std::string_view displayName, const std::string_view groupId = {})
{
    GraphicsRangeSamples samples(builder, id, groupId, grid.range.width, grid.range.height);
    samples.add(grid.heights, GraphicsChannelRole::CoordinateC, grid.range.z.samples);
    builder.addRange(id, std::move(grid.range), displayName, groupId);
}
