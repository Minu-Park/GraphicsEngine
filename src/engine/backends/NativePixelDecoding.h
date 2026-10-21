#pragma once

/**
 * @file NativePixelDecoding.h
 * @brief Pixel-level readers shared by native image conversion and hover sampling.
 *
 * Internal to the 2D backend: component reads for packed and word-aligned
 * layouts, CFA phase lookups, and YCbCr to RGB conversion.
 */

#include "engine/GraphicsImage.h"

#include <QtGlobal>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace NativePixelDecoding
{
[[nodiscard]] inline uchar clampToByte(const int value)
{
    return static_cast<uchar>(std::clamp(value, 0, 255));
}

[[nodiscard]] inline std::uint16_t readLittleEndian16(const std::uint8_t* data)
{
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0])
        | (static_cast<std::uint16_t>(data[1]) << 8));
}

[[nodiscard]] inline std::uint32_t readPackedBits(
    const std::uint8_t* data,
    const std::size_t bitOffset,
    const int bitCount)
{
    const std::size_t byteOffset = bitOffset / 8U;
    const int bitShift = static_cast<int>(bitOffset % 8U);
    const int byteCount = (bitShift + bitCount + 7) / 8;
    std::uint32_t packed = 0;
    for (int byte = 0; byte < byteCount; ++byte)
    {
        packed |= static_cast<std::uint32_t>(data[byteOffset + byte]) << (byte * 8);
    }
    return (packed >> bitShift) & ((1U << bitCount) - 1U);
}

[[nodiscard]] inline std::uint32_t readComponent(
    const std::uint8_t* line,
    const int index,
    const int bitCount,
    const GraphicsImageBitAlignment alignment,
    const bool wordAligned)
{
    if (bitCount == 8)
    {
        return line[index];
    }
    if (bitCount == 16)
    {
        return readLittleEndian16(line + static_cast<std::size_t>(index) * 2U);
    }
    if (wordAligned)
    {
        const std::uint32_t value = readLittleEndian16(
            line + static_cast<std::size_t>(index) * 2U);
        if (alignment == GraphicsImageBitAlignment::LeastSignificant)
        {
            return value & ((1U << bitCount) - 1U);
        }
        return value >> (16 - bitCount);
    }
    return readPackedBits(
        line,
        static_cast<std::size_t>(index) * static_cast<std::size_t>(bitCount),
        bitCount);
}

[[nodiscard]] inline bool usesWordAlignedComponents(
    const GraphicsImage& frame,
    const int componentBits,
    const int componentCount)
{
    if (frame.bitAlignment == GraphicsImageBitAlignment::Packed
        || componentBits <= 8
        || componentBits >= 16
        || componentCount <= 0)
    {
        return false;
    }
    const std::size_t required = static_cast<std::size_t>(frame.width)
                                 * static_cast<std::size_t>(componentCount)
                                 * 2U;
    return static_cast<std::size_t>(frame.stride) >= required;
}

enum class BayerPattern
{
    GR,
    RG,
    GB,
    BG
};

enum class BiColorPattern
{
    RGBG,
    GRGB,
    BGRG,
    GBGR
};

enum class BayerChannel
{
    Red,
    Green,
    Blue
};

[[nodiscard]] inline BayerChannel biColorChannelAt(
    const BiColorPattern pattern,
    const int x,
    const int y)
{
    const bool oddX = (x & 1) != 0;
    const bool oddY = (y & 1) != 0;
    switch (pattern)
    {
    case BiColorPattern::RGBG:
        if (!oddY) return oddX ? BayerChannel::Green : BayerChannel::Red;
        return oddX ? BayerChannel::Green : BayerChannel::Blue;
    case BiColorPattern::GRGB:
        if (!oddY) return oddX ? BayerChannel::Red : BayerChannel::Green;
        return oddX ? BayerChannel::Blue : BayerChannel::Green;
    case BiColorPattern::BGRG:
        if (!oddY) return oddX ? BayerChannel::Green : BayerChannel::Blue;
        return oddX ? BayerChannel::Green : BayerChannel::Red;
    case BiColorPattern::GBGR:
        if (!oddY) return oddX ? BayerChannel::Blue : BayerChannel::Green;
        return oddX ? BayerChannel::Red : BayerChannel::Green;
    }
    return BayerChannel::Green;
}

struct YcbcrLookup final
{
    YcbcrLookup()
    {
        for (int component = 0; component < 256; ++component)
        {
            const int offset = component - 128;
            redFromCr[component] = (359 * offset + 128) >> 8;
            greenFromCb[component] = 88 * offset;
            greenFromCr[component] = 183 * offset;
            blueFromCb[component] = (454 * offset + 128) >> 8;
        }
    }

    std::array<int, 256> redFromCr;
    std::array<int, 256> greenFromCb;
    std::array<int, 256> greenFromCr;
    std::array<int, 256> blueFromCb;
};

[[nodiscard]] inline const YcbcrLookup& ycbcrLookup()
{
    static const YcbcrLookup lookup;
    return lookup;
}

inline constexpr quint8 kRgbChannelMask = 0x07;

/**
 * @brief Converts one full-range YCbCr code triple to RGB bytes.
 * @param y Luma code in [0, 255].
 * @param cb Blue-difference chroma code in [0, 255].
 * @param cr Red-difference chroma code in [0, 255].
 * @param lookup Precomputed chroma offsets; defaults to the shared table.
 */
[[nodiscard]] inline std::array<uchar, 3> ycbcrToRgb(
    const int y,
    const int cb,
    const int cr,
    const YcbcrLookup& lookup = ycbcrLookup()) noexcept
{
    return {
        clampToByte(y + lookup.redFromCr[cr]),
        clampToByte(y - ((lookup.greenFromCb[cb] + lookup.greenFromCr[cr] + 128) >> 8)),
        clampToByte(y + lookup.blueFromCb[cb])};
}

inline void writeRgb888(
    uchar* pixel,
    const uchar red,
    const uchar green,
    const uchar blue,
    const quint8 rgbMask) noexcept
{
    pixel[0] = (rgbMask & 0x01U) != 0U ? red : static_cast<uchar>(0);
    pixel[1] = (rgbMask & 0x02U) != 0U ? green : static_cast<uchar>(0);
    pixel[2] = (rgbMask & 0x04U) != 0U ? blue : static_cast<uchar>(0);
}

inline void writeYcbcrPixel(
    uchar* destination,
    const int y,
    const int cb,
    const int cr,
    const YcbcrLookup& lookup,
    const quint8 rgbMask = kRgbChannelMask)
{
    const auto rgb = ycbcrToRgb(y, cb, cr, lookup);
    writeRgb888(destination, rgb[0], rgb[1], rgb[2], rgbMask);
    destination[3] = 255;
}

/**
 * CFA color at a sample. The pattern names the top-left 2x2 cell (GR means
 * G at (0,0) and R at (1,0)); coordinates are relative to that cell phase.
 */
[[nodiscard]] inline BayerChannel bayerChannelAt(const BayerPattern pattern, const int x, const int y) noexcept
{
    const bool oddX = (x & 1) != 0;
    const bool oddY = (y & 1) != 0;
    const bool green = oddX != oddY
        ? (pattern == BayerPattern::RG || pattern == BayerPattern::BG)
        : (pattern == BayerPattern::GR || pattern == BayerPattern::GB);
    if (green)
    {
        return BayerChannel::Green;
    }
    // A non-green sample is red on the red row of the pattern.
    const bool redRow = (pattern == BayerPattern::GR || pattern == BayerPattern::RG) != oddY;
    return redRow ? BayerChannel::Red : BayerChannel::Blue;
}

[[nodiscard]] inline std::optional<BayerPattern> bayerPatternFor(const GraphicsImagePixelFormat format) noexcept
{
    const GraphicsImagePixelFormatInfo& info = graphicsImagePixelFormatInfo(format);
    if (info.family != GraphicsImagePixelFamily::Bayer)
    {
        return std::nullopt;
    }
    switch (info.cfa)
    {
    case GraphicsImageCfaPattern::GR: return BayerPattern::GR;
    case GraphicsImageCfaPattern::RG: return BayerPattern::RG;
    case GraphicsImageCfaPattern::GB: return BayerPattern::GB;
    case GraphicsImageCfaPattern::BG: return BayerPattern::BG;
    default: return std::nullopt;
    }
}

[[nodiscard]] inline std::optional<BiColorPattern> biColorPatternFor(const GraphicsImagePixelFormat format) noexcept
{
    const GraphicsImagePixelFormatInfo& info = graphicsImagePixelFormatInfo(format);
    if (info.family != GraphicsImagePixelFamily::BiColor)
    {
        return std::nullopt;
    }
    switch (info.cfa)
    {
    case GraphicsImageCfaPattern::RGBG: return BiColorPattern::RGBG;
    case GraphicsImageCfaPattern::GRGB: return BiColorPattern::GRGB;
    case GraphicsImageCfaPattern::BGRG: return BiColorPattern::BGRG;
    case GraphicsImageCfaPattern::GBGR: return BiColorPattern::GBGR;
    default: return std::nullopt;
    }
}
}
