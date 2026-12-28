#pragma once

#include "data/detail/ColorDecodeRows.h"

#include <GraphicsEngine/GraphicsFrame.h>
#include <GraphicsEngine/frame/GraphicsSourceView.h>

#include <algorithm>
#include <array>
#include <limits>
#include <optional>

namespace graphics::detail {
namespace {

/** Exact 8-bit PFNC color identities supported as derived RGB, not a
 * storage alias and not an original Y/Cb/Cr readout.
 * PFNC 2.5 §§3.1.2–4 and 8.2.1–3 distinguish per-pixel 444, co-sited
 * 422/411 groups and generic full-range versus BT.601/709. The generic
 * color transform reuses the existing CPU conversion. The limited-range
 * transforms use Equations 5/9 with exact fixed-point five-decimal
 * coefficients, nearest-code rounding and saturation.
 */
class YcbcrRgbRows
{
    enum class Matrix { Generic, Bt601, Bt709 };
    struct Format
    {
        std::string_view name;
        Matrix matrix;
        std::size_t columns, bytes;
        bool cbFirst;
    };
    static constexpr std::array<Format,10> formats_{{
        {"YCbCr601_422_8",Matrix::Bt601,2,4,false},
        {"YCbCr601_422_8_CbYCrY",Matrix::Bt601,2,4,true},
        {"YCbCr709_422_8",Matrix::Bt709,2,4,false},
        {"YCbCr709_422_8_CbYCrY",Matrix::Bt709,2,4,true},
        {"YCbCr8",Matrix::Generic,1,3,false},
        {"YCbCr8_CbYCr",Matrix::Generic,1,3,true},
        {"YCbCr601_8_CbYCr",Matrix::Bt601,1,3,true},
        {"YCbCr709_8_CbYCr",Matrix::Bt709,1,3,true},
        {"YCbCr601_411_8_CbYYCrYY",Matrix::Bt601,4,6,true},
        {"YCbCr709_411_8_CbYYCrYY",Matrix::Bt709,4,6,true}}};
public:
    [[nodiscard]] static std::optional<YcbcrRgbRows> describe(
        const GraphicsSampleComponent& source) noexcept
    {
        const auto& layout = source.layout;
        if (!source.isValid() || layout.parts.size() != 1U) return std::nullopt;
        const auto& part = layout.parts.front();
        const auto* format = graphics_frame_detail::sourceRasterFormat(layout,part);
        if (!format || format->authority != GraphicsFormatAuthority::Pfnc)
            return std::nullopt;
        const auto spec = std::find_if(formats_.begin(),formats_.end(),
            [&](const Format& value) { return value.name == format->name; });
        if (spec == formats_.end() || part.kind != GraphicsSampleStorageKind::Raster
            || part.encoding || part.firstBitOffset != 0U || !part.extent
            || !part.extent->height || !part.raster
            || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded
            || !part.raster->rowStrideBits || *part.raster->rowStrideBits % 8U != 0U)
            return std::nullopt;
        const auto width = part.extent->width, height = *part.extent->height;
        if (layout.extent && (layout.extent->width != width || layout.extent->height != height))
            return std::nullopt;
        constexpr auto maxInt = std::uint64_t((std::numeric_limits<int>::max)());
        if (!width || !height || width > maxInt || height > maxInt || width % spec->columns)
            return std::nullopt;
        const auto rowBytes = (width / spec->columns) * spec->bytes;
        const auto stride = *part.raster->rowStrideBits / 8U;
        const auto last = part.rowStartBit(height - 1U);
        constexpr auto maxSize = (std::numeric_limits<std::size_t>::max)();
        if (!last || stride < rowBytes || stride > maxSize || rowBytes > maxSize || *last / 8U > maxSize)
            return std::nullopt;
        const auto& bytes = source.partBytes.front();
        if (bytes.subspan(static_cast<std::size_t>(*last / 8U),static_cast<std::size_t>(rowBytes)).size() != rowBytes)
            return std::nullopt;
        YcbcrRgbRows result;
        result.width = static_cast<int>(width);
        result.height = static_cast<int>(height);
        result.spec_ = *spec;
        result.bytes_ = bytes;
        result.stride_ = static_cast<std::size_t>(stride);
        result.rowBytes_ = static_cast<std::size_t>(rowBytes);
        return result;
    }

    int width = 0, height = 0;
    static constexpr auto pixelFormat = GraphicsImagePixelFormat::RGB24;
    static constexpr auto packing = GraphicsImagePacking::Packed;
    [[nodiscard]] constexpr int pixelBytes() const noexcept { return 3; }

    void write(int y, std::uint8_t* output) const
    {
        const auto row = bytes_.subspan(static_cast<std::size_t>(y) * stride_,rowBytes_);
        const auto writePixel = [&](std::uint8_t luma, std::uint8_t cb, std::uint8_t cr) {
            const auto color = spec_.matrix == Matrix::Generic
                ? ycbcrToRgb(luma,cb,cr) : rgb(luma,cb,cr,spec_.matrix == Matrix::Bt709);
            std::copy(color.begin(),color.end(),output);
            output += color.size();
        };
        for (std::size_t i = 0; i < rowBytes_; i += spec_.bytes)
        {
            if (spec_.columns == 1U)
            {
                // Independent chroma for each Y/Cb/Cr or Cb/Y/Cr pixel.
                writePixel(row.at(i + (spec_.cbFirst ? 1U : 0U)),
                           row.at(i + (spec_.cbFirst ? 0U : 1U)),row.at(i + 2U));
            }
            else if (spec_.columns == 2U)
            {
                // PFNC §3.1.3 default Y0/Cb/Y1/Cr or Cb/Y0/Cr/Y1.
                const auto cb = row.at(i + (spec_.cbFirst ? 0U : 1U));
                const auto cr = row.at(i + (spec_.cbFirst ? 2U : 3U));
                writePixel(row.at(i + (spec_.cbFirst ? 1U : 0U)),cb,cr);
                writePixel(row.at(i + (spec_.cbFirst ? 3U : 2U)),cb,cr);
            }
            else
            {
                // PFNC CbYYCrYY: one associated chroma pair for four
                // luma codes. There are no independent per-column chromas.
                const auto cb = row.at(i), cr = row.at(i + 3U);
                for (auto offset : {1U,2U,4U,5U})
                    writePixel(row.at(i + offset),cb,cr);
            }
        }
    }

private:
    [[nodiscard]] static constexpr std::array<std::uint8_t,3> rgb(int y, int cb, int cr, bool bt709) noexcept
    {
        const auto out = [](int value) {
            constexpr int denominator = 100000;
            return static_cast<std::uint8_t>((std::clamp(value,0,255 * denominator) + denominator/2) / denominator);
        };
        const int luma = 116438 * (y - 16);
        const int blue = cb - 128, red = cr - 128;
        return bt709
            ? std::array<std::uint8_t,3>{out(luma + 179274*red),out(luma - 21325*blue - 53291*red),out(luma + 211240*blue)}
            : std::array<std::uint8_t,3>{out(luma + 159603*red),out(luma - 39176*blue - 81297*red),out(luma + 201723*blue)};
    }

    Format spec_ = formats_.front();
    GraphicsSpan<std::uint8_t> bytes_;
    std::size_t stride_ = 0U, rowBytes_ = 0U;
};

} // namespace
} // namespace graphics::detail
