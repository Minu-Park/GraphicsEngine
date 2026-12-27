#pragma once

#include "data/detail/GraphicsImageCodeReaders.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace graphics::detail {
namespace {

struct ColorRaster
{
    int x, y, width, height;
    int outputWidth, outputHeight;
    std::uint8_t mask;

    [[nodiscard]] int sourceX(int column) const noexcept
    {
        return x + static_cast<int>(std::int64_t{column} * width / outputWidth);
    }

    [[nodiscard]] int sourceY(int row) const noexcept
    {
        return y + static_cast<int>(std::int64_t{row} * height / outputHeight);
    }
};

/** Original RGB codes in three explicitly identified, byte-strided PFNC
 * RGB planar rasters. Row padding is never a color sample. PFNC identifies
 * the LSB-unpacked word format, but the transport specifies byte order.
 */
class RgbPlanarRows
{
public:
    [[nodiscard]] static std::optional<RgbPlanarRows> describe(
        const GraphicsSampleComponent& source) noexcept
    {
        using graphics_frame_detail::resolveSourceLayout;
        const auto& layout = source.layout;
        const auto component = resolveSourceLayout(layout.format, layout.standardLayoutFormat);
        if (component.conflict || !component.format
            || component.format->authority != GraphicsFormatAuthority::Pfnc
            || !source.isValid() || layout.parts.size() != 3U || !layout.extent || !layout.extent->height)
            return std::nullopt;
        struct Interpretation
        {
            std::string_view name;
            std::array<std::string_view, 3> roles;
            int componentBytes;
            GraphicsImagePixelFormat pixelFormat;
            GraphicsImagePacking packing;
        };
        using F = GraphicsImagePixelFormat;
        using P = GraphicsImagePacking;
        // PFNC 2.5 §§6.1.1, 7.1: exact standard names, not inferred
        // component widths. Only the native readers' little-endian words
        // are projected here, with original low-bit codes intact.
        constexpr std::array<Interpretation, 4> views{{
            {"RGB8_Planar",  {"R8", "G8", "B8"},     1, F::RGB24, P::Packed},
            {"RGB10_Planar", {"R10", "G10", "B10"},  2, F::RGB10, P::LowBits},
            {"RGB12_Planar", {"R12", "G12", "B12"},  2, F::RGB12, P::LowBits},
            {"RGB16_Planar", {"R16", "G16", "B16"},  2, F::RGB48, P::Packed},
        }};
        const auto view = std::find_if(views.begin(), views.end(), [&](const auto& item) {
            return item.name == component.format->name;
        });
        if (view == views.end()) return std::nullopt;

        const auto width = layout.extent->width, height = *layout.extent->height;
        constexpr auto maxInt = std::uint64_t((std::numeric_limits<int>::max)());
        if (width == 0U || height == 0U || width > maxInt || height > maxInt)
            return std::nullopt;

        RgbPlanarRows result;
        result.width = static_cast<int>(width);
        result.height = static_cast<int>(height);
        result.componentBytes_ = view->componentBytes;
        result.pixelFormat = view->pixelFormat;
        result.packing = view->packing;
        const auto rowBytes = width * std::uint64_t(view->componentBytes);
        for (std::size_t p = 0U; p < view->roles.size(); ++p)
        {
            const auto& part = layout.parts[p];
            const auto& bytes = source.partBytes[p];
            const auto plane = resolveSourceLayout(part.format, part.standardLayoutFormat);
            // Recognize only explicit, in-order original channel identities;
            // PFNC names the streams, not how an interface has packaged them.
            if (plane.conflict || !plane.format || plane.format->authority != GraphicsFormatAuthority::Pfnc
                || plane.format->name != view->roles[p] || part.kind != GraphicsSampleStorageKind::Raster
                || part.encoding || part.firstBitOffset != 0U || !part.extent
                || part.extent->width != width || part.extent->height != height
                || !part.raster || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded
                || !part.raster->rowStrideBits || *part.raster->rowStrideBits % 8U != 0U
                || (view->componentBytes == 2 && part.byteOrder != GraphicsSampleByteOrder::LittleEndian))
                return std::nullopt;
            const auto stride = *part.raster->rowStrideBits / 8U;
            const auto lastRow = part.rowStartBit(height - 1U);
            if (stride < rowBytes || stride > (std::numeric_limits<std::size_t>::max)()
                || !lastRow || *lastRow / 8U > bytes.size()
                || rowBytes > bytes.size() - *lastRow / 8U)
                return std::nullopt;
            result.planes_[p] = bytes.data();
            result.strides_[p] = static_cast<std::size_t>(stride);
        }
        return result;
    }

    int width = 0, height = 0;
    GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::Unknown;
    GraphicsImagePacking packing = GraphicsImagePacking::Packed;
    [[nodiscard]] int pixelBytes() const noexcept { return 3 * componentBytes_; }

    void write(int y, std::uint8_t* out) const noexcept
    {
        const auto row = static_cast<std::size_t>(y);
        const auto* r = planes_[0] + row * strides_[0];
        const auto* g = planes_[1] + row * strides_[1];
        const auto* b = planes_[2] + row * strides_[2];
        if (componentBytes_ == 1)
        {
            for (int x = 0; x < width; ++x)
            {
                *out++ = r[x];
                *out++ = g[x];
                *out++ = b[x];
            }
        }
        else
        {
            // Copy each complete little-endian word in channel order. No
            // alignment assumption, byte swap, scaling or source mutation.
            for (int x = 0; x < width; ++x)
            {
                const auto i = static_cast<std::size_t>(x) * 2U;
                *out++ = r[i]; *out++ = r[i + 1U];
                *out++ = g[i]; *out++ = g[i + 1U];
                *out++ = b[i]; *out++ = b[i + 1U];
            }
        }
    }

private:
    int componentBytes_ = 1;
    std::array<const std::uint8_t*, 3> planes_{};
    std::array<std::size_t, 3> strides_{};
};

/** Three measured BGR8 codes followed by one non-sample alignment byte.
 * PFNC's aligned storage cannot alias BGR24 or BGRA32. Preserve the
 * complete original part and write only the actual B/G/R codes.
 */
class BgrAlignedRows
{
public:
    [[nodiscard]] static std::optional<BgrAlignedRows> describe(const GraphicsSampleComponent& source) noexcept
    {
        const auto& layout = source.layout;
        if (!source.isValid() || layout.parts.size() != 1U) return std::nullopt;
        const auto& part = layout.parts.front();
        const auto* format = graphics_frame_detail::sourceRasterFormat(layout, part);
        // PFNC 2.5 §6.5: the a32 suffix aligns three byte-sized components
        // with one trailing byte, independently of inter-row padding.
        if (!format || format->authority != GraphicsFormatAuthority::Pfnc || format->name != "BGR8a32"
            || part.kind != GraphicsSampleStorageKind::Raster || part.encoding
            || part.firstBitOffset != 0U || !part.extent || !part.extent->height
            || !part.raster || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded
            || !part.raster->rowStrideBits || *part.raster->rowStrideBits % 8U != 0U)
            return std::nullopt;
        const auto width = part.extent->width, height = *part.extent->height;
        if (layout.extent && (layout.extent->width != width || layout.extent->height != height))
            return std::nullopt;
        constexpr auto maxInt = std::uint64_t((std::numeric_limits<int>::max)());
        if (!width || !height || width > maxInt || height > maxInt) return std::nullopt;
        const auto stride = *part.raster->rowStrideBits / 8U;
        const auto rowBytes = 4U * width;
        const auto lastRow = part.rowStartBit(height - 1U);
        const auto& bytes = source.partBytes.front();
        if (stride < rowBytes || stride > (std::numeric_limits<std::size_t>::max)()
            || !lastRow || *lastRow / 8U > bytes.size() || rowBytes > bytes.size() - *lastRow / 8U)
            return std::nullopt;
        BgrAlignedRows result;
        result.width = static_cast<int>(width);
        result.height = static_cast<int>(height);
        result.bytes_ = bytes.data();
        result.stride_ = static_cast<std::size_t>(stride);
        return result;
    }

    int width = 0, height = 0;
    static constexpr auto pixelFormat = GraphicsImagePixelFormat::BGR24;
    static constexpr auto packing = GraphicsImagePacking::Packed;
    [[nodiscard]] constexpr int pixelBytes() const noexcept { return 3; }

    void write(int y, std::uint8_t* output) const noexcept
    {
        const auto* row = bytes_ + static_cast<std::size_t>(y) * stride_;
        for (int x = 0; x < width; ++x, row += 4, output += 3)
            std::copy_n(row, 3, output);
    }

private:
    const std::uint8_t* bytes_ = nullptr;
    std::size_t stride_ = 0;
};

/**
 * Rows of pixels with two components: green and, in turn along the row, red or blue. The color that a pixel
 * does not have is the mean of its left and right neighbor, or of the only one at the end of a row.
 */
class BiColorRows
{
public:
    BiColorRows(const GraphicsImage& source, GraphicsImageCfaPattern phase,
                int bits, ColorRaster raster) noexcept
        : source_(source), raster_(raster), bits_(bits),
          layout_(GraphicsCpu::detail::biColorComponentLayout(phase)) {}

    void write(int y, std::uint8_t* out) const noexcept
    {
        GraphicsCpu::detail::withComponentReader(bits_, source_.packing,
                                                 [&](const auto read) { writeRow(y, out, read); });
    }

private:
    template<class Read>
    void writeRow(int y, std::uint8_t* out, const Read read) const noexcept
    {
        const auto* const bytes = source_.data() + static_cast<std::size_t>(raster_.sourceY(y)) * source_.stride;
        const auto code = [&](const int x, const bool green) {
            const auto component = 2U * static_cast<std::size_t>(x) + layout_.component(green);
            return static_cast<unsigned>(read(bytes, component)) >> (bits_ - 8);
        };
        for (int x = 0; x < raster_.outputWidth; ++x)
        {
            const int sx = raster_.sourceX(x);
            const int left = sx > 0 ? sx - 1 : sx + 1;
            const int right = sx + 1 < source_.width ? sx + 1 : sx - 1;
            const unsigned green = code(sx, true);
            const unsigned own = code(sx, false);
            // A single column has no neighbor to take the other color from.
            const unsigned other = source_.width == 1 ? green : (code(left, false) + code(right, false)) / 2U;
            const bool red = layout_.isRed(static_cast<std::size_t>(sx));
            const unsigned rgb[]{red ? own : other, green, red ? other : own};
            auto* const pixel = out + static_cast<std::size_t>(x) * 3U;
            for (unsigned channel = 0; channel < 3U; ++channel)
                pixel[channel] = (raster_.mask & (1U << channel)) != 0U ? static_cast<std::uint8_t>(rgb[channel]) : 0U;
        }
    }

    const GraphicsImage& source_;
    ColorRaster raster_;
    int bits_;
    GraphicsCpu::detail::BiColorComponentLayout layout_;
};

[[nodiscard]] constexpr int floorDiv256(int value) noexcept
{
    // Preserve arithmetic right shift of the old signed fixed-point terms
    // without depending on implementation-defined C++17 negative shifts.
    return value >= 0 ? value / 256 : -((-value + 255) / 256);
}

struct YcbcrLookup
{
    std::array<int, 256> redFromCr{}, greenFromCb{}, greenFromCr{}, blueFromCb{};

    constexpr YcbcrLookup() noexcept
    {
        for (int i = 0; i < 256; ++i)
        {
            const int offset = i - 128;
            redFromCr[i] = floorDiv256(359 * offset + 128);
            greenFromCb[i] = 88 * offset;
            greenFromCr[i] = 183 * offset;
            blueFromCb[i] = floorDiv256(454 * offset + 128);
        }
    }
};

[[nodiscard]] inline const YcbcrLookup& ycbcrLookup() noexcept
{
    static constexpr YcbcrLookup lookup;
    return lookup;
}

[[nodiscard]] inline std::array<std::uint8_t, 3> ycbcrToRgb(
    int y, int cb, int cr, const YcbcrLookup& lookup = ycbcrLookup()) noexcept
{
    const auto byte = [](int value) { return static_cast<std::uint8_t>(std::clamp(value, 0, 255)); };
    return {byte(y + lookup.redFromCr[cr]),
        byte(y - floorDiv256(lookup.greenFromCb[cb] + lookup.greenFromCr[cr] + 128)),
        byte(y + lookup.blueFromCb[cb])};
}

inline void writeYcbcrPixel(std::uint8_t* destination, int y, int cb, int cr,
                            const YcbcrLookup& lookup, std::uint8_t mask = 0x07U) noexcept
{
    const auto rgb = ycbcrToRgb(y, cb, cr, lookup);
    for (unsigned ch = 0; ch < 3; ++ch)
        destination[ch] = mask & (1U << ch) ? rgb[ch] : 0;
    destination[3] = 255;
}

/** Original luma for this column and original chroma shared by its two-pixel group. */
struct Ycbcr422Codes
{
    int y, cb, cr;
};

[[nodiscard]] inline Ycbcr422Codes readYcbcr422Codes(
    const std::uint8_t* row, const std::size_t x, const bool cbFirst) noexcept
{
    const auto* pair = row + 2U * (x & ~std::size_t{1});
    const unsigned first = cbFirst ? 1U : 0U;
    return {pair[first + ((x & 1U) ? 2U : 0U)], pair[1U - first], pair[3U - first]};
}

class Ycbcr422Rows
{
public:
    Ycbcr422Rows(const std::uint8_t* source, std::size_t stride, bool cbFirst,
                 ColorRaster raster) noexcept
        : source_(source), stride_(stride), raster_(raster),
          cbFirst_(cbFirst), lookup_(ycbcrLookup()) {}

    void write(int y, std::uint8_t* out) const noexcept
    {
        const auto* const row = source_ + static_cast<std::size_t>(raster_.sourceY(y)) * stride_;
        for (int x = 0; x < raster_.outputWidth; ++x)
        {
            const int sx = raster_.sourceX(x);
            const auto codes = readYcbcr422Codes(row, static_cast<std::size_t>(sx), cbFirst_);
            writeYcbcrPixel(out + static_cast<std::size_t>(x) * 4U, codes.y,
                codes.cb, codes.cr, lookup_, raster_.mask);
        }
    }

private:
    const std::uint8_t* source_;
    std::size_t stride_;
    ColorRaster raster_;
    bool cbFirst_;
    const YcbcrLookup& lookup_;
};

} // namespace
} // namespace graphics::detail
