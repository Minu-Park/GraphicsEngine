#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

namespace graphics::detail
{
/**
 * Whether A, B and C are X, Y and Z in millimetres without a scale, an offset or a marker for invalid samples.
 *
 * PFNC only names the three samples. The SFNC attributes that a device reported with them say what they mean, so every
 * one of them has to be there.
 */
[[nodiscard]] inline bool identityCartesianCalibration(const GraphicsCaptureInfo& capture) noexcept
{
    const auto& attrs = capture.attributes;
    if (capture.content != GraphicsContentKind::Range) return false;
    const auto textIs = [&](std::string_view name, std::string_view value) {
        const auto* a = attrs.find(name);
        return a && a->type == GraphicsAttributeType::Text && a->unit.empty() && a->text == value;
    };
    const auto realIs = [&](std::string_view name, double value, std::string_view unit) {
        const auto* a = attrs.find(name);
        return a && a->type == GraphicsAttributeType::Real && a->real == value
            && (a->unit.empty() || a->unit == unit);
    };
    const auto flagOff = [&](std::string_view name) {
        const auto* a = attrs.find(name);
        return a && a->type == GraphicsAttributeType::Boolean && a->unit.empty() && a->integer == 0;
    };
    return textIs("Scan3dOutputMode","CalibratedABC_Grid")
        && textIs("Scan3dCoordinateSystem","Cartesian")
        && textIs("Scan3dDistanceUnit","Millimeter")
        && realIs("Scan3dCoordinateScale[CoordinateA]",1.0,"mm")
        && realIs("Scan3dCoordinateScale[CoordinateB]",1.0,"mm")
        && realIs("Scan3dCoordinateScale[CoordinateC]",1.0,"mm")
        && realIs("Scan3dCoordinateOffset[CoordinateA]",0.0,"mm")
        && realIs("Scan3dCoordinateOffset[CoordinateB]",0.0,"mm")
        && realIs("Scan3dCoordinateOffset[CoordinateC]",0.0,"mm")
        && flagOff("Scan3dInvalidDataFlag[CoordinateA]")
        && flagOff("Scan3dInvalidDataFlag[CoordinateB]")
        && flagOff("Scan3dInvalidDataFlag[CoordinateC]");
}

/** The Range that such a source holds, which refers to its samples. */
[[nodiscard]] inline std::optional<RangeFrame> describeCartesianAbc(const GraphicsSampleComponentResource& source)
{
    if (!identityCartesianCalibration(source.descriptor.capture)) return std::nullopt;
    // A Range has no coverage of its own yet, so a sample that may not have been measured must not become a position.
    if (const auto& report = source.descriptor.rasterCoverage)
        if (!std::holds_alternative<GraphicsCompleteRasterCoverage>(report->coverage)
            || (report->sourcePartIndex && source.payload.partBytes.size() != 1U))
            return std::nullopt;

    const auto layout = graphicsChannelLayout(source.payload.layout);
    constexpr std::uint64_t kMaximum = (std::numeric_limits<int>::max)();
    if (layout.width == 0U || layout.height == 0U || layout.width > kMaximum || layout.height > kMaximum)
        return std::nullopt;
    RangeFrame range;
    range.width = static_cast<int>(layout.width);
    range.height = static_cast<int>(layout.height);
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    for (const auto& [role, field] : {std::pair{GraphicsChannelRole::CoordinateA, &range.x},
                                      std::pair{GraphicsChannelRole::CoordinateB, &range.y},
                                      std::pair{GraphicsChannelRole::CoordinateC, &range.z}})
    {
        const auto channel = layout.find(role);
        if (!channel || !GraphicsChannelReader(source.payload, layout, *channel).isComplete()) return std::nullopt;
        field->samples = {source.descriptor.id, static_cast<std::uint32_t>(*channel)};
    }
    return range;
}
} // namespace graphics::detail
