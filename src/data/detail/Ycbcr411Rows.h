#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace graphics::detail {
namespace {

/** Complete PFNC generic full-scale 4:1:1 groups, projected to two existing
 * YCbCr422 code pairs. The repeated chroma is a per-pixel association with the
 * same original measurement, not a new measured source or a storage alias.
 */
class Ycbcr411Rows
{
public:
    [[nodiscard]] static std::optional<Ycbcr411Rows> describe(
        const GraphicsSampleComponent& source) noexcept
    {
        const auto& layout = source.layout;
        if (!source.isValid() || layout.parts.size() != 1U) return std::nullopt;
        const auto& part = layout.parts.front();
        const auto* format = graphics_frame_detail::sourceRasterFormat(layout, part);
        // PFNC 2.5 §§3.1.4, 8.2.1: the two exact generic orders. Limited
        // range 601/709 and legacy YUV are different standards.
        if (!format || format->authority != GraphicsFormatAuthority::Pfnc
            || (format->name != "YCbCr411_8" && format->name != "YCbCr411_8_CbYYCrYY")
            || part.kind != GraphicsSampleStorageKind::Raster || part.encoding
            || part.firstBitOffset != 0U || !part.extent || !part.extent->height
            || !part.raster || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded
            || !part.raster->rowStrideBits || *part.raster->rowStrideBits % 8U != 0U)
            return std::nullopt;
        const auto width = part.extent->width, height = *part.extent->height;
        if (layout.extent && (layout.extent->width != width || layout.extent->height != height))
            return std::nullopt;
        constexpr auto maxInt = std::uint64_t((std::numeric_limits<int>::max)());
        if (!width || !height || width > maxInt || height > maxInt || width % 4U != 0U)
            return std::nullopt;

        const auto rowBytes = (width / 4U) * 6U;
        const auto stride = *part.raster->rowStrideBits / 8U;
        const auto lastRow = part.rowStartBit(height - 1U);
        constexpr auto maxSize = (std::numeric_limits<std::size_t>::max)();
        if (!lastRow || stride < rowBytes || stride > maxSize
            || rowBytes > maxSize || *lastRow / 8U > maxSize)
            return std::nullopt;
        const auto& bytes = source.partBytes.front();
        // The existing checked source-span API describes the complete final
        // row. The same line stride bounds every preceding complete group.
        if (bytes.subspan(static_cast<std::size_t>(*lastRow / 8U),
                          static_cast<std::size_t>(rowBytes)).size() != rowBytes)
            return std::nullopt;
        Ycbcr411Rows result;
        result.width = static_cast<int>(width);
        result.height = static_cast<int>(height);
        result.cbFirst_ = format->name == "YCbCr411_8_CbYYCrYY";
        result.bytes_ = bytes;
        result.stride_ = static_cast<std::size_t>(stride);
        result.rowBytes_ = static_cast<std::size_t>(rowBytes);
        return result;
    }

    int width = 0, height = 0;
    static constexpr auto pixelFormat = GraphicsImagePixelFormat::YCbCr422_8;
    static constexpr auto packing = GraphicsImagePacking::Packed;
    [[nodiscard]] constexpr int pixelBytes() const noexcept { return 2; }

    void write(int y, std::uint8_t* output) const
    {
        const auto row = bytes_.subspan(static_cast<std::size_t>(y) * stride_, rowBytes_);
        // Only the complete described groups are consumed; declared row
        // padding is not a measurement. Read through the existing checked
        // span value accessor, then expand already interpreted codes.
        for (std::size_t i = 0; i < rowBytes_; i += 6U)
        {
            const std::array<std::uint8_t,6> group{
                row.at(i), row.at(i+1U), row.at(i+2U),
                row.at(i+3U), row.at(i+4U), row.at(i+5U)};
            const auto codes = expand(group, cbFirst_);
            std::copy(codes.begin(), codes.end(), output);
            output += codes.size();
        }
    }

private:
    [[nodiscard]] static constexpr std::array<std::uint8_t,8> expand(
        const std::array<std::uint8_t,6>& group, bool cbFirst) noexcept
    {
        // Generic 411: Y0,Y1,Cb,Y2,Y3,Cr; explicit CbYYCrYY:
        // Cb,Y0,Y1,Cr,Y2,Y3. The output is the existing generic
        // Y0,Cb,Y1,Cr code layout, with the same chroma for the two pairs.
        const auto y0 = group[cbFirst ? 1U : 0U];
        const auto y1 = group[cbFirst ? 2U : 1U];
        const auto y2 = group[cbFirst ? 4U : 3U];
        const auto y3 = group[cbFirst ? 5U : 4U];
        const auto cb = group[cbFirst ? 0U : 2U];
        const auto cr = group[cbFirst ? 3U : 5U];
        return {y0,cb,y1,cr,y2,cb,y3,cr};
    }

    bool cbFirst_ = false;
    GraphicsSpan<std::uint8_t> bytes_;
    std::size_t stride_ = 0U, rowBytes_ = 0U;
};

} // namespace
} // namespace graphics::detail
