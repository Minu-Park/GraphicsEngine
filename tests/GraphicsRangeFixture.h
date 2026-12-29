#pragma once

#include "data/GraphicsRangeAssembly.h"
#include "data/GraphicsResourceHandle.h"
#include "engine/GraphicsFrameInternals.h"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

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
        using Channel = GraphicsRangeSamples::Channel;
        using Role = GraphicsChannelRole;
        RangeFrame range = *this;
        GraphicsRangeSamples samples(builder, id, groupId, width, height);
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
