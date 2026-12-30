#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>

/** Capture information with a distinct value in every field, for the codec round trips. */
namespace GraphicsCaptureFixture
{
/** Every name is longer than a small string, so that reuse of its storage is visible. */
inline void fill(GraphicsCaptureInfo& capture, const std::uint64_t seed)
{
    capture.time = {9'000'000'000'000'000'000U + seed, 125'000'000U, GraphicsClock::Tai};
    capture.content = GraphicsContentKind::Reflectance;
    capture.region = GraphicsRegionOffset{4'000'000'000U, 17U};
    capture.pose = GraphicsPose{{0.5, -0.5, 0.5, -0.5}, {1.25, -2.5, 1e-9}};
    capture.poseReferenceId = "reference-system-of-the-whole-station";
    capture.camera.vendor = "A vendor with a rather long company name";
    capture.camera.model = "a-model-name-that-is-longer-than-a-small-string";
    capture.camera.serialNumber = "0123456789-0123456789-0123456789";
    capture.camera.calibration = GraphicsCameraCalibration{
        {1200.5, 1201.25}, {640.125, -3.5}, GraphicsDistortionModel::BrownConrady,
        {0.1, -0.2, 0.3, -0.4, 0.5, -0.6, 0.7, -0.8}, 65.5};
    capture.attributes.clear();
    capture.attributes.setReal(GraphicsAttributeName::ExposureTime, 1500.75, "us");
    capture.attributes.setInteger(GraphicsAttributeName::EncoderValue, -9'000'000'000'000'000'000);
    capture.attributes.setBoolean(GraphicsAttributeName::ReverseX, true);
    capture.attributes.setText("illumination-recipe-of-this-inspection-step", "dark field, \xC2\xB5m, left and right");
}

/** The same facts not reported, and reported as zero or none. No two of them are equal. */
inline std::array<GraphicsCaptureInfo, 4> unreportedAndZero()
{
    std::array<GraphicsCaptureInfo, 4> captures;
    for (auto& capture : captures)
        capture.camera.calibration = GraphicsCameraCalibration{{1200.0, 1200.0}, {}, {}, {}, {}};
    captures[1].region = GraphicsRegionOffset{};
    captures[2].camera.calibration->stereoBaseline = 0.0;
    captures[3].camera.calibration->distortionModel = GraphicsDistortionModel::NoDistortion;
    return captures;
}

inline bool same(const GraphicsAttributeList& a, const GraphicsAttributeList& b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t index = 0; index < a.size(); ++index)
        if (a[index].name != b[index].name || a[index].unit != b[index].unit || a[index].type != b[index].type
            || a[index].integer != b[index].integer || a[index].real != b[index].real || a[index].text != b[index].text)
            return false;
    return true;
}

inline bool same(const GraphicsCaptureInfo& a, const GraphicsCaptureInfo& b)
{
    const auto sameRegion = [&] {
        return a.region.has_value() == b.region.has_value()
            && (!a.region || (a.region->x == b.region->x && a.region->y == b.region->y));
    };
    const auto samePose = [&] {
        return a.pose.has_value() == b.pose.has_value()
            && (!a.pose || (a.pose->rotation == b.pose->rotation && a.pose->translation == b.pose->translation));
    };
    const auto sameCalibration = [&] {
        const auto& x = a.camera.calibration;
        const auto& y = b.camera.calibration;
        return x.has_value() == y.has_value()
            && (!x || (x->focalLength == y->focalLength && x->principalPoint == y->principalPoint
                       && x->distortionModel == y->distortionModel && x->distortion == y->distortion
                       && x->stereoBaseline == y->stereoBaseline));
    };
    return a.time.ticks == b.time.ticks && a.time.ticksPerSecond == b.time.ticksPerSecond
        && a.time.clock == b.time.clock && a.content == b.content && sameRegion() && samePose() && a.poseReferenceId == b.poseReferenceId
        && a.camera.vendor == b.camera.vendor && a.camera.model == b.camera.model
        && a.camera.serialNumber == b.camera.serialNumber && sameCalibration() && same(a.attributes, b.attributes);
}
} // namespace GraphicsCaptureFixture
