#pragma once

/**
 * @file GraphicsCaptureFields.h
 * @brief The one list of stored capture fields, shared by the GFD and FrameWire codecs.
 *
 * A codec supplies a Fields type whose members return false to stop:
 *  - value(field) for an integer, a double, an enumerator, a string or an array of doubles;
 *  - optional(field, visit) for a std::optional whose content @p visit lists;
 *  - list(attributes, visit) for a GraphicsAttributeList whose elements @p visit lists.
 * Writers pass const objects. The order is the stored order and cannot change after 1.0.0.
 */

#include <GraphicsEngine/GraphicsFrame.h>

namespace GraphicsCaptureFields
{
template <typename Fields, typename Attributes>
[[nodiscard]] bool visitAttributes(Fields& io, Attributes& attributes)
{
    // All members are stored whatever the type is, so a reader keeps a type it does not know.
    return io.list(attributes, [&io](auto& attribute) {
        return io.value(attribute.name) && io.value(attribute.unit) && io.value(attribute.type)
            && io.value(attribute.integer) && io.value(attribute.real) && io.value(attribute.text);
    });
}

template <typename Fields, typename Capture>
[[nodiscard]] bool visitCapture(Fields& io, Capture& capture)
{
    return io.value(capture.time.ticks) && io.value(capture.time.ticksPerSecond) && io.value(capture.time.clock)
        && io.value(capture.content)
        && io.value(capture.region.x) && io.value(capture.region.y)
        && io.optional(capture.pose, [&io](auto& pose) {
               return io.value(pose.rotation) && io.value(pose.translation);
           })
        && io.value(capture.poseReferenceId)
        && io.value(capture.camera.vendor) && io.value(capture.camera.model)
        && io.value(capture.camera.serialNumber)
        && io.optional(capture.camera.calibration, [&io](auto& calibration) {
               return io.value(calibration.focalLength) && io.value(calibration.principalPoint)
                   && io.value(calibration.distortionModel) && io.value(calibration.distortion)
                   && io.value(calibration.stereoBaseline);
           })
        && visitAttributes(io, capture.attributes);
}
} // namespace GraphicsCaptureFields
