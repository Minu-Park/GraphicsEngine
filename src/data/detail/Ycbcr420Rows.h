#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace graphics::detail {
namespace {

/** PFNC 2.5 §§7.2, 9.1: one full-resolution Y raster and one half-width,
 * half-height raster of Cb/Cr pairs. Exact component identity defines the
 * ordered planes when no individual plane identities are reported. This
 * derived 4:2:2 view replicates co-sited chroma into the second row of each
 * logical 2x2 group, retaining the exact codes for the existing presenter.
 */
class Ycbcr420Rows
{
public:
    [[nodiscard]] static std::optional<Ycbcr420Rows> describe(const GraphicsSampleComponent& source) noexcept
    {
        const auto& layout = source.layout;
        const auto component = graphics_frame_detail::resolveSourceLayout(layout.format, layout.standardLayoutFormat);
        if (component.conflict || !component.format || component.format->authority != GraphicsFormatAuthority::Pfnc
            || component.format->name != "YCbCr420_8_YY_CbCr_Semiplanar"
            || !source.isValid() || layout.parts.size() != 2U || !layout.extent || !layout.extent->height)
            return std::nullopt;
        const auto width = layout.extent->width, height = *layout.extent->height;
        constexpr auto maxInt = std::uint64_t((std::numeric_limits<int>::max)());
        if (width == 0U || height == 0U || width % 2U || height % 2U || width > maxInt || height > maxInt)
            return std::nullopt;

        Ycbcr420Rows result;
        result.width = static_cast<int>(width);
        result.height = static_cast<int>(height);
        // One Y code per full-resolution column; two chroma codes per
        // half-resolution column. Both logical rows have width byte codes.
        for (std::size_t p = 0; p < result.planes_.size(); ++p)
        {
            const auto& part = layout.parts[p];
            const auto& bytes = source.partBytes[p];
            const auto planeWidth = p == 0U ? width : width / 2U;
            const auto planeHeight = p == 0U ? height : height / 2U;
            // This precise declaration uses the enclosing PFNC identity for
            // both planes. An independently identified part is not this
            // qualified layout, rather than guessing its reported meaning.
            if (part.format || part.standardLayoutFormat || part.kind != GraphicsSampleStorageKind::Raster
                || part.encoding || part.firstBitOffset != 0U || !part.extent
                || part.extent->width != planeWidth || part.extent->height != planeHeight
                || !part.raster || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded
                || !part.raster->rowStrideBits || *part.raster->rowStrideBits % 8U != 0U)
                return std::nullopt;
            const auto stride = *part.raster->rowStrideBits / 8U;
            const auto lastRow = part.rowStartBit(planeHeight - 1U);
            if (stride < width || stride > (std::numeric_limits<std::size_t>::max)()
                || !lastRow || *lastRow / 8U > (std::numeric_limits<std::size_t>::max)()
                || bytes.subspan(static_cast<std::size_t>(*lastRow / 8U),
                                 static_cast<std::size_t>(width)).size() != width)
                return std::nullopt;
            result.planes_[p] = &bytes;
            result.strides_[p] = static_cast<std::size_t>(stride);
        }
        return result;
    }

    int width = 0, height = 0;
    GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::YCbCr422_8;
    GraphicsImagePacking packing = GraphicsImagePacking::Packed;
    [[nodiscard]] int pixelBytes() const noexcept { return 2; }

    void write(int y, std::uint8_t* out) const
    {
        const auto row = static_cast<std::size_t>(y);
        const auto count = static_cast<std::size_t>(width);
        const auto luma = planes_[0]->subspan(row * strides_[0], count);
        const auto chroma = planes_[1]->subspan((row / 2U) * strides_[1], count);
        for (std::size_t x = 0; x < count; x += 2U)
        {
            *out++ = luma.at(x);
            *out++ = chroma.at(x);
            *out++ = luma.at(x + 1U);
            *out++ = chroma.at(x + 1U);
        }
    }

private:
    std::array<const GraphicsSpan<std::uint8_t>*, 2> planes_{};
    std::array<std::size_t, 2> strides_{};
};

} // namespace
} // namespace graphics::detail
