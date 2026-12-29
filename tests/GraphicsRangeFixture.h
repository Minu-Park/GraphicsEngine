#pragma once

#include "data/GraphicsResourceHandle.h"

#include <GraphicsEngine/frame/GraphicsFrameBuilder.h>

#include <cstdint>
#include <string_view>
#include <vector>

/** A Range with samples in vectors, row by row. An empty vector is a field that the Range does not have. */
struct RangeSamples
{
    /** Size, unit, calibration and descriptors. publish() sets the channels that the fields refer to. */
    RangeFrame range;
    std::vector<float> z;
    std::vector<float> x;
    std::vector<float> y;
    std::vector<float> intensity;
    std::vector<float> confidence;
    /** Three numbers for each sample. */
    std::vector<std::uint8_t> color;
    /** Zero marks an invalid sample of the field. */
    std::vector<std::uint8_t> zValid;
    std::vector<std::uint8_t> intensityValid;
    std::vector<std::uint8_t> confidenceValid;

    RangeSamples() = default;
    RangeSamples(const int width, const int height, std::vector<float> heights)
        : z(std::move(heights))
    {
        range.width = width;
        range.height = height;
    }

    void addTo(GraphicsFrameBuilder& builder, const std::string_view id = "range") const
    {
        const auto target = builder.addRange(id, range.width, range.height);
        *target = range;
        const auto samples = static_cast<std::size_t>(range.width) * static_cast<std::size_t>(range.height);
        const auto put = [&](const auto& values, const auto& add, const std::size_t each = 1U) {
            if (values.empty()) return;
            // The builder reads as many samples as the Range has.
            if (values.size() == samples * each) add(values.data());
            else (void)builder.reserve(0U);
        };
        put(z, [&](const float* const values) { target.addZ(values); });
        const auto mode = target->xyCoordinateMode;
        put(x, [&](const float* const values) { target.addX(values); });
        put(y, [&](const float* const values) { target.addY(values); });
        target->xyCoordinateMode = mode;
        put(intensity, [&](const float* const values) { target.addIntensity(values); });
        put(confidence, [&](const float* const values) { target.addConfidence(values); });
        put(color, [&](const std::uint8_t* const values) { target.addColor(values); }, 3U);
        put(zValid, [&](const std::uint8_t* const values) { target.addValidity(target->z, values); });
        put(intensityValid, [&](const std::uint8_t* const values) { target.addValidity(target->intensity, values); });
        put(confidenceValid, [&](const std::uint8_t* const values) { target.addValidity(target->confidence, values); });
    }

    /** The Range as the only one of a frame. Empty if a frame cannot hold it. */
    [[nodiscard]] GraphicsRangeHandle publish() const
    {
        GraphicsFrameBuilder builder;
        addTo(builder);
        const auto frame = builder.publish();
        return frame ? GraphicsRangeHandle(frame.value(), frame.value().ranges().front()) : GraphicsRangeHandle();
    }
};
