#pragma once

#include <GraphicsEngine/GraphicsFrame.h>
#include <GraphicsEngine/frame/GraphicsSourceView.h>

#include <array>
#include <cstring>
#include <limits>
#include <optional>

namespace graphics::detail {
namespace {

bool identityCartesianCalibration(const GraphicsCaptureInfo& capture) noexcept
{
    // PFNC defines the A/B/C sample ordering, not the coordinate system,
    // unit, per-axis transform or invalid-data policy. SFNC coordinates
    // refer to the selected coordinate/extraction. This source-local
    // convention requires explicit facts for the calibrated identity subset.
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

class CartesianAbcRows
{
public:
    [[nodiscard]] static std::optional<CartesianAbcRows> describe(
        const GraphicsSampleComponentResource& original) noexcept
    {
        const auto& source = original.payload;
        const auto& layout = source.layout;
        const auto parent = graphics_frame_detail::resolveSourceLayout(layout.format, layout.standardLayoutFormat);
        if (parent.conflict || !parent.format || parent.format->authority != GraphicsFormatAuthority::Pfnc
            || !identityCartesianCalibration(original.descriptor.capture)
            || sizeof(float) != 4U || !std::numeric_limits<float>::is_iec559)
            return std::nullopt;
        const bool planar = parent.format->name == "Coord3D_ABC32f_Planar";
        if (!planar && parent.format->name != "Coord3D_ABC32f") return std::nullopt;
        const std::size_t planeCount = planar ? 3U : 1U;
        if (!source.isValid() || layout.parts.size() != planeCount
            || !layout.extent || !layout.extent->height)
            return std::nullopt;
        // Range consumers do not yet interpret partial coverage reports.
        // Never turn Unknown/Unavailable, or a report scoped to just one of
        // three planes, into a measured coordinate in a derived view.
        const auto& report = original.descriptor.rasterCoverage;
        if (report && (!std::holds_alternative<GraphicsCompleteRasterCoverage>(report->coverage)
            || (report->sourcePartIndex && (planar || *report->sourcePartIndex != 0U))))
            return std::nullopt;
        constexpr auto maxInt = std::uint64_t((std::numeric_limits<int>::max)());
        const auto width = layout.extent->width, height = *layout.extent->height;
        if (width == 0U || height == 0U || width > maxInt || height > maxInt)
            return std::nullopt;
        const std::uint16_t one = 1U;
        const auto byteOrder = *reinterpret_cast<const std::uint8_t*>(&one) == 1U
            ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
        constexpr std::array<std::string_view,3> axisFormats{
            "Coord3D_A32f","Coord3D_B32f","Coord3D_C32f"};
        const auto rowBytes = width * (planar ? 4U : 12U);
        CartesianAbcRows result;
        result.width = static_cast<int>(width);
        result.height = static_cast<int>(height);
        result.planar_ = planar;
        for (std::size_t p = 0; p < planeCount; ++p)
        {
            const auto& part = layout.parts[p];
            const auto& bytes = source.partBytes[p];
            if (planar)
            {
                const auto axis = graphics_frame_detail::resolveSourceLayout(part.format, part.standardLayoutFormat);
                if (axis.conflict || !axis.format || axis.format->authority != GraphicsFormatAuthority::Pfnc
                    || axis.format->name != axisFormats[p]) return std::nullopt;
            }
            else if (graphics_frame_detail::sourceRasterFormat(layout,part) != parent.format)
                return std::nullopt;
            if (part.kind != GraphicsSampleStorageKind::Raster || part.encoding || part.firstBitOffset != 0U
                || part.byteOrder != byteOrder || !part.extent
                || part.extent->width != width || part.extent->height != height
                || !part.raster || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded
                || !part.raster->rowStrideBits || *part.raster->rowStrideBits % 8U != 0U)
                return std::nullopt;
            const auto stride = *part.raster->rowStrideBits / 8U;
            const auto last = part.rowStartBit(height - 1U);
            if (stride < rowBytes || stride > (std::numeric_limits<std::size_t>::max)()
                || !last || *last / 8U > (std::numeric_limits<std::size_t>::max)()
                || rowBytes > (std::numeric_limits<std::size_t>::max)()
                || bytes.subspan(static_cast<std::size_t>(*last / 8U),static_cast<std::size_t>(rowBytes)).size() != rowBytes)
                return std::nullopt;
            result.planes_[p] = &bytes;
            result.strides_[p] = static_cast<std::size_t>(stride);
        }
        result.rowBytes_ = static_cast<std::size_t>(rowBytes);
        return result;
    }

    int width = 0, height = 0;

    void write(int y, float* x, float* yy, float* z) const
    {
        const auto row = static_cast<std::size_t>(y);
        const std::array<float*,3> outputs{x,yy,z};
        if (planar_)
        {
            for (std::size_t a = 0; a < outputs.size(); ++a)
            {
                const auto bytes = planes_[a]->subspan(row * strides_[a],rowBytes_);
                for (int col = 0; col < width; ++col)
                    outputs[a][col] = nativeFloat(bytes,static_cast<std::size_t>(col) * 4U);
            }
        }
        else
        {
            const auto bytes = planes_[0]->subspan(row * strides_[0],rowBytes_);
            for (int col = 0; col < width; ++col)
                for (std::size_t a = 0; a < outputs.size(); ++a)
                    outputs[a][col] = nativeFloat(bytes,(static_cast<std::size_t>(col) * 3U + a) * 4U);
        }
    }

private:
    static float nativeFloat(const GraphicsSpan<std::uint8_t>& row, std::size_t offset)
    {
        const std::array<std::uint8_t,4> bytes{
            row.at(offset),row.at(offset + 1U),row.at(offset + 2U),row.at(offset + 3U)};
        float value;
        std::memcpy(&value,bytes.data(),sizeof(value));
        return value;
    }
    std::array<const GraphicsSpan<std::uint8_t>*,3> planes_{};
    std::array<std::size_t,3> strides_{};
    std::size_t rowBytes_ = 0;
    bool planar_ = false;
};

} // namespace
} // namespace graphics::detail
