#pragma once

#include "data/detail/Bayer8RowDemosaic.h"
#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace graphics::detail
{
namespace
{

// The declared alignment selects words only when the complete row fits them.
// Valid shorter 10/12/14-bit rows retain the existing packed interpretation.
[[nodiscard]] inline bool usesBayerWords(const GraphicsImage& image, const int bits) noexcept
{
    return bits > 8 && bits < 16 && image.bitAlignment != GraphicsImageBitAlignment::Packed
        && image.width > 0 && image.stride > 0 && image.width <= image.stride / 2;
}

struct BayerRaster
{
    int x, y, width, height;
    int outputWidth, outputHeight;
    std::uint8_t mask;
};

// The caller validates layout and extent, owns output memory and decides how to
// schedule rows. The input frame stays borrowed and immutable for this call.
class BayerRasterRows
{
public:
    BayerRasterRows(const GraphicsImage& image, const GraphicsImageCfaPattern phase,
                    const int bits, const bool wordAligned, const BayerRaster raster) noexcept
        : image_(image), phase_(phase), cell_(bayer8Cell(phase)), bits_(bits),
          wordAligned_(wordAligned), raster_(raster),
          interpolate_(std::int64_t{2} * raster.outputWidth >= raster.width
                       && std::int64_t{2} * raster.outputHeight >= raster.height)
    {
    }

    void write(const int y, std::uint8_t* const out) const noexcept
    {
        const auto sourceY = raster_.y + static_cast<int>(
            static_cast<std::int64_t>(y) * raster_.height / raster_.outputHeight);
        if (!interpolate_)
        {
            const int cellY = std::min(sourceY & ~1, std::max(0, image_.height - 2) & ~1);
            for (int x = 0; x < raster_.outputWidth; ++x)
                writePreviewPixel(sourceX(x), cellY, out + static_cast<std::size_t>(x) * 3U);
            return;
        }

        const bool interiorY = sourceY > 0 && sourceY + 1 < image_.height;
        const auto* const center = row(sourceY);
        const auto* const above = interiorY ? center - image_.stride : nullptr;
        const auto* const below = interiorY ? center + image_.stride : nullptr;
        for (int x = 0; x < raster_.outputWidth; ++x)
        {
            const int sx = sourceX(x);
            auto* const pixel = out + static_cast<std::size_t>(x) * 3U;
            const auto own = channel(sx, sourceY);
            if (!interiorY || sx == 0 || sx + 1 == image_.width)
            {
                for (unsigned ch = 0; ch < 3; ++ch)
                {
                    const auto wanted = static_cast<Bayer8Channel>(ch);
                    pixel[ch] = (raster_.mask & (1U << ch)) == 0 ? std::uint8_t{0}
                        : byte(own == wanted ? read(center, sx) : neighbors(sx, sourceY, wanted));
                }
                continue;
            }

            const auto here = read(center, sx);
            const auto left = read(center, sx - 1), right = read(center, sx + 1);
            const auto up = read(above, sx), down = read(below, sx);
            if (own == Bayer8Channel::Green)
            {
                const auto horizontal = (left + right + 1U) / 2U;
                const auto vertical = (up + down + 1U) / 2U;
                const bool redRow = channel(sx + 1, sourceY) == Bayer8Channel::Red;
                writeMasked(pixel, byte(redRow ? horizontal : vertical), byte(here),
                            byte(redRow ? vertical : horizontal));
            }
            else
            {
                const auto diagonal = (read(above, sx - 1) + read(above, sx + 1)
                    + read(below, sx - 1) + read(below, sx + 1) + 2U) / 4U;
                const auto green = (left + right + up + down + 2U) / 4U;
                writeMasked(pixel, byte(own == Bayer8Channel::Red ? here : diagonal),
                            byte(green), byte(own == Bayer8Channel::Blue ? here : diagonal));
            }
        }
    }

private:
    [[nodiscard]] int sourceX(const int x) const noexcept
    {
        return raster_.x + static_cast<int>(
            static_cast<std::int64_t>(x) * raster_.width / raster_.outputWidth);
    }

    [[nodiscard]] const std::uint8_t* row(const int y) const noexcept
    {
        return image_.data() + static_cast<std::size_t>(y) * image_.stride;
    }

    [[nodiscard]] Bayer8Channel channel(const int x, const int y) const noexcept
    {
        return cell_[((y & 1) << 1) | (x & 1)];
    }

    [[nodiscard]] std::uint8_t byte(const std::uint32_t value) const noexcept
    {
        return static_cast<std::uint8_t>(value >> (bits_ - 8));
    }

    [[nodiscard]] std::uint32_t read(const std::uint8_t* const bytes, const int x) const noexcept
    {
        if (bits_ == 8) return bytes[x];
        if (bits_ == 16 || wordAligned_)
        {
            const auto* const word = bytes + static_cast<std::size_t>(x) * 2U;
            const auto value = std::uint32_t{word[0]} | (std::uint32_t{word[1]} << 8U);
            if (bits_ == 16) return value;
            if (image_.bitAlignment == GraphicsImageBitAlignment::LeastSignificant)
                return value & ((1U << bits_) - 1U);
            return value >> (16 - bits_);
        }

        const auto offset = static_cast<std::size_t>(x) * static_cast<unsigned>(bits_);
        const auto shift = static_cast<unsigned>(offset % 8U);
        const auto* const first = bytes + offset / 8U;
        std::uint32_t packed = 0;
        for (unsigned i = 0; i < (shift + static_cast<unsigned>(bits_) + 7U) / 8U; ++i)
            packed |= std::uint32_t{first[i]} << (8U * i);
        return (packed >> shift) & ((1U << bits_) - 1U);
    }

    [[nodiscard]] std::uint32_t neighbors(const int x, const int y,
                                           const Bayer8Channel wanted) const noexcept
    {
        std::uint32_t total = 0, count = 0;
        for (int dy = -1; dy <= 1; ++dy)
        {
            const int rowY = y + dy;
            if (rowY < 0 || rowY >= image_.height) continue;
            const auto* const bytes = row(rowY);
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int colX = x + dx;
                if (colX < 0 || colX >= image_.width || channel(colX, rowY) != wanted) continue;
                total += read(bytes, colX);
                ++count;
            }
        }
        return count ? (total + count / 2U) / count : 0U;
    }

    void writeMasked(std::uint8_t* pixel, std::uint8_t red, std::uint8_t green,
                     std::uint8_t blue) const noexcept
    {
        pixel[0] = (raster_.mask & 0x01U) ? red : 0;
        pixel[1] = (raster_.mask & 0x02U) ? green : 0;
        pixel[2] = (raster_.mask & 0x04U) ? blue : 0;
    }

    void writePreviewPixel(const int x, const int cellY, std::uint8_t* const pixel) const noexcept
    {
        using Phase = GraphicsImageCfaPattern;
        const int cellX = std::min(x & ~1, std::max(0, image_.width - 2) & ~1);
        // The preview clamps the second sample on a one-pixel axis, and converts
        // each code to a byte before truncating the average of its green pair.
        const auto* const top = row(cellY);
        const auto* const bottom = row(std::min(cellY + 1, image_.height - 1));
        const int right = std::min(cellX + 1, image_.width - 1);
        const auto tl = byte(read(top, cellX)), tr = byte(read(top, right));
        const auto bl = byte(read(bottom, cellX)), br = byte(read(bottom, right));
        const auto avg = [](const unsigned a, const unsigned b)
        { return static_cast<std::uint8_t>((a + b) / 2U); };
        switch (phase_)
        {
        case Phase::RG: writeMasked(pixel, tl, avg(tr, bl), br); break;
        case Phase::GR: writeMasked(pixel, tr, avg(tl, br), bl); break;
        case Phase::GB: writeMasked(pixel, bl, avg(tl, br), tr); break;
        case Phase::BG: writeMasked(pixel, br, avg(tr, bl), tl); break;
        default: writeMasked(pixel, 0, 0, 0); break;
        }
    }

    const GraphicsImage& image_;
    GraphicsImageCfaPattern phase_;
    Bayer8Cell cell_;
    int bits_;
    bool wordAligned_;
    BayerRaster raster_;
    bool interpolate_;
};

} // namespace
} // namespace graphics::detail
