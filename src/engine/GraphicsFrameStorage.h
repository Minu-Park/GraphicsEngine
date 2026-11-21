#pragma once
#include "engine/GraphicsFrame.h"
#include <limits>

namespace GraphicsFrameStorage {
namespace detail {
/** @brief Sums declared storage sizes with overflow rejection. */
struct Counter {
    std::size_t bytes = sizeof(GraphicsFrame);
    bool valid = true;
    void add(std::size_t count, std::size_t elementSize = 1) noexcept {
        if (!valid) return;
        const auto maximum = (std::numeric_limits<std::size_t>::max)();
        if (count > (maximum - bytes) / elementSize) { valid = false; return; }
        bytes += count * elementSize;
    }
    void string(const std::string& value) noexcept { add(value.capacity()); add(1); }
    template<class Container> void vector(const Container& value) noexcept {
        add(value.capacity(), sizeof(typename Container::value_type));
    }
    void field(const MeasurementFieldDescriptor& value) noexcept {
        string(value.id); string(value.displayName); string(value.unitSymbol);
    }
    void payload(const GraphicsImage& value) noexcept { add(value.size); }
    void payload(const RangeFrame& value) noexcept {
        vector(value.zValues); vector(value.xValues); vector(value.yValues);
        vector(value.validMask); vector(value.intensityValidMask); vector(value.confidenceValidMask);
        vector(value.intensity); vector(value.confidence); vector(value.rangeRaw);
        vector(value.intensityRaw); vector(value.confidenceRaw); vector(value.rgb);
        field(value.rangeField); field(value.intensityField); field(value.confidenceField);
        string(value.sensorType); string(value.frameId);
    }
    void fields(const std::vector<ScalarField>& values) noexcept {
        vector(values);
        for (const auto& value : values) { string(value.name); vector(value.values); field(value.descriptor); }
    }
    void payload(const PointCloudData& value) noexcept {
        vector(value.xyz); vector(value.rgb); fields(value.scalarFields);
    }
    void payload(const SurfaceMeshData& value) noexcept {
        vector(value.xyz); vector(value.triangles); vector(value.scalars); vector(value.rgb); fields(value.scalarFields);
    }
    template<class T> void resources(const std::vector<GraphicsResource<T>>& values) noexcept {
        vector(values);
        for (const auto& value : values) {
            string(value.descriptor.id); string(value.descriptor.displayName);
            string(value.descriptor.groupId); string(value.descriptor.registeredResourceId);
            string(value.descriptor.sourceGridResourceId);
            payload(value.payload);
        }
    }
};
}

/** @brief Estimates declared retained storage for explicit consumer admission, rejecting overflow.
 * Includes vector capacities, string capacities and readable image bytes; shared data is counted per call.
 * This is conservative for inline strings and shared roots, but not a resident-memory bound:
 * allocator/control-block overhead and allocations beyond an image owner's readable size are unknown.
 * No pixel/geometry contents are read and no buffers are copied. Call only when explicit accounting is needed.
 */
[[nodiscard]] inline std::optional<std::size_t> declaredRetainedBytes(const GraphicsFrame& frame) noexcept {
    detail::Counter counter;
    counter.string(frame.metadata.sourceName); counter.string(frame.metadata.cohortId); counter.string(frame.metadata.frameId);
    counter.resources(frame.images); counter.resources(frame.ranges);
    counter.resources(frame.pointClouds); counter.resources(frame.surfaces);
    return counter.valid ? std::optional<std::size_t>(counter.bytes) : std::nullopt;
}
}
