#ifdef NDEBUG
#undef NDEBUG
#endif

#include "frameplane/GraphicsFrameWire.h"

#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

using namespace GraphicsFrameWire;

namespace
{
std::vector<std::uint8_t> message()
{
    std::vector<std::uint8_t> bytes;
    WireWriter writer(bytes);
    writer.u8(0x12U);
    writer.u16(0x3456U);
    writer.u32(0x789abcdeU);
    writer.u64(0x0123456789abcdefULL);
    writer.bytes("ab", 2U);
    assert(writer.string("hello") == WireError::None);
    return bytes;
}

bool readsMessage(const std::vector<std::uint8_t>& bytes, const std::size_t size)
{
    WireReader reader(bytes.data(), size);
    std::uint8_t a = 0;
    std::uint16_t b = 0;
    std::uint32_t c = 0;
    std::uint64_t d = 0;
    char pair[2]{};
    std::string text;
    if (reader.u8(a) != WireError::None || reader.u16(b) != WireError::None || reader.u32(c) != WireError::None
        || reader.u64(d) != WireError::None || reader.bytes(pair, 2U) != WireError::None
        || reader.string(text) != WireError::None)
        return false;
    return a == 0x12U && b == 0x3456U && c == 0x789abcdeU && d == 0x0123456789abcdefULL && pair[0] == 'a'
        && pair[1] == 'b' && text == "hello" && reader.remaining() == 0U;
}

void messageArrives()
{
    const std::vector<std::uint8_t> bytes = message();
    const std::vector<std::uint8_t> expected = {
        0x12, 0x56, 0x34, 0xde, 0xbc, 0x9a, 0x78, 0xef, 0xcd, 0xab, 0x89, 0x67, 0x45, 0x23, 0x01,
        'a', 'b', 5, 0, 0, 0, 'h', 'e', 'l', 'l', 'o'};
    assert(bytes == expected);
    assert(readsMessage(bytes, bytes.size()));
    for (std::size_t size = 0; size < bytes.size(); ++size) assert(!readsMessage(bytes, size));
}

void countsAreCheckedBeforeTheElements()
{
    const std::vector<std::uint8_t> bytes(10U);
    const WireReader reader(bytes.data(), bytes.size());
    assert(reader.checkCount(5U, 2U, 5U) == WireError::None);
    assert(reader.checkCount(6U, 2U, 9U) == WireError::Truncated);
    assert(reader.checkCount(6U, 1U, 5U) == WireError::LimitExceeded);
    assert(reader.checkCount(1U, 0U, 5U) == WireError::InvalidArgument);
}

void refusedTextLeavesTheReaderAsItWas()
{
    std::vector<std::uint8_t> bytes;
    WireWriter writer(bytes);
    assert(writer.string(std::string(kMaxStringBytes + 1U, 'x')) == WireError::LimitExceeded && bytes.empty());
    assert(writer.string("\xC0\xAF") == WireError::None);
    WireReader reader(bytes.data(), bytes.size());
    std::string text = "before";
    assert(reader.string(text) == WireError::InvalidArgument && text == "before");
    assert(reader.remaining() == bytes.size());
}
} // namespace

int main()
{
    messageArrives();
    countsAreCheckedBeforeTheElements();
    refusedTextLeavesTheReaderAsItWas();
    return 0;
}
