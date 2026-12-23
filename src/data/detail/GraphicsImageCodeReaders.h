#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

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

[[nodiscard]] inline bool usesWordAlignedComponents(
    const GraphicsImage& source, const int componentBits, const int componentCount) noexcept
{
    // Match legacy Qt interpretation: a logical packed 10/12/14-bit row
    // declared as LSB/MSB uses words only if the complete word row fits.
    return source.bitAlignment != GraphicsImageBitAlignment::Packed
        && componentBits > 8 && componentBits < 16 && componentCount > 0
        && source.width > 0 && source.stride > 0
        && static_cast<std::uint64_t>(source.stride)
            >= static_cast<std::uint64_t>(source.width) * static_cast<unsigned>(componentCount) * 2U;
}

[[nodiscard]] inline std::uint32_t readComponent(
    const std::uint8_t* row, const std::size_t index, const int bitCount,
    const GraphicsImageBitAlignment alignment, const bool wordAligned) noexcept
{
    if (bitCount == 8)
        return row[index];
    if (bitCount == 16)
        return readLittleEndian16(row + index * 2U);
    if (wordAligned)
    {
        const std::uint32_t word = readLittleEndian16(row + index * 2U);
        return alignment == GraphicsImageBitAlignment::LeastSignificant
            ? word & ((1U << bitCount) - 1U) : word >> (16 - bitCount);
    }
    return readPackedBits(row, index * static_cast<std::size_t>(bitCount), bitCount);
}

template<int Bits>
[[nodiscard]] inline unsigned packedMonoCode(const std::uint8_t* row, const int x) noexcept
{
    static_assert(Bits == 10 || Bits == 12 || Bits == 14);
    const auto offset = static_cast<std::size_t>(x) * Bits;
    const auto* sample = row + offset / 8U;
    const auto shift = offset % 8U;
    unsigned word = readLittleEndian16(sample);
    if constexpr (Bits == 14)
        if (shift > 2U)
            word |= static_cast<unsigned>(sample[2]) << 16U;
    return (word >> shift) & ((1U << Bits) - 1U);
}

[[nodiscard]] inline std::array<unsigned, 2> packedMono12Pair(const std::uint8_t* bytes) noexcept
{
    const unsigned middle = bytes[1];
    return {bytes[0] | ((middle & 0xFU) << 8U),
            (middle >> 4U) | (static_cast<unsigned>(bytes[2]) << 4U)};
}

[[nodiscard]] inline std::uint16_t readMonoCode(
    const std::uint8_t* row, const int x, const int componentBits,
    const GraphicsImageBitAlignment alignment, const bool wordAligned) noexcept
{
    if (!wordAligned)
    {
        switch (componentBits)
        {
        case 10: return static_cast<std::uint16_t>(packedMonoCode<10>(row, x));
        case 12: return static_cast<std::uint16_t>(packedMonoCode<12>(row, x));
        case 14: return static_cast<std::uint16_t>(packedMonoCode<14>(row, x));
        }
    }
    return static_cast<std::uint16_t>(readComponent(row, static_cast<std::size_t>(x),
                                                    componentBits, alignment, wordAligned));
}

struct RgbCodes
{
    std::uint16_t red, green, blue, alpha;
};

[[nodiscard]] inline RgbCodes readRgbCodes(
    const std::uint8_t* row, const std::size_t x, const int componentBits, const int componentCount,
    const bool bgr, const bool alpha, const GraphicsImageBitAlignment alignment,
    const bool wordAligned) noexcept
{
    const auto offset = x * static_cast<std::size_t>(componentCount);
    const auto value = [&](const std::size_t channel) {
        return static_cast<std::uint16_t>(readComponent(row, offset + channel,
                                                        componentBits, alignment, wordAligned));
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
