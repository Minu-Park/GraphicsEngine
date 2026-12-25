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

enum class BiColorChannel { Red, Green, Blue };

[[nodiscard]] constexpr BiColorChannel biColorChannel(
    GraphicsImageCfaPattern phase, int x, int y) noexcept
{
    using Phase = GraphicsImageCfaPattern;
    using Channel = BiColorChannel;
    const bool oddX = (x & 1) != 0;
    const bool oddY = (y & 1) != 0;
    switch (phase)
    {
    case Phase::RGBG: return oddX ? Channel::Green : (oddY ? Channel::Blue : Channel::Red);
    case Phase::GRGB: return oddX ? (oddY ? Channel::Blue : Channel::Red) : Channel::Green;
    case Phase::BGRG: return oddX ? Channel::Green : (oddY ? Channel::Red : Channel::Blue);
    case Phase::GBGR: return oddX ? (oddY ? Channel::Red : Channel::Blue) : Channel::Green;
    default: return Channel::Green;
    }
}

// Validated borrowed raster, independent output row and caller-owned scheduling.
class BiColorRows
{
public:
    BiColorRows(const GraphicsImage& source, GraphicsImageCfaPattern phase,
                int bits, ColorRaster raster) noexcept
        : source_(source), phase_(phase), bits_(bits), raster_(raster) {}

    void write(int y, std::uint8_t* out) const noexcept
    {
        GraphicsCpu::detail::withComponentReader(bits_, source_.packing,
                                                 [&](const auto read) { writeRow(y, out, read); });
    }

private:
    template<class Read>
    void writeRow(int y, std::uint8_t* out, const Read read) const noexcept
    {
        const int sy = raster_.sourceY(y);
        for (int x = 0; x < raster_.outputWidth; ++x)
        {
            const int sx = raster_.sourceX(x);
            const auto own = biColorChannel(phase_, sx, sy);
            const auto here = sample(sx, sy, read);
            auto* const pixel = out + static_cast<std::size_t>(x) * 3U;
            for (unsigned ch = 0; ch < 3; ++ch)
            {
                const auto wanted = static_cast<BiColorChannel>(ch);
                pixel[ch] = !(raster_.mask & (1U << ch)) ? 0
                    : own == wanted ? here : average(sx, sy, wanted, here, read);
            }
        }
    }

    template<class Read>
    [[nodiscard]] std::uint8_t sample(int x, int y, const Read& read) const noexcept
    {
        const auto* const bytes = source_.data() + static_cast<std::size_t>(y) * source_.stride;
        return static_cast<std::uint8_t>(read(bytes, static_cast<std::size_t>(x)) >> (bits_ - 8));
    }

    template<class Read>
    [[nodiscard]] std::uint8_t average(int x, int y, BiColorChannel wanted, std::uint8_t here,
                                       const Read& read) const noexcept
    {
        unsigned total = 0, count = 0;
        for (int dy = -1; dy <= 1; ++dy)
        {
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int sx = std::clamp(x + dx, 0, source_.width - 1);
                const int sy = std::clamp(y + dy, 0, source_.height - 1);
                if (biColorChannel(phase_, sx, sy) != wanted) continue;
                total += sample(sx, sy, read);
                ++count;
            }
        }
        return count ? static_cast<std::uint8_t>(total / count) : here;
    }

    const GraphicsImage& source_;
    GraphicsImageCfaPattern phase_;
    int bits_;
    ColorRaster raster_;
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

class Ycbcr422Rows
{
public:
    Ycbcr422Rows(const std::uint8_t* source, std::size_t stride, bool cbFirst,
                 ColorRaster raster) noexcept
        : source_(source), stride_(stride), raster_(raster),
          first_(cbFirst ? 1U : 0U), lookup_(ycbcrLookup()) {}

    void write(int y, std::uint8_t* out) const noexcept
    {
        const auto* const row = source_ + static_cast<std::size_t>(raster_.sourceY(y)) * stride_;
        for (int x = 0; x < raster_.outputWidth; ++x)
        {
            const int sx = raster_.sourceX(x);
            const auto* pair = row + static_cast<std::size_t>(sx & ~1) * 2U;
            const auto luma = pair[first_ + ((sx & 1) ? 2U : 0U)];
            writeYcbcrPixel(out + static_cast<std::size_t>(x) * 4U, luma,
                pair[1U - first_], pair[3U - first_], lookup_, raster_.mask);
        }
    }

private:
    const std::uint8_t* source_;
    std::size_t stride_;
    ColorRaster raster_;
    unsigned first_;
    const YcbcrLookup& lookup_;
};

} // namespace
} // namespace graphics::detail
