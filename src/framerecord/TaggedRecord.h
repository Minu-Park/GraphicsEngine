#pragma once

/**
 * @file TaggedRecord.h
 * @brief Numbered fields as bytes, for data between modules that were built at different times.
 *
 * A record is a sequence of fields. A field is a number, a size and its bytes: `u32 id`, `u32 size`, `size` bytes, all
 * little-endian. A field holds one of these:
 *  - a number: 8 bytes, a two's complement integer or an IEEE 754 double; a boolean and an enumerator are integers;
 *  - numbers: several doubles after each other;
 *  - a text: UTF-8 without a terminator;
 *  - a record.
 *
 * The rules that let a format grow:
 *  - Fields come in ascending order of their ids. Only the elements of a list repeat an id.
 *  - A reader skips an id that it does not know.
 *  - A missing field is zero, false, empty or not there, and a writer leaves out a field with that value. Data for
 *    which zero does not mean "unknown" is therefore an optional record.
 *  - An id never gets another meaning or type. New data gets a new id.
 *
 * One function describes a type for both directions. It calls the same members of a RecordWriter or a RecordReader in
 * ascending order of the ids:
 * @code
 * template <typename Io, typename Region>
 * void describe(Io& io, Region& region)
 * {
 *     io.value(1U, region.x);
 *     io.text(2U, region.name);
 * }
 * @endcode
 * Neither class throws for bad data. The first problem stops the work; problem() names it.
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "A tagged record is little-endian, and this code copies numbers as they are."
#endif

namespace TaggedRecord
{
using FieldId = std::uint32_t;

inline constexpr std::size_t kHeaderBytes = 8U;
/** The limit of a text for which a format sets none of its own. */
inline constexpr std::size_t kMaximumTextBytes = 65536U;

enum class Problem : std::uint8_t
{
    None,
    /** The bytes do not follow the rules above, or a number does not fit its type. */
    Damaged,
    /** A text or a list is longer than allowed. */
    TooLong,
    /** A text is not UTF-8. */
    NotUtf8
};

[[nodiscard]] inline bool isUtf8(const char* const text, const std::size_t size) noexcept
{
    const auto* const data = reinterpret_cast<const std::uint8_t*>(text);
    const auto continues = [&](const std::size_t at, const std::uint8_t low = 0x80U, const std::uint8_t high = 0xBFU) {
        return at < size && data[at] >= low && data[at] <= high;
    };
    std::size_t at = 0;
    while (at < size)
    {
        const std::uint8_t first = data[at];
        if (first < 0x80U) { ++at; continue; }
        if (first >= 0xC2U && first <= 0xDFU)
        {
            if (!continues(at + 1U)) return false;
            at += 2U;
        }
        else if (first >= 0xE0U && first <= 0xEFU)
        {
            // Overlong forms and the surrogates of UTF-16 are no characters.
            const std::uint8_t low = first == 0xE0U ? 0xA0U : 0x80U;
            const std::uint8_t high = first == 0xEDU ? 0x9FU : 0xBFU;
            if (!continues(at + 1U, low, high) || !continues(at + 2U)) return false;
            at += 3U;
        }
        else if (first >= 0xF0U && first <= 0xF4U)
        {
            const std::uint8_t low = first == 0xF0U ? 0x90U : 0x80U;
            const std::uint8_t high = first == 0xF4U ? 0x8FU : 0xBFU;
            if (!continues(at + 1U, low, high) || !continues(at + 2U) || !continues(at + 3U)) return false;
            at += 4U;
        }
        else return false;
    }
    return true;
}

namespace detail
{
/** The 8 bytes of a number. A double keeps its bits, so NaN and negative zero survive. */
template <typename Number>
[[nodiscard]] std::uint64_t bitsOf(const Number value) noexcept
{
    static_assert(std::is_arithmetic_v<Number> || std::is_enum_v<Number>);
    if constexpr (std::is_floating_point_v<Number>)
    {
        const double wide = static_cast<double>(value);
        std::uint64_t bits = 0;
        std::memcpy(&bits, &wide, sizeof(bits));
        return bits;
    }
    else if constexpr (std::is_enum_v<Number>) return bitsOf(static_cast<std::underlying_type_t<Number>>(value));
    else if constexpr (std::is_signed_v<Number>) return static_cast<std::uint64_t>(static_cast<std::int64_t>(value));
    else return static_cast<std::uint64_t>(value);
}

/** The number of these 8 bytes; false when it does not fit. */
template <typename Number>
[[nodiscard]] bool numberOf(const std::uint64_t bits, Number& value) noexcept
{
    if constexpr (std::is_floating_point_v<Number>)
    {
        static_assert(sizeof(Number) == sizeof(double), "A record keeps doubles.");
        std::memcpy(&value, &bits, sizeof(value));
        return true;
    }
    else if constexpr (std::is_enum_v<Number>)
    {
        std::underlying_type_t<Number> code{};
        if (!numberOf(bits, code)) return false;
        value = static_cast<Number>(code);
        return true;
    }
    else if constexpr (std::is_signed_v<Number>)
    {
        std::int64_t wide = 0;
        std::memcpy(&wide, &bits, sizeof(wide));
        value = static_cast<Number>(wide);
        return static_cast<std::int64_t>(value) == wide;
    }
    else
    {
        value = static_cast<Number>(bits);
        return static_cast<std::uint64_t>(value) == bits;
    }
}
} // namespace detail

/** @brief Appends fields to a byte vector. After a problem the vector has its former size. */
class RecordWriter
{
public:
    explicit RecordWriter(std::vector<std::uint8_t>& output) noexcept
        : m_output(output)
        , m_start(output.size())
    {
    }

    template <typename Number>
    void value(const FieldId id, const Number& number)
    {
        const std::uint64_t bits = detail::bitsOf(number);
        if (bits == 0U) return;
        header(id, sizeof(bits));
        append(&bits, sizeof(bits));
    }

    template <std::size_t Count>
    void values(const FieldId id, const std::array<double, Count>& numbers)
    {
        constexpr std::array<double, Count> zeros{};
        if (std::memcmp(numbers.data(), zeros.data(), sizeof(zeros)) == 0) return;
        header(id, sizeof(zeros));
        append(numbers.data(), sizeof(zeros));
    }

    void text(const FieldId id, const std::string& content, const std::size_t maximumBytes = kMaximumTextBytes)
    {
        if (content.empty()) return;
        if (content.size() > maximumBytes) return fail(Problem::TooLong);
        if (!isUtf8(content.data(), content.size())) return fail(Problem::NotUtf8);
        header(id, content.size());
        append(content.data(), content.size());
    }

    /** A record in this one; @p describe writes its fields. An empty one is left out. */
    template <typename Describe>
    void record(const FieldId id, Describe&& describe)
    {
        nested(id, false, describe);
    }

    /** A record that another function appends to the byte vector of this writer. */
    template <typename Append>
    void foreign(const FieldId id, Append&& append)
    {
        nested(id, true, append);
    }

    /** A record that is there or not; @p describe gets the content. */
    template <typename T, typename Describe>
    void optional(const FieldId id, const std::optional<T>& content, Describe&& describe)
    {
        if (content) nested(id, true, [&] { describe(*content); });
    }

    /** One record for each element; @p describe gets the element. */
    template <typename List, typename Describe>
    void list(const FieldId id, const List& elements, const std::size_t maximum, Describe&& describe)
    {
        if (elements.size() > maximum) return fail(Problem::TooLong);
        for (const auto& element : elements)
        {
            nested(id, true, [&] { describe(element); });
            m_nextId = id;
        }
    }

    [[nodiscard]] Problem problem() const noexcept { return m_problem; }
    [[nodiscard]] std::size_t size() const noexcept { return m_output.size() - m_start; }

    /** For fields that contradict each other. */
    void invalidLayout() { fail(Problem::Damaged); }

protected:
    void fail(const Problem problem)
    {
        if (m_problem == Problem::None) m_problem = problem;
        m_output.resize(m_start);
    }

private:
    void header(const FieldId id, const std::size_t size)
    {
        // A field below its predecessor is a mistake in a describe function, not in the data.
        if (id < m_nextId) return fail(Problem::Damaged);
        if (size > (std::numeric_limits<std::uint32_t>::max)()) return fail(Problem::TooLong);
        m_nextId = id + 1U;
        const std::uint32_t head[2] = {id, static_cast<std::uint32_t>(size)};
        append(head, sizeof(head));
    }

    void append(const void* const data, const std::size_t size)
    {
        if (m_problem != Problem::None || size == 0U) return;
        const auto* const bytes = static_cast<const std::uint8_t*>(data);
        m_output.insert(m_output.end(), bytes, bytes + size);
    }

    template <typename Describe>
    void nested(const FieldId id, const bool keepEmpty, Describe&& describe)
    {
        if (m_problem != Problem::None) return;
        const std::size_t headerAt = m_output.size();
        header(id, 0U);
        // A foreign record would still append its bytes.
        if (m_problem != Problem::None) return;
        const std::size_t contentAt = m_output.size();
        const FieldId nextId = m_nextId;
        m_nextId = 1U;
        describe();
        m_nextId = nextId;
        if (m_problem != Problem::None) return;
        const std::size_t size = m_output.size() - contentAt;
        if (size == 0U && !keepEmpty) return m_output.resize(headerAt);
        if (size > (std::numeric_limits<std::uint32_t>::max)()) return fail(Problem::TooLong);
        const auto stored = static_cast<std::uint32_t>(size);
        std::memcpy(m_output.data() + headerAt + sizeof(FieldId), &stored, sizeof(stored));
    }

    std::vector<std::uint8_t>& m_output;
    const std::size_t m_start;
    FieldId m_nextId = 1U;
    Problem m_problem = Problem::None;
};

/** @brief Reads the fields of a record. After a problem every further field keeps its value. */
class RecordReader
{
public:
    RecordReader(const void* const data, const std::size_t size) noexcept
        : m_at(static_cast<const std::uint8_t*>(data))
        , m_end(size == 0U ? m_at : m_at + size)
    {
    }

    template <typename Number>
    void value(const FieldId id, Number& number)
    {
        if (!enter(id))
        {
            if (m_problem == Problem::None) number = Number{};
            return;
        }
        std::uint64_t bits = 0;
        if (!copy(&bits, sizeof(bits)) || !detail::numberOf(bits, number)) fail(Problem::Damaged);
    }

    template <std::size_t Count>
    void values(const FieldId id, std::array<double, Count>& numbers)
    {
        if (!enter(id))
        {
            if (m_problem == Problem::None) numbers = {};
            return;
        }
        if (!copy(numbers.data(), Count * sizeof(double))) fail(Problem::Damaged);
    }

    void text(const FieldId id, std::string& content, const std::size_t maximumBytes = kMaximumTextBytes)
    {
        if (!enter(id))
        {
            if (m_problem == Problem::None) content.clear();
            return;
        }
        const auto* const data = reinterpret_cast<const char*>(m_at);
        if (m_fieldBytes > maximumBytes) return fail(Problem::TooLong);
        if (!isUtf8(data, m_fieldBytes)) return fail(Problem::NotUtf8);
        content.assign(data, m_fieldBytes);
        m_at += m_fieldBytes;
    }

    template <typename Describe>
    void record(const FieldId id, Describe&& describe)
    {
        // The fields of a missing record are missing too.
        if (enter(id)) nested(m_at + m_fieldBytes, describe);
        else nested(m_at, describe);
    }

    /** The unchecked bytes of a record that another function reads; null when the field is missing. */
    void foreign(const FieldId id, const void*& data, std::size_t& size) noexcept
    {
        data = nullptr;
        size = 0U;
        if (!enter(id)) return;
        data = m_at;
        size = m_fieldBytes;
        m_at += m_fieldBytes;
    }

    template <typename T, typename Describe>
    void optional(const FieldId id, std::optional<T>& content, Describe&& describe)
    {
        const bool present = enter(id);
        if (m_problem != Problem::None) return;
        content.reset();
        if (present) nested(m_at + m_fieldBytes, [&] { describe(content.emplace()); });
    }

    template <typename List, typename Describe>
    void list(const FieldId id, List& elements, const std::size_t maximum, Describe&& describe)
    {
        if (m_problem != Problem::None) return;
        elements.clear();
        while (enter(id))
        {
            if (elements.size() == maximum) return fail(Problem::TooLong);
            nested(m_at + m_fieldBytes, [&] { describe(append(elements)); });
            m_nextId = id;
        }
    }

    /** Checks what is left, which this version does not know, and tells the first problem of the whole record. */
    [[nodiscard]] Problem finish() noexcept
    {
        while (m_problem == Problem::None && m_at != m_end)
            if (nextHeader()) skip();
        return m_problem;
    }
    [[nodiscard]] Problem problem() const noexcept { return m_problem; }

    /** For fields that contradict each other. */
    void invalidLayout() { fail(Problem::Damaged); }

protected:
    void fail(const Problem problem) noexcept
    {
        if (m_problem == Problem::None) m_problem = problem;
        m_at = m_end;
        m_headerRead = false;
    }

private:
    template <typename List>
    [[nodiscard]] static auto append(List& elements) -> decltype(elements.appendRecycled())
    {
        return elements.appendRecycled();
    }
    template <typename T>
    [[nodiscard]] static T& append(std::vector<T>& elements) { return elements.emplace_back(); }

    /** Reads the header of the next field unless that is done; false at the end or after a problem. */
    [[nodiscard]] bool nextHeader() noexcept
    {
        if (m_headerRead) return true;
        if (m_problem != Problem::None || m_at == m_end) return false;
        std::uint32_t head[2];
        if (static_cast<std::size_t>(m_end - m_at) < sizeof(head)) { fail(Problem::Damaged); return false; }
        std::memcpy(head, m_at, sizeof(head));
        m_at += sizeof(head);
        if (head[0] < m_nextId || head[1] > static_cast<std::size_t>(m_end - m_at))
        {
            fail(Problem::Damaged);
            return false;
        }
        m_fieldId = head[0];
        m_fieldBytes = head[1];
        m_headerRead = true;
        return true;
    }

    void skip() noexcept
    {
        // An unknown field can be a list, so its id may come again.
        m_nextId = m_fieldId;
        m_at += m_fieldBytes;
        m_headerRead = false;
    }

    /** Goes to the content of the field @p id; false when the record has none. */
    [[nodiscard]] bool enter(const FieldId id) noexcept
    {
        while (nextHeader())
        {
            if (m_fieldId > id) return false;
            if (m_fieldId == id)
            {
                m_nextId = id + 1U;
                m_headerRead = false;
                return true;
            }
            skip();
        }
        return false;
    }

    [[nodiscard]] bool copy(void* const target, const std::size_t size) noexcept
    {
        if (m_fieldBytes != size) return false;
        std::memcpy(target, m_at, size);
        m_at += size;
        return true;
    }

    /** Reads the fields up to @p contentEnd and goes on behind them. The header of the next field may be read already. */
    template <typename Describe>
    void nested(const std::uint8_t* const contentEnd, Describe&& describe)
    {
        if (m_problem != Problem::None) return;
        const State outer{m_end, m_nextId, m_fieldId, m_fieldBytes, m_headerRead};
        m_end = contentEnd;
        m_nextId = 1U;
        m_headerRead = false;
        describe();
        if (finish() != Problem::None) return;
        m_end = outer.end;
        m_nextId = outer.nextId;
        m_fieldId = outer.fieldId;
        m_fieldBytes = outer.fieldBytes;
        m_headerRead = outer.headerRead;
    }

    struct State final
    {
        const std::uint8_t* end;
        FieldId nextId;
        FieldId fieldId;
        std::size_t fieldBytes;
        bool headerRead;
    };

    const std::uint8_t* m_at;
    const std::uint8_t* m_end;
    FieldId m_nextId = 1U;
    FieldId m_fieldId = 0U;
    std::size_t m_fieldBytes = 0U;
    bool m_headerRead = false;
    Problem m_problem = Problem::None;
};
} // namespace TaggedRecord
