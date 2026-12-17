#pragma once

/**
 * @file NativePixelDecoding.h
 * @brief Pixel-level readers shared by native image conversion and hover sampling.
 *
 * Internal to the 2D backend: component reads for packed and word-aligned
 * layouts, CFA phase lookups, and YCbCr to RGB conversion.
 */

#include "data/detail/ColorDecodeRows.h"
#include "data/detail/GraphicsImageCodeReaders.h"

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

using GraphicsCpu::detail::readLittleEndian16;
using GraphicsCpu::detail::readPackedBits;
using GraphicsCpu::detail::readComponent;
using GraphicsCpu::detail::usesWordAlignedComponents;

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

using graphics::detail::YcbcrLookup;
using graphics::detail::writeYcbcrPixel;
using graphics::detail::ycbcrLookup;
using graphics::detail::ycbcrToRgb;

inline constexpr quint8 kRgbChannelMask = 0x07;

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

[[nodiscard]] inline std::optional<BayerPattern> bayerPatternFor(const GraphicsImageCfaPattern cfa) noexcept
{
    switch (cfa)
    {
    case GraphicsImageCfaPattern::GR: return BayerPattern::GR;
    case GraphicsImageCfaPattern::RG: return BayerPattern::RG;
    case GraphicsImageCfaPattern::GB: return BayerPattern::GB;
    case GraphicsImageCfaPattern::BG: return BayerPattern::BG;
    default: return std::nullopt;
    }
}

[[nodiscard]] inline std::optional<BiColorPattern> biColorPatternFor(const GraphicsImageCfaPattern cfa) noexcept
{
    switch (cfa)
    {
    case GraphicsImageCfaPattern::RGBG: return BiColorPattern::RGBG;
    case GraphicsImageCfaPattern::GRGB: return BiColorPattern::GRGB;
    case GraphicsImageCfaPattern::BGRG: return BiColorPattern::BGRG;
    case GraphicsImageCfaPattern::GBGR: return BiColorPattern::GBGR;
    default: return std::nullopt;
    }
}
}
