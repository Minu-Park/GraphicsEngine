#pragma once

/**
 * @file GraphicsChannelReader.h
 * @brief Reads the stored values of one channel of a source component.
 *
 * Every consumer reads samples through this class, whatever their format is. Values are the numbers that the producer
 * stored; calibration is not applied.
 */

#include "GraphicsNumber.h"
#include "GraphicsSampleChannels.h"
#include "GraphicsSampleComponent.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

namespace graphics_channel_detail
{
[[nodiscard]] inline bool littleEndianHost() noexcept
{
    const std::uint16_t one = 1U;
    std::uint8_t first = 0U;
    std::memcpy(&first, &one, 1U);
    return first == 1U;
}

[[nodiscard]] inline std::uint64_t lowBits(const std::uint64_t value, const unsigned bits) noexcept
{
    return bits >= 64U ? value : value & ((std::uint64_t{1U} << bits) - 1U);
}

/** The integer that a two's complement code of `bits` bits means. */
[[nodiscard]] inline std::int64_t signedNumber(const std::uint64_t code, const unsigned bits) noexcept
{
    const std::uint64_t sign = std::uint64_t{1U} << (bits - 1U);
    return static_cast<std::int64_t>((code ^ sign) - sign);
}

/** Number that the bits of one sample mean; the nearest one for an integer that `double` does not hold. */
[[nodiscard]] inline double number(const std::uint64_t code, const GraphicsSampleType type, const unsigned bits) noexcept
{
    if (type == GraphicsSampleType::Unsigned) return static_cast<double>(code);
    if (type == GraphicsSampleType::Signed) return static_cast<double>(signedNumber(code, bits));
    if (bits == 64U)
    {
        double value = 0.0;
        std::memcpy(&value, &code, sizeof(value));
        return value;
    }
    if (bits == 32U)
    {
        const auto word = static_cast<std::uint32_t>(code);
        float value = 0.0F;
        std::memcpy(&value, &word, sizeof(value));
        return static_cast<double>(value);
    }
    const auto exponent = static_cast<int>(code >> 10U & 0x1FU);
    const auto fraction = static_cast<double>(code & 0x3FFU);
    const double magnitude = exponent == 0 ? std::ldexp(fraction, -24)
        : exponent != 31                   ? std::ldexp(fraction + 1024.0, exponent - 25)
        : fraction == 0.0                  ? std::numeric_limits<double>::infinity()
                                           : std::numeric_limits<double>::quiet_NaN();
    return (code >> 15U & 1U) != 0U ? -magnitude : magnitude;
}

/** Samples that are ordinary numbers of the computer at a fixed distance. */
template <typename T>
struct WordSamples
{
    const std::uint8_t* first;
    std::ptrdiff_t rowStep;
    std::ptrdiff_t columnStep;

    [[nodiscard]] double operator()(const int column, const int row) const noexcept
    {
        T value;
        std::memcpy(&value, first + row * rowStep + column * columnStep, sizeof(value));
        return static_cast<double>(value);
    }
};

/** Eight bytes around a bit, without leaving the readable bytes. The part has at least eight of them. */
struct LoadedBits
{
    std::uint64_t word;
    /** Where the bit is in the word. */
    unsigned shift;

    LoadedBits(const std::uint8_t* bytes, const std::int64_t lastLoad, const std::int64_t bit) noexcept
    {
        const std::int64_t byte = bit >> 3;
        const std::int64_t load = byte < lastLoad ? byte : lastLoad;
        std::memcpy(&word, bytes + load, sizeof(word));
        shift = static_cast<unsigned>(bit - load * 8);
    }
};

[[nodiscard]] inline std::uint64_t bitsAt(const std::uint8_t* bytes, const std::int64_t lastLoad,
                                          const std::int64_t bit, const std::uint64_t mask) noexcept
{
    const LoadedBits loaded(bytes, lastLoad, bit);
    return loaded.word >> loaded.shift & mask;
}

/** Unsigned samples of up to 32 bits that begin at any bit, at a fixed distance. */
struct BitSamples
{
    const std::uint8_t* bytes;
    std::int64_t lastLoad;
    std::int64_t firstBit;
    std::int64_t rowStep;
    std::int64_t columnStep;
    std::uint64_t mask;

    [[nodiscard]] double operator()(const int column, const int row) const noexcept
    {
        // A signed number of at most 32 bits becomes a double in one instruction.
        return static_cast<double>(static_cast<std::int64_t>(
            bitsAt(bytes, lastLoad, firstBit + row * rowStep + column * columnStep, mask)));
    }
};

/**
 * Unsigned samples of up to 32 bits in groups of columns, or shared by several pixels. Every count is a power of two,
 * because a division for each sample is slow.
 */
struct GroupSamples
{
    const std::uint8_t* bytes;
    std::int64_t lastLoad;
    std::int64_t firstBit;
    std::int64_t rowStep;
    std::int64_t groupStep;
    const GraphicsBitRange* ranges;
    std::uint64_t mask;
    unsigned rowShift;
    unsigned columnShift;
    /** From the pixel to the group. */
    unsigned groupShift;
    unsigned lastInGroup;

    [[nodiscard]] double operator()(const int column, const int row) const noexcept
    {
        const auto& range = ranges[static_cast<unsigned>(column) >> columnShift & lastInGroup];
        const std::int64_t group = firstBit + (row >> rowShift) * rowStep + (column >> groupShift) * groupStep;
        return static_cast<double>(static_cast<std::int64_t>(bitsAt(bytes, lastLoad, group + range.firstBit, mask)));
    }
};

/** Unsigned samples of up to 32 bits in two ranges, one for each pixel. One load of eight bytes covers a group. */
struct SplitSamples
{
    const std::uint8_t* bytes;
    std::int64_t lastLoad;
    std::int64_t firstBit;
    std::int64_t rowStep;
    std::int64_t groupStep;
    const GraphicsBitRange* ranges;
    std::uint64_t lowMask;
    std::uint64_t highMask;
    unsigned lowBits;
    unsigned groupShift;
    unsigned lastInGroup;

    [[nodiscard]] double operator()(const int column, const int row) const noexcept
    {
        const LoadedBits group(bytes, lastLoad, firstBit + row * rowStep + (column >> groupShift) * groupStep);
        const auto* range = ranges + std::size_t{static_cast<unsigned>(column) & lastInGroup} * 2U;
        const std::uint64_t low = group.word >> (group.shift + range[0].firstBit) & lowMask;
        const std::uint64_t high = group.word >> (group.shift + range[1].firstBit) & highMask;
        return static_cast<double>(static_cast<std::int64_t>(low | high << lowBits));
    }
};
} // namespace graphics_channel_detail

class GraphicsChannelReader;
namespace graphics_frame_detail
{
/** Opens a channel of a component. A channel that the producer declared is read in place, so nothing is allocated. */
[[nodiscard]] inline GraphicsChannelReader readChannel(const GraphicsSampleComponent& component, std::size_t channel);
} // namespace graphics_frame_detail

/** Samples in memory that already are numbers of type T. Valid while the reader exists. */
template <typename T>
struct GraphicsChannelView
{
    const T* data = nullptr;
    /** Distances in elements; the distance between rows is negative for an image stored from the bottom up. */
    std::ptrdiff_t columnStep = 0;
    std::ptrdiff_t rowStep = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] const T& operator()(const int column, const int row) const noexcept
    {
        return data[row * rowStep + column * columnStep];
    }
};

/** Whether GraphicsChannelReader::readRow may round or limit values that the output type cannot hold. */
enum class GraphicsSampleConversion : std::uint8_t
{
    Exact,
    AllowLoss
};

/**
 * @brief The values of one channel.
 *
 * Coordinates are pixels of the component, also for a channel whose samples are shared by several pixels.
 *
 * A reader keeps the memory of the component, and with it the memory of the frame. Use it within one operation and do
 * not store it.
 */
class GraphicsChannelReader final
{
public:
    GraphicsChannelReader() noexcept = default;

    /** `layout` describes the channels of `component`; usually it is graphicsChannelLayout(component.layout). */
    GraphicsChannelReader(const GraphicsSampleComponent& component, const GraphicsChannelLayout& layout,
                          const std::size_t channel)
    {
        if (channel < layout.channels.size() && layout.channels[channel].position)
            openChannel(component, layout.width, layout.height, layout.channels[channel]);
        else if (layout.problem != nullptr) m_problem = layout.problem;
        else m_problem = channel < layout.channels.size() ? kNoPosition : kNoChannel;
    }

    /** Whether the channel can be read. */
    [[nodiscard]] explicit operator bool() const noexcept { return m_problem == nullptr; }
    /** Why the channel cannot be read, or null. */
    [[nodiscard]] const char* problem() const noexcept { return m_problem; }

    [[nodiscard]] int width() const noexcept { return m_width; }
    [[nodiscard]] int height() const noexcept { return m_height; }
    [[nodiscard]] const GraphicsChannel& channel() const noexcept { return m_channel; }

    /** Whether every sample of this channel can be read from the bytes of the part. A shortened transfer can end earlier. */
    [[nodiscard]] bool isComplete() const noexcept { return m_complete; }

    /**
     * The stored value. Nothing for a pixel outside the component or a sample beyond the received bytes.
     *
     * For an integer of more than 53 bits it is the nearest `double`; exactValue() has the integer itself.
     */
    [[nodiscard]] std::optional<double> value(const int column, const int row) const noexcept
    {
        if (column < 0 || row < 0 || column >= m_width || row >= m_height) return std::nullopt;
        if (m_word != Word::None) return wordValue(column, row);
        std::uint64_t code = 0U;
        if (!read(column, row, code)) return std::nullopt;
        return graphics_channel_detail::number(code, m_channel.type, m_channel.bits);
    }

    /** Like value(), without rounding. */
    [[nodiscard]] std::optional<GraphicsNumber> exactValue(const int column, const int row) const noexcept
    {
        if (!hasWideIntegers())
        {
            const auto stored = value(column, row);
            return stored ? std::optional<GraphicsNumber>(*stored) : std::nullopt;
        }
        std::uint64_t code = 0U;
        if (column < 0 || row < 0 || column >= m_width || row >= m_height || !wideCode(column, row, code))
            return std::nullopt;
        if (m_channel.type == GraphicsSampleType::Unsigned) return GraphicsNumber(code);
        return GraphicsNumber(graphics_channel_detail::signedNumber(code, m_channel.bits));
    }

    /** Whether the samples are integers of more than 53 bits, so that value() and visit() can round them. */
    [[nodiscard]] bool hasWideIntegers() const noexcept
    {
        return m_problem == nullptr && m_channel.type != GraphicsSampleType::Float && m_channel.bits > 53U;
    }

    /**
     * Reads `count` values of a row into `output`. Returns false, and leaves the output unspecified, if the pixels are
     * outside the component, if T cannot hold every value of the channel and `conversion` is Exact, or if an integer
     * output meets a missing sample. A missing sample is NaN in a floating-point output.
     *
     * With AllowLoss, an integer output is limited to its range. Floating-point samples are never read as integers.
     */
    template <typename T>
    [[nodiscard]] bool readRow(const int row, const int firstColumn, T* const output, const int count,
                               const GraphicsSampleConversion conversion = GraphicsSampleConversion::Exact) const
    {
        static_assert(std::is_arithmetic_v<T> && !std::is_same_v<std::remove_cv_t<T>, bool>, "samples are numbers");
        if (row < 0 || row >= m_height || firstColumn < 0 || count < 0 || count > m_width - firstColumn) return false;
        if constexpr (std::is_integral_v<T>)
            if (m_channel.type == GraphicsSampleType::Float) return false;
        const bool exact = holds<T>();
        if (!exact && conversion == GraphicsSampleConversion::Exact) return false;
        if (matches<T>() && m_columnStepBits == std::int64_t{sizeof(T)} * 8)
        {
            if (count != 0)
                std::memcpy(output, wordAt(row) + firstColumn * std::ptrdiff_t{sizeof(T)}, std::size_t(count) * sizeof(T));
            return true;
        }
        bool present = true;
        if constexpr (std::is_integral_v<T>)
        {
            if (hasWideIntegers())
            {
                for (int i = 0; i < count; ++i)
                {
                    std::uint64_t code = 0U;
                    if (!wideCode(firstColumn + i, row, code)) present = false;
                    else if (m_channel.type == GraphicsSampleType::Unsigned) output[i] = limited<T>(code);
                    else output[i] = limited<T>(graphics_channel_detail::signedNumber(code, m_channel.bits));
                }
                return present;
            }
        }
        visit([&](const auto& samples) {
            for (int i = 0; i < count; ++i)
            {
                const double value = samples(firstColumn + i, row);
                if constexpr (std::is_floating_point_v<T>) output[i] = static_cast<T>(value);
                else if (value != value) present = false;
                else if (exact) output[i] = static_cast<T>(value);
                else output[i] = limited<T>(value);
            }
        });
        return present;
    }

    /** The samples themselves, if the memory already holds aligned numbers of type T for every pixel. */
    template <typename T>
    [[nodiscard]] std::optional<GraphicsChannelView<T>> view() const noexcept
    {
        constexpr auto kBits = std::int64_t{sizeof(T)} * 8;
        if (!matches<T>() || m_columnStepBits % kBits != 0 || m_rowStepBits % kBits != 0
            || reinterpret_cast<std::uintptr_t>(wordAt(0)) % alignof(T) != 0U)
            return std::nullopt;
        return GraphicsChannelView<T>{reinterpret_cast<const T*>(wordAt(0)),
                                      static_cast<std::ptrdiff_t>(m_columnStepBits / kBits),
                                      static_cast<std::ptrdiff_t>(m_rowStepBits / kBits), m_width, m_height};
    }

    /**
     * @brief Calls `body` once with a function `samples(column, row)` that returns the value as a double.
     *
     * For loops over many samples: the format is examined once, and `body` is compiled for each kind of storage. The
     * coordinates must be inside the component. A missing sample is NaN, and an integer of more than 53 bits is the
     * nearest `double`. `body` is not called if the channel cannot be read. Do not keep `samples`.
     */
    template <typename Body>
    void visit(Body&& body) const
    {
        using namespace graphics_channel_detail;
        if (m_problem != nullptr) return;
        if (visitWords<std::uint8_t, std::uint16_t, std::int8_t, std::int16_t, std::int32_t, float, double>(body)) return;
        const auto lastLoad = static_cast<std::int64_t>(m_bytes.size()) - 8;
        if (m_loop == Loop::Bits)
        {
            body(BitSamples{m_bytes.data(), lastLoad, m_firstBit, m_rowStepBits, m_columnStepBits,
                            (std::uint64_t{1U} << m_channel.bits) - 1U});
        }
        else if (m_loop == Loop::Groups)
        {
            const auto& position = *m_channel.position;
            const unsigned columnShift = shiftOf(m_channel.columnsPerSample);
            body(GroupSamples{m_bytes.data(), lastLoad, static_cast<std::int64_t>(position.firstBit), m_rowStepBits,
                              static_cast<std::int64_t>(position.groupStepBits), ranges(),
                              (std::uint64_t{1U} << m_channel.bits) - 1U, shiftOf(m_channel.rowsPerSample), columnShift,
                              columnShift + shiftOf(position.groupColumns), position.groupColumns - 1U});
        }
        else if (m_loop == Loop::Split)
        {
            const auto& position = *m_channel.position;
            const auto* const ranges = this->ranges();
            body(SplitSamples{m_bytes.data(), lastLoad, static_cast<std::int64_t>(position.firstBit), m_rowStepBits,
                              static_cast<std::int64_t>(position.groupStepBits), ranges,
                              (std::uint64_t{1U} << ranges[0].bits) - 1U, (std::uint64_t{1U} << ranges[1].bits) - 1U,
                              ranges[0].bits, shiftOf(position.groupColumns), position.groupColumns - 1U});
        }
        else
        {
            body([this](const int column, const int row) noexcept {
                return value(column, row).value_or(std::numeric_limits<double>::quiet_NaN());
            });
        }
    }

private:
    friend class GraphicsFrame;
    friend GraphicsChannelReader graphics_frame_detail::readChannel(const GraphicsSampleComponent&, std::size_t);

    static constexpr const char* kNoChannel = "the component has no such channel";
    static constexpr const char* kNoPosition = "the position of the samples is not described";

    explicit GraphicsChannelReader(const char* const problem) noexcept
        : m_problem(problem)
    {
    }

    static constexpr std::uint64_t kMaximumSize = static_cast<std::uint64_t>((std::numeric_limits<int>::max)());
    /** Leaves room to add a few positions without an overflow. */
    static constexpr std::int64_t kMaximumBit = (std::numeric_limits<std::int64_t>::max)() / 8;

    /** How visit() reads samples that are not ordinary numbers of the computer. */
    enum class Loop : std::uint8_t
    {
        Any,
        Bits,
        Groups,
        Split
    };

    /** The kinds of ordinary numbers that value() reads directly. */
    enum class Word : std::uint8_t
    {
        None,
        Unsigned8,
        Unsigned16,
        Unsigned32,
        Unsigned64,
        Signed8,
        Signed16,
        Signed32,
        Signed64,
        Float32,
        Float64
    };

    [[nodiscard]] static bool isPowerOfTwo(const std::uint32_t value) noexcept { return (value & (value - 1U)) == 0U; }
    [[nodiscard]] static unsigned shiftOf(const std::uint32_t powerOfTwo) noexcept
    {
        unsigned shift = 0U;
        while (powerOfTwo >> shift > 1U) ++shift;
        return shift;
    }

    /** Calls `body` if the samples are of one of these types. */
    template <typename... T, typename Body>
    [[nodiscard]] bool visitWords(Body& body) const
    {
        const auto tryType = [&](auto zero) {
            using Word = decltype(zero);
            if (!matches<Word>()) return false;
            body(graphics_channel_detail::WordSamples<Word>{wordAt(0), static_cast<std::ptrdiff_t>(m_rowStepBits / 8),
                                                            static_cast<std::ptrdiff_t>(m_columnStepBits / 8)});
            return true;
        };
        return (tryType(T{}) || ...);
    }

    /** Whether each sample is a number of type T of this computer, one per pixel, and present. */
    template <typename T>
    [[nodiscard]] bool matches() const noexcept
    {
        constexpr auto kType = std::is_floating_point_v<T> ? GraphicsSampleType::Float
            : std::is_signed_v<T>                          ? GraphicsSampleType::Signed
                                                           : GraphicsSampleType::Unsigned;
        return m_words && m_channel.type == kType && m_channel.bits == sizeof(T) * 8U;
    }

    /** Whether T holds every value that the channel can have. */
    template <typename T>
    [[nodiscard]] bool holds() const noexcept
    {
        const int bits = m_channel.bits;
        if (m_channel.type == GraphicsSampleType::Float)
            return std::is_floating_point_v<T> && bits <= static_cast<int>(sizeof(T) * 8U);
        const bool negative = m_channel.type == GraphicsSampleType::Signed;
        if (negative && !std::numeric_limits<T>::is_signed) return false;
        return bits - (negative ? 1 : 0) <= std::numeric_limits<T>::digits;
    }

    template <typename T>
    [[nodiscard]] static T limited(const double value) noexcept
    {
        if (value <= static_cast<double>((std::numeric_limits<T>::min)())) return (std::numeric_limits<T>::min)();
        if (value >= static_cast<double>((std::numeric_limits<T>::max)())) return (std::numeric_limits<T>::max)();
        return static_cast<T>(value);
    }

    template <typename T>
    [[nodiscard]] static T limited(const std::uint64_t value) noexcept
    {
        constexpr T kMaximum = (std::numeric_limits<T>::max)();
        return value > static_cast<std::uint64_t>(kMaximum) ? kMaximum : static_cast<T>(value);
    }

    template <typename T>
    [[nodiscard]] static T limited(const std::int64_t value) noexcept
    {
        if (value >= 0) return limited<T>(static_cast<std::uint64_t>(value));
        if constexpr (std::is_signed_v<T>)
            if (value >= static_cast<std::int64_t>((std::numeric_limits<T>::min)())) return static_cast<T>(value);
        return (std::numeric_limits<T>::min)();
    }

    /** The bits of an integer of more than 53 bits. Returns false for a missing sample. */
    [[nodiscard]] bool wideCode(const int column, const int row, std::uint64_t& code) const noexcept
    {
        if (m_word == Word::None) return read(column, row, code);
        std::memcpy(&code, m_firstWord + row * m_rowStepBytes + column * m_columnStepBytes, sizeof(code));
        return true;
    }

    /** The value of a sample that is an ordinary number of this computer. */
    [[nodiscard]] double wordValue(const int column, const int row) const noexcept
    {
        const auto* const bytes = m_firstWord + row * m_rowStepBytes + column * m_columnStepBytes;
        const auto load = [bytes](auto word) noexcept {
            std::memcpy(&word, bytes, sizeof(word));
            return static_cast<double>(word);
        };
        switch (m_word)
        {
        case Word::Unsigned8: return load(std::uint8_t{});
        case Word::Unsigned16: return load(std::uint16_t{});
        case Word::Unsigned32: return load(std::uint32_t{});
        case Word::Unsigned64: return load(std::uint64_t{});
        case Word::Signed8: return load(std::int8_t{});
        case Word::Signed16: return load(std::int16_t{});
        case Word::Signed32: return load(std::int32_t{});
        case Word::Signed64: return load(std::int64_t{});
        case Word::Float32: return load(float{});
        default: return load(double{});
        }
    }

    [[nodiscard]] const std::uint8_t* wordAt(const int row) const noexcept
    {
        return m_bytes.data() + static_cast<std::ptrdiff_t>(m_firstBit / 8 + row * (m_rowStepBits / 8));
    }

    void openChannel(const GraphicsSampleComponent& component, const std::uint64_t width, const std::uint64_t height,
                     const GraphicsChannel& channel)
    {
        m_channel = channel;
        m_problem = m_channel.position ? open(component, width, height) : kNoPosition;
        if (m_problem != nullptr) m_width = m_height = 0;
    }

    [[nodiscard]] const char* open(const GraphicsSampleComponent& component, const std::uint64_t width,
                                   const std::uint64_t height)
    {
        using ByteOrder = GraphicsSampleByteOrder;
        const auto& position = *m_channel.position;
        if (width == 0U || height == 0U || width > kMaximumSize || height > kMaximumSize)
            return "the size of the component is not supported";
        if (position.part >= component.partBytes.size()) return "the part of the channel is missing";
        m_bytes = component.partBytes[position.part];
        if (m_bytes.size() > static_cast<std::size_t>(kMaximumBit / 8)) return "the part is too large";

        if (const char* const problem = graphics_frame_detail::channelProblem(m_channel, position)) return problem;
        m_wholeSample = {0U, m_channel.bits};
        m_rangesPerSample = rangeCount() / position.groupColumns;
        const bool most = position.bitOrder == GraphicsSampleBitOrder::MostSignificantFirst;
        const unsigned word = position.wordBits;
        m_swap = word != 8U && position.byteOrder == ByteOrder::BigEndian ? word / 8U - 1U : 0U;

        m_width = static_cast<int>(width);
        m_height = static_cast<int>(height);
        // Rows that continue in the middle of a group are one long row.
        const bool continuous = position.continuousRows;
        m_rowStepBits = continuous ? 0 : position.rowStepBits;
        const auto lastRow = continuous ? std::int64_t{0} : static_cast<std::int64_t>((height - 1U) / m_channel.rowsPerSample);
        const auto lastColumn = ((continuous ? width * height : width) - 1U) / m_channel.columnsPerSample;
        const std::uint64_t lastGroup = lastColumn / position.groupColumns;
        const auto within = [](const std::uint64_t count, const std::uint64_t step) {
            return count == 0U || step <= static_cast<std::uint64_t>(kMaximumBit) / count;
        };
        const std::uint64_t rowDistance = m_rowStepBits < 0 ? std::uint64_t{0U} - static_cast<std::uint64_t>(m_rowStepBits)
                                                            : static_cast<std::uint64_t>(m_rowStepBits);
        if (position.firstBit > static_cast<std::uint64_t>(kMaximumBit) || !within(lastGroup, position.groupStepBits)
            || !within(static_cast<std::uint64_t>(lastRow), rowDistance))
            return "the samples are too far apart";

        m_complete = completeSamples();

        m_firstBit = static_cast<std::int64_t>(position.firstBit) + ranges()[0].firstBit;
        m_columnStepBits = static_cast<std::int64_t>(position.groupStepBits / position.groupColumns);
        const std::int64_t rows = lastRow * m_rowStepBits;
        const std::int64_t firstGroup = static_cast<std::int64_t>(position.firstBit) + (rows < 0 ? rows : 0);
        chooseLoop(most, firstGroup >= 0);
        return nullptr;
    }

    /** The ranges of the columns of a group. Ordinary samples have one that the layout does not list. */
    [[nodiscard]] const GraphicsBitRange* ranges() const noexcept
    {
        const auto& listed = m_channel.position->bitRanges;
        return listed.empty() ? &m_wholeSample : listed.data();
    }
    [[nodiscard]] std::size_t rangeCount() const noexcept
    {
        const std::size_t listed = m_channel.position->bitRanges.size();
        return listed == 0U ? 1U : listed;
    }

    /** Whether the samples have one range each and the same distance everywhere, also across groups of columns. */
    [[nodiscard]] bool isEven() const noexcept
    {
        const auto& position = *m_channel.position;
        if (m_rangesPerSample != 1U || m_channel.columnsPerSample != 1U || m_channel.rowsPerSample != 1U
            || position.groupStepBits % position.groupColumns != 0U)
            return false;
        const std::uint64_t step = position.groupStepBits / position.groupColumns;
        for (std::size_t i = 1U; i < rangeCount(); ++i)
            if (ranges()[i].firstBit != ranges()[0].firstBit + i * step) return false;
        return true;
    }

    /** Whether SplitSamples can read them: one for each pixel, two sizes for all columns, and a group in one load. */
    [[nodiscard]] bool isSplit() const noexcept
    {
        constexpr std::uint64_t kLoadedBits = 57U; // Eight bytes from the byte of any bit.
        const auto* const ranges = this->ranges();
        if (m_rangesPerSample != 2U || m_channel.columnsPerSample != 1U || m_channel.rowsPerSample != 1U) return false;
        for (std::size_t i = 0U; i < rangeCount(); ++i)
        {
            const std::uint64_t end = std::uint64_t{ranges[i].firstBit} + ranges[i].bits;
            if (ranges[i].bits != ranges[i % 2U].bits || end > kLoadedBits) return false;
        }
        return true;
    }

    void chooseLoop(const bool mostSignificantFirst, const bool groupsBeginInside) noexcept
    {
        if (!m_complete || mostSignificantFirst || m_channel.position->continuousRows) return;
        const unsigned bits = m_channel.bits;
        const bool even = isEven();
        const bool little = graphics_channel_detail::littleEndianHost();
        const std::size_t nativeSwap = little ? 0U : bits / 8U - 1U;
        m_words = even && (bits == 8U || bits == 16U || bits == 32U || bits == 64U) && m_swap == nativeSwap
            && m_firstBit % 8 == 0 && m_rowStepBits % 8 == 0 && m_columnStepBits % 8 == 0;
        chooseWord();
        if (!little || m_swap != 0U || m_channel.type != GraphicsSampleType::Unsigned || bits > 32U) return;
        if (m_bytes.size() < 8U) return;
        if (even) m_loop = Loop::Bits;
        else if (isPowerOfTwo(m_channel.columnsPerSample) && isPowerOfTwo(m_channel.rowsPerSample)
                 && isPowerOfTwo(m_channel.position->groupColumns)
                 && std::uint64_t{m_channel.columnsPerSample} * m_channel.position->groupColumns <= kMaximumSize)
        {
            if (m_rangesPerSample == 1U) m_loop = Loop::Groups;
            else if (groupsBeginInside && isSplit()) m_loop = Loop::Split;
        }
    }

    void chooseWord() noexcept
    {
        m_word = matches<std::uint8_t>() ? Word::Unsigned8
            : matches<std::uint16_t>()   ? Word::Unsigned16
            : matches<std::uint32_t>()   ? Word::Unsigned32
            : matches<std::uint64_t>()   ? Word::Unsigned64
            : matches<std::int8_t>()     ? Word::Signed8
            : matches<std::int16_t>()    ? Word::Signed16
            : matches<std::int32_t>()    ? Word::Signed32
            : matches<std::int64_t>()    ? Word::Signed64
            : matches<float>()           ? Word::Float32
            : matches<double>()          ? Word::Float64
                                         : Word::None;
        if (m_word == Word::None) return;
        m_firstWord = wordAt(0);
        m_rowStepBytes = static_cast<std::ptrdiff_t>(m_rowStepBits / 8);
        m_columnStepBytes = static_cast<std::ptrdiff_t>(m_columnStepBits / 8);
    }

    /** Then the words, whose bytes can be in the other order, are counted from the start of their row. */
    [[nodiscard]] bool rowsBeginAtBytes() const noexcept { return m_rowStepBits % 8 == 0; }

    /** The floor of a divided by a positive b, also for negative a. */
    [[nodiscard]] static std::int64_t floorDiv(const std::int64_t a, const std::int64_t b) noexcept
    {
        const std::int64_t quotient = a / b;
        return a % b != 0 && a < 0 ? quotient - 1 : quotient;
    }

    [[nodiscard]] static std::uint64_t gcd(std::uint64_t a, std::uint64_t b) noexcept
    {
        while (b != 0U)
        {
            const std::uint64_t next = a % b;
            a = b;
            b = next;
        }
        return a;
    }

    /** A byte interval [low, high] mapped by the byte order of big-endian words inside each word block. */
    void mappedByteInterval(const std::int64_t low, const std::int64_t high, const std::int64_t mask,
                            std::int64_t& mappedMin, std::int64_t& mappedMax) const noexcept
    {
        if (mask == 0)
        {
            mappedMin = low;
            mappedMax = high;
            return;
        }
        const std::int64_t blockLow = low - (low & mask);
        const std::int64_t blockHigh = high - (high & mask);
        if (blockLow == blockHigh)
        {
            mappedMin = blockLow + (mask - (high & mask));
            mappedMax = blockLow + (mask - (low & mask));
        }
        else
        {
            mappedMin = blockLow;
            mappedMax = blockHigh + mask;
        }
    }

    [[nodiscard]] std::int64_t maxRangeEnd(const std::int64_t rangeCount) const noexcept
    {
        std::int64_t end = 0;
        for (std::int64_t i = 0; i < rangeCount; ++i)
        {
            const auto& range = ranges()[i];
            const std::int64_t rangeEnd = static_cast<std::int64_t>(range.firstBit) + range.bits;
            end = rangeEnd > end ? rangeEnd : end;
        }
        return end;
    }

    [[nodiscard]] std::int64_t minRangeStart(const std::int64_t rangeCount) const noexcept
    {
        std::int64_t begin = (std::numeric_limits<std::int64_t>::max)();
        for (std::int64_t i = 0; i < rangeCount; ++i)
        {
            const auto first = static_cast<std::int64_t>(ranges()[i].firstBit);
            begin = first < begin ? first : begin;
        }
        return begin;
    }

    /** Whether every sample of the channel can be read from the bytes of the part. */
    [[nodiscard]] bool completeSamples() const noexcept
    {
        const auto& position = *m_channel.position;
        const std::int64_t groupColumns = static_cast<std::int64_t>(position.groupColumns);
        const std::int64_t pixels = position.continuousRows
            ? static_cast<std::int64_t>(m_width) * static_cast<std::int64_t>(m_height)
            : static_cast<std::int64_t>(m_width);
        const std::int64_t lastColumn = (pixels - 1) / static_cast<std::int64_t>(m_channel.columnsPerSample);
        const std::int64_t lastGroup = lastColumn / groupColumns;
        const std::int64_t lastSlotCount = lastColumn % groupColumns + 1;
        const std::int64_t lastRow = position.continuousRows ? 0
            : static_cast<std::int64_t>(m_height - 1) / static_cast<std::int64_t>(m_channel.rowsPerSample);
        const std::int64_t size = static_cast<std::int64_t>(m_bytes.size());
        const std::int64_t mask = static_cast<std::int64_t>(m_swap);
        const std::int64_t firstBit = static_cast<std::int64_t>(position.firstBit);
        const std::int64_t groupStep = static_cast<std::int64_t>(position.groupStepBits);
        const std::int64_t rangesPerSample = static_cast<std::int64_t>(m_rangesPerSample);

        if (rowsBeginAtBytes())
        {
            const std::int64_t wordBits = position.wordBits;
            std::int64_t minMapped = (std::numeric_limits<std::int64_t>::max)();
            std::int64_t maxMapped = (std::numeric_limits<std::int64_t>::min)();
            const auto accumulateGroup = [&](const std::int64_t group) noexcept {
                const std::int64_t base = firstBit + group * groupStep;
                const std::int64_t slotCount = group == lastGroup ? lastSlotCount : groupColumns;
                for (std::int64_t slot = 0; slot < slotCount; ++slot)
                    for (std::int64_t r = 0; r < rangesPerSample; ++r)
                    {
                        const auto& range = ranges()[slot * rangesPerSample + r];
                        const std::int64_t begin = base + static_cast<std::int64_t>(range.firstBit);
                        const std::int64_t end = begin + range.bits;
                        std::int64_t rangeMin = 0, rangeMax = 0;
                        mappedByteInterval(begin / 8, (end - 1) / 8, mask, rangeMin, rangeMax);
                        minMapped = rangeMin < minMapped ? rangeMin : minMapped;
                        maxMapped = rangeMax > maxMapped ? rangeMax : maxMapped;
                    }
            };
            if (mask == 0)
            {
                accumulateGroup(0);
                if (lastGroup > 0) accumulateGroup(lastGroup - 1);
                if (lastGroup > 0) accumulateGroup(lastGroup);
            }
            else
            {
                const std::uint64_t stepMod = position.groupStepBits % static_cast<std::uint64_t>(wordBits);
                const std::int64_t period = static_cast<std::int64_t>(
                    static_cast<std::uint64_t>(wordBits) / gcd(stepMod, static_cast<std::uint64_t>(wordBits)));
                if (lastGroup > 0)
                {
                    const std::int64_t firstCount = lastGroup < period ? lastGroup : period;
                    for (std::int64_t group = 0; group < firstCount; ++group) accumulateGroup(group);
                    const std::int64_t start = lastGroup > period ? lastGroup - period : 0;
                    for (std::int64_t group = start; group < lastGroup; ++group) accumulateGroup(group);
                }
                accumulateGroup(lastGroup);
            }
            const std::int64_t rowStepBytes = m_rowStepBits / 8;
            const std::int64_t minRowOffset = rowStepBytes >= 0 ? 0 : lastRow * rowStepBytes;
            const std::int64_t maxRowOffset = rowStepBytes >= 0 ? lastRow * rowStepBytes : 0;
            return minRowOffset + minMapped >= 0 && maxRowOffset + maxMapped < size;
        }

        // Rows do not begin at a byte, so the part is one bit stream and word swaps act on its byte indices.
        const std::int64_t groupZeroSlots = lastGroup == 0 ? lastSlotCount : groupColumns;
        const std::int64_t minUsedStart = minRangeStart(groupZeroSlots * rangesPerSample);
        const std::int64_t maxFullEnd = maxRangeEnd(groupColumns * rangesPerSample);
        const std::int64_t maxPartEnd = maxRangeEnd(lastSlotCount * rangesPerSample);
        std::int64_t maxGroupEnd = lastGroup * groupStep + maxPartEnd;
        if (lastGroup > 0)
        {
            const std::int64_t fullEnd = (lastGroup - 1) * groupStep + maxFullEnd;
            maxGroupEnd = fullEnd > maxGroupEnd ? fullEnd : maxGroupEnd;
        }
        const std::int64_t lastRowBit = lastRow * m_rowStepBits;
        const std::int64_t minBegin = firstBit + (lastRowBit < 0 ? lastRowBit : 0) + minUsedStart;
        if (minBegin < 0) return false;
        const std::int64_t maxEnd = firstBit + (lastRowBit > 0 ? lastRowBit : 0) + maxGroupEnd;
        if (mask == 0) return (maxEnd - 1) / 8 < size;

        const std::int64_t blockBytes = position.wordBits / 8;
        const std::int64_t allStart = minRangeStart(groupColumns * rangesPerSample);
        const std::int64_t allEnd = maxRangeEnd(groupColumns * rangesPerSample);
        const auto mappedBlock = [&](const std::int64_t block, std::int64_t& blockMin,
                                     std::int64_t& blockMax) noexcept -> bool {
            const std::int64_t blockFirstByte = block * blockBytes;
            const std::int64_t blockLastByte = blockFirstByte + blockBytes - 1;
            const std::int64_t blockStartBit = blockFirstByte * 8;
            const std::int64_t blockEndBit = blockStartBit + position.wordBits;
            const std::int64_t rowStep = m_rowStepBits;
            int64_t lowerRow = 0, upperRow = lastRow;
            const std::int64_t upperOffset = blockEndBit - firstBit - minUsedStart;
            const std::int64_t lowerOffset = blockStartBit - firstBit - maxGroupEnd;
            if (rowStep > 0)
            {
                const int64_t low = floorDiv(lowerOffset, rowStep) + 1;
                const int64_t high = floorDiv(upperOffset - 1, rowStep);
                lowerRow = low > 0 ? low : 0;
                upperRow = high < lastRow ? high : lastRow;
            }
            else
            {
                const int64_t step = -rowStep;
                const int64_t low = floorDiv(-upperOffset, step) + 1;
                const int64_t high = floorDiv(-lowerOffset - 1, step);
                lowerRow = low > 0 ? low : 0;
                upperRow = high < lastRow ? high : lastRow;
            }
            bool found = false;
            const int64_t groupStepBits = groupStep;
            for (int64_t row = lowerRow; row <= upperRow; ++row)
            {
                const std::int64_t rowBase = firstBit + row * rowStep;
                int64_t firstGroup = 0;
                int64_t lastUsedGroup = groupStepBits == 0 ? 0 : lastGroup;
                if (groupStepBits != 0)
                {
                    const int64_t low = floorDiv(blockStartBit - allEnd - rowBase, groupStepBits) + 1;
                    const int64_t high = floorDiv(blockEndBit - allStart - rowBase - 1, groupStepBits);
                    firstGroup = low > 0 ? low : 0;
                    lastUsedGroup = high < lastGroup ? high : lastGroup;
                }
                for (int64_t group = firstGroup; group <= lastUsedGroup; ++group)
                {
                    const std::int64_t slotCount = groupStepBits == 0
                        ? (lastGroup > 0 ? groupColumns : lastSlotCount)
                        : group == lastGroup ? lastSlotCount : groupColumns;
                    const std::int64_t base = rowBase + group * groupStepBits;
                    for (int64_t slot = 0; slot < slotCount; ++slot)
                        for (int64_t r = 0; r < rangesPerSample; ++r)
                        {
                            const auto& range = ranges()[slot * rangesPerSample + r];
                            const std::int64_t begin = base + static_cast<std::int64_t>(range.firstBit);
                            if (begin < 0) continue;
                            const std::int64_t end = begin + range.bits;
                            const std::int64_t byteLow = begin / 8;
                            const std::int64_t byteHigh = (end - 1) / 8;
                            const std::int64_t low = byteLow > blockFirstByte ? byteLow : blockFirstByte;
                            const std::int64_t high = byteHigh < blockLastByte ? byteHigh : blockLastByte;
                            if (low > high) continue;
                            std::int64_t rangeMin = 0, rangeMax = 0;
                            mappedByteInterval(low, high, mask, rangeMin, rangeMax);
                            if (!found)
                            {
                                blockMin = rangeMin;
                                blockMax = rangeMax;
                                found = true;
                            }
                            else
                            {
                                blockMin = rangeMin < blockMin ? rangeMin : blockMin;
                                blockMax = rangeMax > blockMax ? rangeMax : blockMax;
                            }
                        }
                }
            }
            return found;
        };
        const std::int64_t minByte = minBegin / 8;
        const std::int64_t maxByte = (maxEnd - 1) / 8;
        const std::int64_t minBlock = minByte / blockBytes;
        const std::int64_t maxBlock = maxByte / blockBytes;
        std::int64_t minBlockMin = 0, minBlockMax = 0;
        if (!mappedBlock(minBlock, minBlockMin, minBlockMax)) return false;
        if (maxBlock == minBlock) return minBlockMax < size;
        std::int64_t maxBlockMin = 0, maxBlockMax = 0;
        if (!mappedBlock(maxBlock, maxBlockMin, maxBlockMax)) return false;
        return maxBlockMax < size;
    }

    /** Collects the bits of one sample. Returns false if one of them is beyond the readable bytes. */
    [[nodiscard]] bool read(const int column, const int row, std::uint64_t& code) const noexcept
    {
        const auto& position = *m_channel.position;
        const std::uint64_t pixel = position.continuousRows
            ? static_cast<std::uint64_t>(row) * static_cast<std::uint64_t>(m_width) + static_cast<std::uint64_t>(column)
            : static_cast<std::uint64_t>(column);
        const std::uint64_t index = pixel / m_channel.columnsPerSample;
        const std::int64_t rowBit = static_cast<std::int64_t>(static_cast<std::uint32_t>(row) / m_channel.rowsPerSample) * m_rowStepBits;
        const std::int64_t rowByte = rowsBeginAtBytes() ? rowBit / 8 : 0;
        const std::int64_t first = static_cast<std::int64_t>(position.firstBit) + (rowBit - rowByte * 8)
            + static_cast<std::int64_t>(index / position.groupColumns * position.groupStepBits);
        const auto* range = ranges() + static_cast<std::size_t>(index % position.groupColumns) * m_rangesPerSample;
        const bool most = position.bitOrder == GraphicsSampleBitOrder::MostSignificantFirst;
        code = 0U;
        unsigned done = 0U;
        for (std::size_t i = 0U; i < m_rangesPerSample; ++i, ++range)
        {
            const std::int64_t begin = first + range->firstBit;
            if (begin < 0) return false;
            std::uint64_t part = 0U;
            for (unsigned taken = 0U; taken < range->bits;)
            {
                const auto bit = static_cast<std::uint64_t>(begin) + taken;
                const auto byte = rowByte + static_cast<std::int64_t>(bit / 8U ^ m_swap);
                if (byte < 0 || byte >= static_cast<std::int64_t>(m_bytes.size())) return false;
                const auto offset = static_cast<unsigned>(bit % 8U);
                const unsigned left = range->bits - taken;
                const unsigned count = left < 8U - offset ? left : 8U - offset;
                const unsigned value = m_bytes[static_cast<std::size_t>(byte)];
                if (most) part = part << count | graphics_channel_detail::lowBits(value >> (8U - offset - count), count);
                else part |= graphics_channel_detail::lowBits(value >> offset, count) << taken;
                taken += count;
            }
            code |= part << done;
            done += range->bits;
        }
        return true;
    }

    GraphicsSpan<std::uint8_t> m_bytes;
    GraphicsChannel m_channel;
    const char* m_problem = "no channel was opened";
    std::int64_t m_firstBit = 0;
    std::int64_t m_rowStepBits = 0;
    std::int64_t m_columnStepBits = 0;
    GraphicsBitRange m_wholeSample{};
    std::size_t m_rangesPerSample = 0U;
    std::size_t m_swap = 0U;
    int m_width = 0;
    int m_height = 0;
    Loop m_loop = Loop::Any;
    Word m_word = Word::None;
    const std::uint8_t* m_firstWord = nullptr;
    std::ptrdiff_t m_rowStepBytes = 0;
    std::ptrdiff_t m_columnStepBytes = 0;
    /** Each pixel has its own byte-aligned number in the byte order of this computer. */
    bool m_words = false;
    bool m_complete = false;
};
