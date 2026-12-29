#pragma once

#include <GraphicsEngine/GraphicsFrame.h>
#include <GraphicsEngine/frame/GraphicsSourceView.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>

namespace graphics::detail {
namespace {

/** PFNC 2.5 section 6.3.1 Figure 6-7: three successive 10-bit LSB
 * components in each 32-bit pixel, followed by two alignment bits.
 * The separate RGB10 LowBits view retains every measured RGB code;
 * it is not a storage alias of RGB10p32 or a fourth measurement.
 */
class Rgb10p32Rows
{
public:
    [[nodiscard]] static std::optional<Rgb10p32Rows> describe(
        const GraphicsSampleComponent& source) noexcept
    {
        const auto& layout = source.layout;
        if (!source.isValid() || layout.parts.size() != 1U) return std::nullopt;
        const auto& part = layout.parts.front();
        const auto* format = graphics_frame_detail::sourceRasterFormat(layout, part);
        if (!format || format->authority != GraphicsFormatAuthority::Pfnc
            || format->name != "RGB10p32"
            || part.kind != GraphicsSampleStorageKind::Raster || part.encoding
            || part.firstBitOffset != 0U || !part.extent || !part.extent->height
            || part.byteOrder != GraphicsSampleByteOrder::LittleEndian
            || part.bitOrder != GraphicsSampleBitOrder::LeastSignificantFirst
            || !part.raster || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded
            || !part.raster->rowStrideBits || *part.raster->rowStrideBits % 8U != 0U)
            return std::nullopt;
        const auto width = part.extent->width, height = *part.extent->height;
        if (layout.extent && (layout.extent->width != width || layout.extent->height != height))
            return std::nullopt;
        constexpr auto maxInt = std::uint64_t((std::numeric_limits<int>::max)());
        if (!width || !height || width > maxInt || height > maxInt)
            return std::nullopt;
        const auto rowBytes = width * 4U;
        const auto stride = *part.raster->rowStrideBits / 8U;
        const auto last = part.rowStartBit(height - 1U);
        constexpr auto maxSize = (std::numeric_limits<std::size_t>::max)();
        if (!last || stride < rowBytes || stride > maxSize || rowBytes > maxSize || *last / 8U > maxSize)
            return std::nullopt;
        const auto& bytes = source.partBytes.front();
        if (bytes.subspan(static_cast<std::size_t>(*last / 8U),
                          static_cast<std::size_t>(rowBytes)).size() != rowBytes)
            return std::nullopt;
        Rgb10p32Rows rows;
        rows.width = static_cast<int>(width);
        rows.height = static_cast<int>(height);
        rows.bytes_ = bytes;
        rows.stride_ = static_cast<std::size_t>(stride);
        rows.rowBytes_ = static_cast<std::size_t>(rowBytes);
        return rows;
    }

    int width = 0, height = 0;
    static constexpr auto pixelFormat = GraphicsImagePixelFormat::RGB10;
    static constexpr auto packing = GraphicsImagePacking::LowBits;
    [[nodiscard]] constexpr int pixelBytes() const noexcept { return 6; }

    void write(int y, std::uint8_t* output) const
    {
        const auto row = bytes_.subspan(static_cast<std::size_t>(y) * stride_, rowBytes_);
        for (std::size_t i = 0; i < rowBytes_; i += 4U)
        {
            // PFNC defines the lowest address byte first. Assemble values
            // from the existing bounded span accessor, independent of host
            // word alignment. Alignment bits are not a fourth component.
            const auto packed = std::uint32_t(row.at(i))
                | (std::uint32_t(row.at(i + 1U)) << 8U)
                | (std::uint32_t(row.at(i + 2U)) << 16U)
                | (std::uint32_t(row.at(i + 3U)) << 24U);
            const auto r = packed & 0x3FFU;
            const auto g = (packed >> 10U) & 0x3FFU;
            const auto b = (packed >> 20U) & 0x3FFU;
            const std::array<std::uint8_t,6> codes{
                std::uint8_t(r),std::uint8_t(r >> 8U),
                std::uint8_t(g),std::uint8_t(g >> 8U),
                std::uint8_t(b),std::uint8_t(b >> 8U)};
            std::copy(codes.begin(),codes.end(),output);
            output += codes.size();
        }
    }

private:
    GraphicsSpan<std::uint8_t> bytes_;
    std::size_t stride_ = 0U, rowBytes_ = 0U;
};

} // namespace
} // namespace graphics::detail
