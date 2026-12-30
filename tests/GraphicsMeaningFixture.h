#pragma once

#include "data/RangeFrameChannel.h"

#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

/** Frames whose fields have the same name but not always numbers of the same meaning. */
namespace GraphicsMeaningFixture
{
/** A frame and the color range that it gets if the range of the first frame of each quantity is kept. */
struct Step
{
    const char* what;
    GraphicsRangeHandle range;
    double minimum;
    double maximum;
};

/** A plane of 3 by 2 cells whose `channel` runs from `first` to `last`. */
template <typename T>
GraphicsRangeHandle rangeWith(const RangeFrameChannel& channel, const T first, const T last,
                              const MeasurementFieldDescriptor& descriptor, const double scale = 1.0)
{
    const std::vector<float> z{0.0F, 1.0F, 2.0F, 0.0F, 1.0F, 2.0F};
    const std::vector<T> values{first, last, last, first, last, last};
    GraphicsFrameBuilder builder;
    auto range = builder.addRange("range", 3, 2);
    range->lengthUnit = GraphicsLengthUnit::Millimeter;
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.addZ(z.data());
    if (channel == RangeFrameChannel::Intensity)
    {
        range->intensityField = descriptor;
        range.addIntensity(values.data());
        range->intensity.scale = scale;
    }
    else
    {
        range.addScalarField(channel.name(), values.data(), descriptor);
        range->scalarFields.back().values.scale = scale;
    }
    const auto frame = builder.publish().value();
    return {frame, *frame.firstRange()};
}

/** The frames in the order in which they are shown. */
inline std::vector<Step> steps(const RangeFrameChannel& channel)
{
    const auto unit = [](const char* const label, const char* const symbol) {
        return MeasurementFieldDescriptor{"value", label, symbol, MeasurementValueDomain::Calibrated,
                                          MeasurementSampleKind::GridSample, 0};
    };
    const std::uint8_t u8 = 1U;
    const std::uint16_t u16 = 1U;
    const std::int8_t s8 = 1;
    const auto last = [](const auto one, const int value) { return static_cast<std::decay_t<decltype(one)>>(value); };
    return {
        {"mm", rangeWith(channel, 4.0F, 8.0F, unit("Value", "mm")), 4.0, 8.0},
        {"percent", rangeWith(channel, 10.0F, 90.0F, unit("Value", "%")), 10.0, 90.0},
        {"mm with another label", rangeWith(channel, 0.0F, 50.0F, unit("Label", "mm")), 4.0, 8.0},
        {"mm stored as integers", rangeWith(channel, u16, last(u16, 500), unit("Value", "mm"), 0.5), 4.0, 8.0},
        {"percent again", rangeWith(channel, 0.0F, 100.0F, unit("Value", "%")), 10.0, 90.0},
        {"8-bit codes", rangeWith(channel, u8, last(u8, 200), {}), 1.0, 200.0},
        {"16-bit codes", rangeWith(channel, u16, last(u16, 4000), {}), 1.0, 4000.0},
        {"signed codes", rangeWith(channel, s8, last(s8, 100), {}), 1.0, 100.0},
        {"scaled 8-bit codes", rangeWith(channel, u8, last(u8, 200), {}, 0.5), 0.5, 100.0},
        {"8-bit codes again", rangeWith(channel, u8, last(u8, 250), {}), 1.0, 200.0},
    };
}
} // namespace GraphicsMeaningFixture
