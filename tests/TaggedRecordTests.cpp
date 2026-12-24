#ifdef NDEBUG
#undef NDEBUG
#endif

#include "TaggedRecordFixture.h"
#include "framerecord/TaggedRecord.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace TaggedRecord;
using namespace TaggedRecordFixture;

namespace
{
enum class Color : std::uint8_t { Red, Green, Blue };

struct Part
{
    std::string name;
    std::int32_t offset = 0;
    bool operator==(const Part& other) const { return name == other.name && offset == other.offset; }
};

/** The type as this version knows it. */
struct Item
{
    std::uint64_t count = 0;
    std::int32_t offset = 0;
    double scale = 0.0;
    bool enabled = false;
    Color color = Color::Red;
    std::string name;
    std::array<double, 2> center{};
    Part body;
    std::optional<Part> cover;
    std::vector<Part> parts;
    std::uint32_t last = 0;

    bool operator==(const Item& other) const
    {
        return count == other.count && offset == other.offset && scale == other.scale && enabled == other.enabled
            && color == other.color && name == other.name && center == other.center && body == other.body
            && cover == other.cover && parts == other.parts && last == other.last;
    }
};

template <typename Io, typename PartType>
void describePart(Io& io, PartType& part)
{
    io.text(1U, part.name);
    io.value(2U, part.offset);
}

template <typename Io, typename ItemType>
void describeItem(Io& io, ItemType& item)
{
    const auto part = [&io](auto& value) { describePart(io, value); };
    io.value(1U, item.count);
    io.value(2U, item.offset);
    io.value(3U, item.scale);
    io.value(4U, item.enabled);
    io.value(5U, item.color);
    io.text(6U, item.name);
    io.values(7U, item.center);
    io.record(10U, [&] { part(item.body); });
    io.optional(11U, item.cover, part);
    io.list(12U, item.parts, 3U, part);
    io.value(20U, item.last);
}

Bytes write(const Item& item)
{
    Bytes bytes;
    RecordWriter writer(bytes);
    describeItem(writer, item);
    assert(writer.problem() == Problem::None && writer.size() == bytes.size());
    return bytes;
}

/** An item in which every field has a value, so a field that a reader does not reset is visible. */
Item filled()
{
    Item item;
    item.count = (std::numeric_limits<std::uint64_t>::max)();
    item.offset = -7;
    item.scale = -0.5;
    item.enabled = true;
    item.color = Color::Blue;
    item.name = "\xED\x95\x9C";
    item.center = {1.0, -2.0};
    item.body = {"body", 3};
    item.cover = Part{"cover", -4};
    item.parts = {{"a", 1}, {}, {"c", 0}};
    item.last = 9U;
    return item;
}

Problem read(const Bytes& bytes, Item& item)
{
    RecordReader reader(bytes.data(), bytes.size());
    describeItem(reader, item);
    return reader.finish();
}

Item readItem(const Bytes& bytes)
{
    Item item = filled();
    assert(read(bytes, item) == Problem::None);
    return item;
}

Problem problemOf(const Bytes& bytes)
{
    Item item;
    return read(bytes, item);
}

Bytes filledBytes()
{
    return join({
        number(1U, -1), number(2U, -7), reals(3U, {-0.5}), number(4U, 1), number(5U, 2), text(6U, "\xED\x95\x9C"),
        reals(7U, {1.0, -2.0}), record(10U, {text(1U, "body"), number(2U, 3)}),
        record(11U, {text(1U, "cover"), number(2U, -4)}), record(12U, {text(1U, "a"), number(2U, 1)}),
        record(12U, {}), record(12U, {text(1U, "c")}), number(20U, 9)});
}

void bytesFollowTheRules()
{
    assert(write(filled()) == filledBytes());
    assert(readItem(filledBytes()) == filled());

    // Zero, false, empty and an empty record are left out; an optional record and a list element are not.
    assert(write(Item{}).empty());
    assert(readItem({}) == Item{});
    Item present;
    present.cover.emplace();
    assert(write(present) == record(11U, {}));
    assert(readItem(record(11U, {})) == present);
}

void laterFieldsAreSkipped()
{
    const Bytes later = join({
        number(1U, 5), text(8U, "new"), record(9U, {number(1U, 1)}), record(9U, {number(1U, 2)}),
        record(10U, {text(1U, "body"), number(2U, 3), reals(3U, {1.0, 2.0, 3.0})}),
        record(12U, {text(1U, "a"), field(77U, {1U, 2U, 3U})}), field(13U, {}), number(20U, 9), field(4000U, Bytes(100U))});
    Item expected;
    expected.count = 5U;
    expected.body = {"body", 3};
    expected.parts = {{"a", 0}};
    expected.last = 9U;
    assert(readItem(later) == expected);
}

void numbersKeepEveryValue()
{
    Item item;
    item.offset = (std::numeric_limits<std::int32_t>::min)();
    item.scale = -0.0;
    item.last = (std::numeric_limits<std::uint32_t>::max)();
    const Item result = readItem(write(item));
    assert(result.offset == item.offset && result.last == item.last);
    assert(std::signbit(result.scale) && result.scale == 0.0);
    item.scale = std::numeric_limits<double>::quiet_NaN();
    assert(std::isnan(readItem(write(item)).scale));
    item.scale = std::numeric_limits<double>::denorm_min();
    assert(readItem(write(item)).scale == item.scale);
}

void damagedRecordsAreRefused()
{
    // Order: only a list repeats its id, and no id goes back.
    assert(problemOf(join({number(2U, 1), number(1U, 1)})) == Problem::Damaged);
    assert(problemOf(join({number(1U, 1), number(1U, 1)})) == Problem::Damaged);
    assert(problemOf(join({number(20U, 1), number(20U, 1)})) == Problem::Damaged);
    assert(problemOf(join({number(30U, 1), number(29U, 1)})) == Problem::Damaged);
    assert(problemOf(field(0U, {})) == Problem::Damaged);

    // Sizes: a number has 8 bytes, a field ends in its record.
    assert(problemOf(field(1U, Bytes(4U))) == Problem::Damaged);
    assert(problemOf(field(1U, Bytes(9U))) == Problem::Damaged);
    assert(problemOf(field(7U, Bytes(8U))) == Problem::Damaged);
    assert(problemOf(field(7U, Bytes(24U))) == Problem::Damaged);
    assert(problemOf(field(10U, Bytes(7U))) == Problem::Damaged);
    assert(problemOf(field(10U, {1U, 0U, 0U, 0U, 200U, 0U, 0U, 0U})) == Problem::Damaged);
    Bytes endless = field(4000U, {});
    endless[4] = endless[5] = endless[6] = endless[7] = 0xFFU;
    assert(problemOf(endless) == Problem::Damaged);

    // Numbers that do not fit the type of the field.
    assert(problemOf(number(2U, std::int64_t{1} << 31U)) == Problem::Damaged);
    assert(problemOf(number(2U, -(std::int64_t{1} << 31U) - 1)) == Problem::Damaged);
    assert(problemOf(number(4U, 2)) == Problem::Damaged);
    assert(problemOf(number(5U, 256)) == Problem::Damaged);
    assert(problemOf(number(20U, -1)) == Problem::Damaged);

    // An enumerator that this version does not know is for the owner of the type to judge.
    assert(static_cast<int>(readItem(number(5U, 200)).color) == 200);

    assert(problemOf(join({record(12U, {}), record(12U, {}), record(12U, {}), record(12U, {})})) == Problem::TooLong);
    assert(problemOf(text(6U, std::string(kMaximumTextBytes, 'x'))) == Problem::None);
    assert(problemOf(text(6U, std::string(kMaximumTextBytes + 1U, 'x'))) == Problem::TooLong);
}

/** Cutting a record at any byte is refused, unless the cut is between two fields of the outermost record. */
void everyCutIsNoticed()
{
    const Bytes bytes = filledBytes();
    std::vector<bool> between(bytes.size() + 1U, false);
    for (std::size_t at = 0; at < bytes.size();)
    {
        between[at] = true;
        std::uint32_t size = 0;
        std::memcpy(&size, bytes.data() + at + 4U, sizeof(size));
        at += 8U + size;
    }
    for (std::size_t size = 0; size < bytes.size(); ++size)
    {
        // A copy of the exact size lets a memory checker see a read behind the end.
        const Bytes cut(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size));
        assert((problemOf(cut) == Problem::None) == between[size]);
    }
}

void textMustBeUtf8()
{
    for (const char* const good : {"A", "\xC2\x80", "\xDF\xBF", "\xE0\xA0\x80", "\xED\x9F\xBF", "\xEE\x80\x80",
                                   "\xEF\xBF\xBF", "\xF0\x90\x80\x80", "\xF4\x8F\xBF\xBF"})
        assert(problemOf(text(6U, good)) == Problem::None);
    for (const char* const bad :
         {"\x80", "\xC0\xAF", "\xC1\xBF", "\xC2", "\xC2" "A", "\xE0\x9F\xBF", "\xE1\x80", "\xED\xA0\x80",
          "\xF0\x8F\xBF\xBF", "\xF1\x80\x80", "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFF"})
    {
        assert(problemOf(text(6U, bad)) == Problem::NotUtf8);
        Item item = filled();
        item.body.name = bad;
        Bytes output{1U, 2U};
        RecordWriter writer(output);
        describeItem(writer, item);
        assert(writer.problem() == Problem::NotUtf8 && (output == Bytes{1U, 2U}) && writer.size() == 0U);
    }
}

void writerRefusesWhatNoReaderTakes()
{
    const auto refusal = [](const auto& change) {
        Item item = filled();
        change(item);
        Bytes output{1U, 2U};
        RecordWriter writer(output);
        describeItem(writer, item);
        assert((output == Bytes{1U, 2U}));
        return writer.problem();
    };
    assert(refusal([](Item& item) { item.name.assign(kMaximumTextBytes + 1U, 'x'); }) == Problem::TooLong);
    assert(refusal([](Item& item) { item.parts.resize(4U); }) == Problem::TooLong);

    // A describe function with ids in the wrong order is a mistake that shows at once.
    Bytes output;
    RecordWriter writer(output);
    writer.value(3U, 1);
    writer.value(2U, 1);
    assert(writer.problem() == Problem::Damaged && output.empty());
}

void aFormatCanSetItsOwnTextLimit()
{
    const std::string longer(kMaximumTextBytes + 1U, 'x');
    for (const std::size_t limit : {longer.size() - 1U, longer.size()})
    {
        const Problem expected = limit < longer.size() ? Problem::TooLong : Problem::None;
        Bytes output;
        RecordWriter writer(output);
        writer.text(6U, longer, limit);
        assert(writer.problem() == expected);

        const Bytes bytes = text(6U, longer);
        RecordReader reader(bytes.data(), bytes.size());
        std::string content;
        reader.text(6U, content, limit);
        assert(reader.finish() == expected);
        assert(expected != Problem::None || (output == bytes && content == longer));
    }
}

/** A record that one function writes and reads can hold one that another function writes and reads. */
void foreignRecordKeepsItsBytes()
{
    Bytes bytes;
    RecordWriter writer(bytes);
    writer.value(1U, 7U);
    writer.foreign(2U, [&] {
        RecordWriter inner(bytes);
        inner.text(3U, "inner");
        assert(inner.problem() == Problem::None);
    });
    writer.value(4U, 8U);
    assert(writer.problem() == Problem::None);

    RecordReader reader(bytes.data(), bytes.size());
    std::uint32_t first = 0;
    std::uint32_t last = 0;
    const void* data = nullptr;
    std::size_t size = 0;
    reader.value(1U, first);
    reader.foreign(2U, data, size);
    reader.value(4U, last);
    assert(reader.finish() == Problem::None && first == 7U && last == 8U);
    RecordReader inner(data, size);
    std::string text;
    inner.text(3U, text);
    assert(inner.finish() == Problem::None && text == "inner");

    // After a mistake in the order of the ids the other function does not write any more.
    Bytes refused{1U, 2U};
    RecordWriter late(refused);
    late.value(3U, 7U);
    late.foreign(2U, [&] { refused.push_back(9U); });
    assert(late.problem() == Problem::Damaged && (refused == Bytes{1U, 2U}));

    RecordReader without(bytes.data(), 16U);
    without.foreign(2U, data, size);
    assert(without.finish() == Problem::None && data == nullptr && size == 0U);
}
} // namespace

int main()
{
    bytesFollowTheRules();
    laterFieldsAreSkipped();
    numbersKeepEveryValue();
    damagedRecordsAreRefused();
    everyCutIsNoticed();
    textMustBeUtf8();
    writerRefusesWhatNoReaderTakes();
    aFormatCanSetItsOwnTextLimit();
    foreignRecordKeepsItsBytes();
    return 0;
}
