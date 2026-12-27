#pragma once

#include "data/detail/GraphicsImageCodeReaders.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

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
