#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

/** How samples of 10, 12 and 14 bits lie in memory; others fill their bytes and use Packed. */
enum class ImageSampleOrder
{
    /** One after the other without gaps, lowest bit first. */
    Packed,
    /** In the low or in the high bits of each little-endian 16-bit word. */
    LowBits,
    HighBits,
    /** Two samples in three bytes: the high bits of the first, the low bits of both, the high bits of the second. */
    PackedPairs
};

/** The colors of a filter: the top-left 2x2 cell of Bayer, or the first two pixels of a BiColor row. */
enum class GraphicsImageCfaPattern : std::uint8_t
{
    None,
    GR,
    RG,
    GB,
    BG,
    RGBG,
    GRGB,
    BGRG,
    GBGR
};

namespace GraphicsCpu::detail {
namespace {

// Readers operate on a validated row and an in-range logical component.
// Keep private name linkage: this header does not define SDK/Viewer exports.
[[nodiscard]] inline std::uint16_t readLittleEndian16(const std::uint8_t* bytes) noexcept
{
    return static_cast<std::uint16_t>(bytes[0] | (static_cast<unsigned>(bytes[1]) << 8U));
}

[[nodiscard]] inline std::uint32_t readPackedBits(
    const std::uint8_t* row, const std::size_t bitOffset, const int bitCount) noexcept
{
    const auto byteOffset = bitOffset / 8U;
    const auto bitShift = static_cast<int>(bitOffset % 8U);
    const auto byteCount = (bitShift + bitCount + 7) / 8;
    std::uint32_t packed = 0;
    for (int byte = 0; byte < byteCount; ++byte)
        packed |= static_cast<std::uint32_t>(row[byteOffset + byte]) << (byte * 8);
    return (packed >> bitShift) & ((1U << bitCount) - 1U);
}

/** Reads a sample of 10 or 12 bits that shares three bytes with its neighbor. */
[[nodiscard]] inline std::uint32_t readPairedBits(
    const std::uint8_t* row, const std::size_t index, const int bitCount) noexcept
{
    const auto* pair = row + index / 2U * 3U;
    const bool second = (index & 1U) != 0U;
    const std::uint32_t high = pair[second ? 2U : 0U];
    const std::uint32_t low = second ? pair[1] >> 4U : pair[1] & 0xFU;
    const int lowBits = bitCount - 8;
    return (high << lowBits) | (low & ((1U << lowBits) - 1U));
}

template<int Bits>
[[nodiscard]] inline unsigned packedMonoCode(const std::uint8_t* row, const std::size_t x) noexcept
{
    static_assert(Bits == 10 || Bits == 12 || Bits == 14);
    const auto offset = x * Bits;
    const auto* sample = row + offset / 8U;
    const auto shift = offset % 8U;
    unsigned word = readLittleEndian16(sample);
    if constexpr (Bits == 14)
        if (shift > 2U)
            word |= static_cast<unsigned>(sample[2]) << 16U;
    return (word >> shift) & ((1U << Bits) - 1U);
}

/** Reads component `index` of a row whose sample width and packing are known when the code is compiled. */
template<int Bits, ImageSampleOrder Packing>
struct ComponentReader
{
    [[nodiscard]] std::uint32_t operator()(const std::uint8_t* row, const std::size_t index) const noexcept
    {
        if constexpr (Bits == 8)
            return row[index];
        else if constexpr (Bits == 16)
            return readLittleEndian16(row + index * 2U);
        else if constexpr (Packing == ImageSampleOrder::LowBits)
            return readLittleEndian16(row + index * 2U) & ((1U << Bits) - 1U);
        else if constexpr (Packing == ImageSampleOrder::HighBits)
            return static_cast<std::uint32_t>(readLittleEndian16(row + index * 2U) >> (16 - Bits));
        else if constexpr (Packing == ImageSampleOrder::PackedPairs)
            return readPairedBits(row, index, Bits);
        else
            return packedMonoCode<Bits>(row, index);
    }
};

/**
 * Calls `visit` with the reader of samples of `bitCount` bits, 8 to 16. A caller that reads many samples
 * chooses the reader once, outside its loop.
 */
template<class Visit>
decltype(auto) withComponentReader(const int bitCount, const ImageSampleOrder packing, Visit&& visit)
{
    using Packing = ImageSampleOrder;
    const auto words = [&](auto bits) -> decltype(auto) {
        constexpr int kBits = decltype(bits)::value;
        switch (packing)
        {
        case Packing::LowBits: return visit(ComponentReader<kBits, Packing::LowBits>{});
        case Packing::HighBits: return visit(ComponentReader<kBits, Packing::HighBits>{});
        case Packing::PackedPairs: return visit(ComponentReader<kBits, Packing::PackedPairs>{});
        case Packing::Packed: break;
        }
        return visit(ComponentReader<kBits, Packing::Packed>{});
    };
    switch (bitCount)
    {
    case 8: return visit(ComponentReader<8, Packing::Packed>{});
    case 10: return words(std::integral_constant<int, 10>{});
    case 12: return words(std::integral_constant<int, 12>{});
    case 14: return words(std::integral_constant<int, 14>{});
    default: return visit(ComponentReader<16, Packing::Packed>{});
    }
}

[[nodiscard]] inline std::uint32_t readComponent(
    const std::uint8_t* row, const std::size_t index, const int bitCount,
    const ImageSampleOrder packing) noexcept
{
    if (bitCount < 8)
        return readPackedBits(row, index * static_cast<std::size_t>(bitCount), bitCount);
    return withComponentReader(bitCount, packing, [&](const auto read) { return read(row, index); });
}

[[nodiscard]] inline std::array<unsigned, 2> packedMono12Pair(const std::uint8_t* bytes) noexcept
{
    const unsigned middle = bytes[1];
    return {bytes[0] | ((middle & 0xFU) << 8U),
            (middle >> 4U) | (static_cast<unsigned>(bytes[2]) << 4U)};
}

[[nodiscard]] inline std::uint16_t readMonoCode(
    const std::uint8_t* row, const int x, const int componentBits,
    const ImageSampleOrder packing) noexcept
{
    return static_cast<std::uint16_t>(readComponent(row, static_cast<std::size_t>(x),
                                                    componentBits, packing));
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

/** Two measured components per BiColor pixel; only one alternating color exists. */
struct BiColorComponentLayout
{
    bool greenFirst;
    bool redFirst;
    [[nodiscard]] constexpr std::size_t component(const bool green) const noexcept
    { return green == greenFirst ? 0U : 1U; }
    [[nodiscard]] constexpr bool isRed(const std::size_t x) const noexcept
    { return ((x & 1U) == 0U) == redFirst; }
};

[[nodiscard]] constexpr BiColorComponentLayout biColorComponentLayout(
    const GraphicsImageCfaPattern phase) noexcept
{
    return {phase == GraphicsImageCfaPattern::GRGB || phase == GraphicsImageCfaPattern::GBGR,
            phase == GraphicsImageCfaPattern::RGBG || phase == GraphicsImageCfaPattern::GRGB};
}

struct BiColorCodes
{
    std::uint16_t green, alternating;
    bool red;
};

[[nodiscard]] inline BiColorCodes readBiColorCodes(
    const std::uint8_t* row, const std::size_t x, const int bits,
    const ImageSampleOrder packing, const GraphicsImageCfaPattern phase) noexcept
{
    const auto layout = biColorComponentLayout(phase);
    const auto value = [&](const bool green) {
        return static_cast<std::uint16_t>(readComponent(row, 2U * x + layout.component(green), bits, packing));
    };
    return {value(true), value(false), layout.isRed(x)};
}

struct RgbCodes
{
    std::uint16_t red, green, blue, alpha;
};

[[nodiscard]] inline RgbCodes readRgbCodes(
    const std::uint8_t* row, const std::size_t x, const int componentBits, const int componentCount,
    const bool bgr, const bool alpha, const ImageSampleOrder packing) noexcept
{
    const auto offset = x * static_cast<std::size_t>(componentCount);
    const auto value = [&](const std::size_t channel) {
        return static_cast<std::uint16_t>(readComponent(row, offset + channel,
                                                        componentBits, packing));
    };
    // RGBX's fourth word is not alpha; do not even read it as one.
    return {value(bgr ? 2 : 0), value(1), value(bgr ? 0 : 2),
            alpha ? value(3) : std::uint16_t{0}};
}

[[nodiscard]] inline int nearestSourceCoordinate(
    const int coordinate, const int outputExtent, const int sourceExtent) noexcept
{
    return std::min(sourceExtent - 1,
                    static_cast<int>(static_cast<std::int64_t>(coordinate) * sourceExtent / outputExtent));
}

} // namespace
} // namespace GraphicsCpu::detail
