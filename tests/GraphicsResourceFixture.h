#pragma once

#include "data/GraphicsResourceAssembly.h"
#include "data/GraphicsResourceHandle.h"
#include "engine/GraphicsFrameInternals.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

/** One scalar field of points or a Range. */
struct PointFieldSamples
{
    std::string name;
    std::vector<float> values;
    MeasurementFieldDescriptor descriptor;
};

/**
 * A Range together with its samples, row by row. An empty vector is a field that the Range does not have.
 *
 * Size, unit, calibration and descriptors are those of the RangeFrame. The channels that its fields refer to are only
 * set in the frame that addTo() or publishedRange() fills.
 */
struct RangeSamples : RangeFrame
{
    std::vector<float> zValues;
    std::vector<float> xValues;
    std::vector<float> yValues;
    std::vector<float> intensityValues;
    std::vector<float> confidenceValues;
    /** Three numbers for each sample. */
    std::vector<std::uint8_t> rgb;
    /** Zero marks an invalid sample of the field. */
    std::vector<std::uint8_t> validMask;
    std::vector<std::uint8_t> intensityValidMask;
    std::vector<std::uint8_t> confidenceValidMask;
    /** Become RangeFrame::scalarFields. */
    std::vector<PointFieldSamples> scalarValues;

    RangeSamples() = default;
    RangeSamples(const int columns, const int rows, std::vector<float> heights)
        : zValues(std::move(heights))
    {
        width = columns;
        height = rows;
    }

    /** Adds the Range and copies its samples. A vector of another size makes the frame invalid. */
    void addTo(GraphicsFrameAssembler& builder, const std::string_view id = "range",
               const std::string_view displayName = {}, const std::string_view groupId = {}) const
    {
        using Channel = GraphicsResourceSamples::Channel;
        using Role = GraphicsChannelRole;
        RangeFrame range = *this;
        GraphicsResourceSamples samples(builder, id, groupId, width, height);
        const auto count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        const auto add = [&](const auto& values, const std::initializer_list<Channel> channels) {
            if (values.empty()) return;
            auto copied = builder.copy(values.data(), values.size());
            if (values.size() == count * channels.size() && copied) samples.add(copied.value(), channels);
            else range.width = 0;
        };
        add(zValues, {{Role::CoordinateC, &range.z.samples}});
        add(xValues, {{Role::CoordinateA, &range.x.samples}});
        add(yValues, {{Role::CoordinateB, &range.y.samples}});
        add(intensityValues, {{Role::Intensity, &range.intensity.samples}});
        add(confidenceValues, {{Role::Confidence, &range.confidence.samples}});
        add(rgb, {{Role::Red, &range.color.red}, {Role::Green, &range.color.green}, {Role::Blue, &range.color.blue}});
        add(validMask, {{Role::Validity, &range.z.validity}});
        add(intensityValidMask, {{Role::Validity, &range.intensity.validity}});
        add(confidenceValidMask, {{Role::Validity, &range.confidence.validity}});
        range.scalarFields.reserve(scalarValues.size());
        for (const auto& field : scalarValues)
        {
            range.scalarFields.push_back({field.name, {}, field.descriptor});
            add(field.values, {{Role::Unknown, &range.scalarFields.back().values.samples}});
        }
        builder.addRange(id, std::move(range), displayName, groupId);
    }
};

/** The Range as the only one of a frame. Empty if a frame cannot hold it. */
[[nodiscard]] inline GraphicsRangeHandle publishedRange(const RangeSamples& range)
{
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    range.addTo(builder);
    const auto frame = builder.publish();
    return frame ? GraphicsRangeHandle(frame.value(), frame.value().ranges().front()) : GraphicsRangeHandle();
}

/** A point cloud or a surface together with its samples. An empty vector is something that it does not have. */
template <typename Payload>
struct PointSamples
{
    GraphicsLengthUnit lengthUnit = GraphicsLengthUnit::Unspecified;
    /** Three numbers for each point. */
    std::vector<float> xyz;
    std::vector<std::uint8_t> rgb;
    std::vector<PointFieldSamples> scalarFields;
    /** Only for a surface: three points for each triangle. */
    std::vector<std::uint32_t> triangles;

    /** Adds the resource and copies its samples. A vector of another size makes the frame invalid. */
    void addTo(GraphicsFrameAssembler& builder, const std::string_view id,
               const std::string_view displayName = {}, const std::string_view groupId = {},
               const std::optional<InitialView3D>& view = {}) const
    {
        Payload payload;
        payload.lengthUnit = lengthUnit;
        payload.pointCount = xyz.size() / 3U;
        payload.scalarFields.reserve(scalarFields.size());
        for (const auto& field : scalarFields) payload.scalarFields.push_back({field.name, {}, field.descriptor});

        GraphicsResourceSamples samples(builder, id, groupId, payload);
        bool isComplete = xyz.size() % 3U == 0U;
        const auto copied = [&](const auto& values, const std::size_t perPoint) {
            isComplete = isComplete && values.size() == payload.pointCount * perPoint;
            return isComplete && !values.empty() ? builder.copy(values.data(), values.size()).value()
                                                 : GraphicsSpan<std::decay_t<decltype(values[0])>>();
        };
        if (const auto points = copied(xyz, 3U); !points.empty()) samples.addXyz(points, payload);
        if (!rgb.empty())
            if (const auto colors = copied(rgb, 3U); !colors.empty()) samples.addColor(colors, payload.color);
        for (std::size_t index = 0U; index < scalarFields.size(); ++index)
            if (const auto values = copied(scalarFields[index].values, 1U); !values.empty())
                samples.add(values, GraphicsChannelRole::Unknown, payload.scalarFields[index].values.samples);
        if constexpr (std::is_same_v<Payload, SurfaceMeshData>)
        {
            isComplete = isComplete && !triangles.empty() && triangles.size() % 3U == 0U;
            if (isComplete)
                addGraphicsTriangles(builder, id, groupId, builder.copy(triangles.data(), triangles.size()).value(), payload);
            if (!isComplete) payload.pointCount = (std::numeric_limits<std::size_t>::max)();
            builder.addSurface(id, std::move(payload), displayName, groupId, view);
        }
        else
        {
            if (!isComplete) payload.pointCount = (std::numeric_limits<std::size_t>::max)();
            builder.addPointCloud(id, std::move(payload), displayName, groupId, view);
        }
    }
};
using CloudSamples = PointSamples<PointCloudData>;
using SurfaceSamples = PointSamples<SurfaceMeshData>;

/** The point cloud or the surface as the only one of a frame. Empty if a frame cannot hold it. */
template <typename Payload>
[[nodiscard]] inline GraphicsResourceHandle<Payload> publishedPoints(const PointSamples<Payload>& points)
{
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    points.addTo(builder, "points");
    const auto frame = builder.publish();
    if (!frame) return {};
    if constexpr (std::is_same_v<Payload, SurfaceMeshData>) return {frame.value(), frame.value().surfaces().front()};
    else return {frame.value(), frame.value().pointClouds().front()};
}

/** The memory of the part that a channel lies in. Allocates nothing for declared channels. */
[[nodiscard]] inline GraphicsSpan<std::uint8_t> samplesOf(const GraphicsFrame& frame, const GraphicsChannelRef& reference)
{
    for (const auto& component : frame.sourceComponents())
    {
        if (component.descriptor.id != reference.componentId) continue;
        const auto& declared = component.payload.layout.channels;
        const auto part = declared.empty()
            ? graphicsChannelLayout(component.payload.layout).channels[reference.channel].position->part
            : declared[reference.channel].position->part;
        return component.payload.partBytes[part];
    }
    return {};
}

/** The stored numbers of a channel that has a part of its own without padding, as addTo() makes them. */
template <typename T = float>
[[nodiscard]] std::vector<T> storedSamples(const GraphicsFrame& frame, const GraphicsChannelRef& reference)
{
    const auto bytes = samplesOf(frame, reference);
    const auto samples = GraphicsFrameAssembler::slice<T>(bytes, 0U, bytes.size() / sizeof(T)).value();
    return {samples.begin(), samples.end()};
}

/** A Range of a frame with its stored samples as plain numbers, whatever type and place they have. */
[[nodiscard]] inline RangeSamples rangeSamples(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    RangeSamples result;
    static_cast<RangeFrame&>(result) = frame.ranges()[index].payload;
    const auto read = [&](auto& values, const std::initializer_list<const GraphicsChannelRef*> channels) {
        std::size_t next = 0U;
        for (const GraphicsChannelRef* const reference : channels)
        {
            const std::size_t first = next++;
            if (!*reference) continue;
            const auto channel = frame.read(*reference);
            values.resize(static_cast<std::size_t>(result.width) * static_cast<std::size_t>(result.height) * channels.size());
            for (std::size_t at = first, sample = 0U; at < values.size(); at += channels.size(), ++sample)
            {
                const int column = static_cast<int>(sample % static_cast<std::size_t>(result.width));
                const int row = static_cast<int>(sample / static_cast<std::size_t>(result.width));
                values[at] = static_cast<std::decay_t<decltype(values[at])>>(channel.value(column, row).value());
            }
        }
    };
    read(result.zValues, {&result.z.samples});
    read(result.xValues, {&result.x.samples});
    read(result.yValues, {&result.y.samples});
    read(result.intensityValues, {&result.intensity.samples});
    read(result.confidenceValues, {&result.confidence.samples});
    read(result.rgb, {&result.color.red, &result.color.green, &result.color.blue});
    read(result.validMask, {&result.z.validity});
    read(result.intensityValidMask, {&result.intensity.validity});
    read(result.confidenceValidMask, {&result.confidence.validity});
    return result;
}

/** The samples of a point cloud or a surface as plain numbers. Scalar fields are calibrated, with NaN where they are invalid. */
template <typename Payload>
[[nodiscard]] inline PointSamples<Payload> pointSamples(const GraphicsResourceHandle<Payload>& points)
{
    PointSamples<Payload> result;
    result.lengthUnit = points->lengthUnit;
    const auto read = [&](auto& values, const std::initializer_list<const GraphicsChannelRef*> channels) {
        values.resize(points->pointCount * channels.size());
        std::size_t next = 0U;
        for (const GraphicsChannelRef* const reference : channels)
        {
            const auto channel = points.frame().read(*reference);
            std::size_t at = next++;
            for (std::size_t point = 0U; point < points->pointCount; ++point, at += channels.size())
                values[at] = static_cast<std::decay_t<decltype(values[at])>>(
                    channel.value(static_cast<int>(point), 0).value());
        }
    };
    read(result.xyz, {&points->x.samples, &points->y.samples, &points->z.samples});
    if (points->color) read(result.rgb, {&points->color.red, &points->color.green, &points->color.blue});
    for (const auto& field : points->scalarFields)
    {
        auto& stored = result.scalarFields.emplace_back();
        stored.name = field.name;
        stored.descriptor = field.descriptor;
        const auto values = points.frame().read(field.values);
        stored.values.reserve(points->pointCount);
        for (int point = 0; point < static_cast<int>(points->pointCount); ++point)
            stored.values.push_back(static_cast<float>(
                values.physical(point, 0).value_or(std::numeric_limits<double>::quiet_NaN())));
    }
    if constexpr (std::is_same_v<Payload, SurfaceMeshData>)
    {
        const auto corners = points.frame().read(points->triangles);
        for (int triangle = 0; triangle < static_cast<int>(points->triangleCount); ++triangle)
            for (int corner = 0; corner < 3; ++corner)
                result.triangles.push_back(static_cast<std::uint32_t>(corners.value(corner, triangle).value()));
    }
    return result;
}
[[nodiscard]] inline CloudSamples cloudSamples(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    return pointSamples(GraphicsPointCloudHandle(frame, frame.pointClouds()[index]));
}
[[nodiscard]] inline SurfaceSamples surfaceSamples(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    return pointSamples(GraphicsSurfaceHandle(frame, frame.surfaces()[index]));
}
