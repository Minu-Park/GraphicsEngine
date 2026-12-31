#pragma once

/**
 * @file GraphicsResourceAssembly.h
 * @brief Adds a resource whose samples GraphicsEngine code placed itself, for example a file loader.
 *
 * A producer uses GraphicsFrameBuilder instead, which also provides the memory.
 */

#include "engine/GraphicsFrameInternals.h"

#include <GraphicsEngine/frame/GraphicsAddedSamples.h>

#include <algorithm>
#include <initializer_list>
#include <optional>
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

    /** A copy of a channel of another resource, whose kind of numbers and number of bits `original` tells. */
    template <typename T>
    void addCopy(const GraphicsSpan<T>& samples, const GraphicsChannel& original, GraphicsChannelRef& reference)
    {
        auto& component = m_builder->content().sourceComponents[m_component];
        const std::size_t part = graphics_frame_detail::declareCopiedPart<T>(component, m_width, m_height, &original,
                                                                             &reference, 1U);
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

/** An image in a standard format with one plane, before it belongs to a frame. */
struct GraphicsStoredImage
{
    GraphicsSpan<std::uint8_t> samples;
    int width = 0;
    int height = 0;
    std::size_t stride = 0U;
    GraphicsPixelFormat format = GraphicsPixelFormat::Unknown;
    /** RGB followed by a fourth sample of unknown role, not alpha. */
    bool rgbWithUnknown = false;

    [[nodiscard]] explicit operator bool() const noexcept { return !samples.empty(); }
};

/** Adds RGB pixels whose fourth sample is kept as a channel of unknown role. */
template <typename Sample>
inline void addGraphicsRgbWithUnknown(GraphicsFrameAssembler& builder, const std::string_view id,
                                      const GraphicsStoredImage& stored, const std::string_view displayName,
                                      const std::string_view groupId)
{
    using namespace graphics_frame_detail;
    GraphicsImage image;
    image.width = stored.width;
    image.height = stored.height;
    const std::size_t index = appendAddedSamples(builder.content(), id, groupId);
    auto& component = builder.content().sourceComponents[index];
    const std::size_t part = declareNumbers<Sample>(component, stored.width, stored.height, 4U);
    GraphicsChannelRef unused;
    declareNumber<Sample>(component, part, 0U, 4U, GraphicsChannelRole::Red, image.channels[0]);
    declareNumber<Sample>(component, part, 1U, 4U, GraphicsChannelRole::Green, image.channels[1]);
    declareNumber<Sample>(component, part, 2U, 4U, GraphicsChannelRole::Blue, image.channels[2]);
    declareNumber<Sample>(component, part, 3U, 4U, GraphicsChannelRole::Unknown, unused);
    component.payload.partBytes[part] = stored.samples;
    builder.addImage(id, std::move(image), displayName, groupId);
}

/** Adds an image whose numbers have the byte order of this computer. */
inline void addGraphicsImage(GraphicsFrameAssembler& builder, const std::string_view id, const GraphicsStoredImage& stored,
                             const std::string_view displayName, const std::string_view groupId = {})
{
    using namespace graphics_frame_detail;
    if (stored.rgbWithUnknown && stored.format == GraphicsPixelFormat::RGB8)
    {
        addGraphicsRgbWithUnknown<std::uint8_t>(builder, id, stored, displayName, groupId);
        return;
    }
    if (stored.rgbWithUnknown && stored.format == GraphicsPixelFormat::RGB16)
    {
        addGraphicsRgbWithUnknown<std::uint16_t>(builder, id, stored, displayName, groupId);
        return;
    }
    GraphicsImage image;
    image.width = stored.width;
    image.height = stored.height;
    StandardImagePlan plan;
    if (planStandardImage(stored.format, stored.width, stored.height, static_cast<int>(stored.stride), plan) == nullptr)
    {
        const std::size_t index = appendAddedSamples(builder.content(), id, groupId);
        auto& component = builder.content().sourceComponents[index];
        declareStandardImage(component, plan, stored.format, stored.stride, GraphicsSampleByteOrder::Unspecified, image);
        component.payload.partBytes.front() = stored.samples;
    }
    // An image without samples makes publish() fail.
    builder.addImage(id, std::move(image), displayName, groupId);
}

/** Whether a resource refers to a source component, for its samples or as its origin. */
template <typename Payload>
[[nodiscard]] bool refersToGraphicsSource(const GraphicsResource<Payload>& resource, const std::string_view componentId)
{
    bool found = false;
    if constexpr (!std::is_same_v<Payload, GraphicsSampleComponent>)
        graphics_frame_detail::forEachChannelRef(resource.payload, [&](const GraphicsChannelRef& reference) {
            found = found || reference.componentId == componentId;
        });
    for (const auto& origin : resource.descriptor.derivedFromSources) found = found || origin.sourceComponentId == componentId;
    return found;
}

/** Tells that a new resource was calculated from points: the components that hold what @p points refers to. */
inline void addGraphicsOrigins(GraphicsResourceDescriptor& descriptor, const GraphicsPointSet& points)
{
    auto& origins = descriptor.derivedFromSources;
    graphics_frame_detail::forEachChannelRef(points, [&](const GraphicsChannelRef& reference) {
        if (std::none_of(origins.begin(), origins.end(), [&](const GraphicsSourceReference& origin) {
                return origin.sourceComponentId == reference.componentId;
            }))
            origins.push_back({reference.componentId, std::nullopt});
    });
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
