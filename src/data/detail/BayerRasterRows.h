#pragma once

#include "data/GraphicsImageReader.h"

#include "data/detail/Bayer8RowDemosaic.h"
#include "data/detail/GraphicsImageCodeReaders.h"
#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace graphics::detail
{
namespace
{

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
    BayerRasterRows(const GraphicsImageReader& image, const GraphicsImageCfaPattern phase,
                    const int bits, const BayerRaster raster) noexcept
        : image_(image), phase_(phase), cell_(bayer8Cell(phase)), bits_(bits),
          raster_(raster),
          interpolate_(std::int64_t{2} * raster.outputWidth >= raster.width
                       && std::int64_t{2} * raster.outputHeight >= raster.height)
    {
    }

    void write(const int y, std::uint8_t* const out) const noexcept
    {
        GraphicsCpu::detail::withComponentReader(bits_, image_.packing,
                                                 [&](const auto read) { writeRow(y, out, read); });
    }

private:
    template<class Read>
    void writeRow(const int y, std::uint8_t* const out, const Read readCode) const noexcept
    {
        const auto read = [readCode](const std::uint8_t* const bytes, const int x)
        { return readCode(bytes, static_cast<std::size_t>(x)); };
        const auto sourceY = raster_.y + static_cast<int>(
            static_cast<std::int64_t>(y) * raster_.height / raster_.outputHeight);
        if (!interpolate_)
        {
            const int cellY = std::min(sourceY & ~1, std::max(0, image_.height - 2) & ~1);
            for (int x = 0; x < raster_.outputWidth; ++x)
                writePreviewPixel(sourceX(x), cellY, out + static_cast<std::size_t>(x) * 3U, read);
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
                        : byte(own == wanted ? read(center, sx) : neighbors(sx, sourceY, wanted, read));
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

    template<class Read>
    [[nodiscard]] std::uint32_t neighbors(const int x, const int y, const Bayer8Channel wanted,
                                          const Read& read) const noexcept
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

    template<class Read>
    void writePreviewPixel(const int x, const int cellY, std::uint8_t* const pixel, const Read& read) const noexcept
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

    const GraphicsImageReader& image_;
    GraphicsImageCfaPattern phase_;
    Bayer8Cell cell_;
    int bits_;
    BayerRaster raster_;
    bool interpolate_;
};

} // namespace
} // namespace graphics::detail
