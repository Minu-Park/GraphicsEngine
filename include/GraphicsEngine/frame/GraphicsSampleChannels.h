#pragma once

/**
 * @file GraphicsSampleChannels.h
 * @brief What the numbers in a source component are, and where each of them is stored.
 *
 * A channel describes stored samples. It does not convert them: calibration belongs to the resource that refers to
 * the channel, and GraphicsChannelReader reads the values.
 */

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

enum class GraphicsSampleByteOrder : std::uint8_t
{
    Unspecified,
    LittleEndian,
    BigEndian,
    NotApplicable
};

enum class GraphicsSampleBitOrder : std::uint8_t
{
    Unspecified,
    LeastSignificantFirst,
    MostSignificantFirst,
    NotApplicable
};

/** What one channel measures. New roles are appended. */
enum class GraphicsChannelRole : std::uint8_t
{
    Unknown,
    Mono,
    /** One sample per pixel behind a color filter; GraphicsMosaicPattern names the color of each pixel. */
    Mosaic,
    White,
    Red,
    Green,
    Blue,
    Alpha,
    Luma,
    ChromaBlue,
    ChromaRed,
    CoordinateA,
    CoordinateB,
    CoordinateC,
    Intensity,
    Confidence,
    Validity,
    /** Which point a corner of a triangle is. */
    Index
};

/** How the bits of one sample form a number. */
enum class GraphicsSampleType : std::uint8_t
{
    Unknown,
    Unsigned,
    /** Two's complement. */
    Signed,
    /** IEC 60559 binary16, binary32 or binary64. */
    Float
};

/** Consecutive bits that hold a sample or a part of it. */
struct GraphicsBitRange
{
    std::uint32_t firstBit = 0U;
    std::uint8_t bits = 0U;
};

/**
 * @brief Where the samples of one channel are.
 *
 * Bit positions count from the start of the part. The sample of column c and row r, both counted in samples of this
 * channel, begins at
 *
 *     firstBit + r * rowStepBits + (c / groupColumns) * groupStepBits + bitRanges[(c % groupColumns) * n].firstBit
 *
 * where n is the number of ranges of one sample, `bitRanges.size() / groupColumns`. Without ranges the last term is 0.
 * With `continuousRows`, r is 0 and c counts all pixels of the image one row after the other, in samples of this channel.
 *
 * With LeastSignificantFirst, bit 0 is the least significant bit of a word of `wordBits`, and `byteOrder` orders the
 * bytes inside each word. The words follow each other from the start of each row, or from the start of the part if
 * `rowStepBits` is not a multiple of 8. With MostSignificantFirst, bit 0 is the most significant bit of the first byte, and the
 * first bit of a range is its most significant one.
 */
struct GraphicsSamplePosition
{
    /** Index of the part. Planes are separate parts. */
    std::uint32_t part = 0U;
    std::uint64_t firstBit = 0U;
    /** Distance between two groups of columns. */
    std::uint64_t groupStepBits = 0U;
    /** Number of columns after which the arrangement repeats; 1 for ordinary formats. */
    std::uint32_t groupColumns = 1U;
    /**
     * The ranges of each column of a group, one column after the other. Within a sample the low part comes first.
     * Empty for ordinary samples, whose bits follow each other from the start of their group of one column.
     */
    std::vector<GraphicsBitRange> bitRanges;
    /** Distance between two rows. Negative for an image stored from the bottom up; need not be a multiple of 8. */
    std::int64_t rowStepBits = 0;
    /** Size of the units whose bytes `byteOrder` orders: 8, 16, 32 or 64. */
    std::uint8_t wordBits = 8U;
    /** Required for words of more than 8 bits. It must agree with the order that the part reports, if it reports one. */
    GraphicsSampleByteOrder byteOrder = GraphicsSampleByteOrder::Unspecified;
    GraphicsSampleBitOrder bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    /** Whether a group of columns that a row does not fill continues in the next row. Then `rowStepBits` is not used. */
    bool continuousRows = false;
};

/** One kind of number in a source component. */
struct GraphicsChannel
{
    GraphicsChannelRole role = GraphicsChannelRole::Unknown;
    GraphicsSampleType type = GraphicsSampleType::Unknown;
    /** Significant bits of one sample, without padding. */
    std::uint8_t bits = 0U;
    /** Number of pixel columns and rows that share one sample, for example 2 and 2 for the chroma of 4:2:0. */
    std::uint32_t columnsPerSample = 1U;
    std::uint32_t rowsPerSample = 1U;
    /** Missing when the samples cannot be located; GraphicsChannelLayout::problem says why. */
    std::optional<GraphicsSamplePosition> position;
};

/** The colors of a filter in front of the sensor, repeated over the whole image. */
struct GraphicsMosaicPattern
{
    std::uint32_t columns = 0U;
    std::uint32_t rows = 0U;
    /** `columns * rows` colors, row by row. */
    std::vector<GraphicsChannelRole> colors;

    /** The color of a pixel, or Unknown for an empty pattern. */
    [[nodiscard]] GraphicsChannelRole at(const std::uint64_t column, const std::uint64_t row) const noexcept
    {
        if (columns == 0U || rows == 0U || colors.size() != std::size_t{columns} * rows)
            return GraphicsChannelRole::Unknown;
        return colors[static_cast<std::size_t>(row % rows * columns + column % columns)];
    }
};

/** All channels of one source component. */
struct GraphicsChannelLayout
{
    /** Size of the component in pixels. A linear array has one row. */
    std::uint64_t width = 0U;
    std::uint64_t height = 0U;
    std::vector<GraphicsChannel> channels;
    std::optional<GraphicsMosaicPattern> mosaic;
    /** Why samples cannot be located, or null. The bytes and the channels known so far stay available. */
    const char* problem = nullptr;

    /** Index of the first channel with this role. */
    [[nodiscard]] std::optional<std::size_t> find(const GraphicsChannelRole role) const noexcept
    {
        for (std::size_t i = 0U; i < channels.size(); ++i)
            if (channels[i].role == role) return i;
        return std::nullopt;
    }
};

namespace graphics_frame_detail
{
/** Limits of a described channel layout. Frame records and files use the same limits. */
inline constexpr std::size_t kMaximumChannels = 4096U;
inline constexpr std::size_t kMaximumBitRanges = 4096U;
inline constexpr std::size_t kMaximumMosaicColors = 4096U;

/** Why the samples of a channel that has a position cannot be read, or null. Sizes and bytes are not considered. */
[[nodiscard]] inline const char* channelProblem(const GraphicsChannel& channel,
                                                const GraphicsSamplePosition& position) noexcept
{
    using Type = GraphicsSampleType;
    constexpr auto kMaximumCount = static_cast<std::uint32_t>((std::numeric_limits<std::int32_t>::max)());
    const unsigned bits = channel.bits;
    if (channel.type == Type::Float)
    {
        if (bits != 16U && bits != 32U && bits != 64U) return "samples of this size are not supported";
    }
    else if (channel.type != Type::Unsigned && channel.type != Type::Signed)
        return "the type of the samples is not described";
    else if (bits == 0U || bits > 64U) return "samples of this size are not supported";

    if (channel.columnsPerSample == 0U || channel.rowsPerSample == 0U || position.groupColumns == 0U
        || channel.columnsPerSample > kMaximumCount || channel.rowsPerSample > kMaximumCount
        || position.groupColumns > kMaximumCount || (position.bitRanges.empty() && position.groupColumns != 1U)
        || position.bitRanges.size() % position.groupColumns != 0U
        || (position.continuousRows && channel.rowsPerSample != 1U))
        return "the arrangement of the samples is not valid";
    const std::size_t rangesPerSample = position.bitRanges.size() / position.groupColumns;
    for (std::size_t first = 0U; first < position.bitRanges.size(); first += rangesPerSample)
    {
        unsigned sum = 0U;
        for (std::size_t i = 0U; i < rangesPerSample; ++i)
        {
            const unsigned part = position.bitRanges[first + i].bits;
            if (part == 0U || part > 64U || (sum += part) > bits) return "the bit ranges do not form a sample";
        }
        if (sum != bits) return "the bit ranges do not form a sample";
    }

    const bool most = position.bitOrder == GraphicsSampleBitOrder::MostSignificantFirst;
    if (!most && position.bitOrder != GraphicsSampleBitOrder::LeastSignificantFirst)
        return "the bit order is not described";
    const unsigned word = position.wordBits;
    if ((word != 8U && word != 16U && word != 32U && word != 64U) || (most && word != 8U))
        return "words of this size are not supported";
    if (word != 8U && position.byteOrder != GraphicsSampleByteOrder::LittleEndian
        && position.byteOrder != GraphicsSampleByteOrder::BigEndian)
        return "the byte order is not described";
    return nullptr;
}
} // namespace graphics_frame_detail
