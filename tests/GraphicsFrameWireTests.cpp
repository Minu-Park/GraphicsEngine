#include "frameplane/GraphicsFrameWire.h"
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

using namespace GraphicsFrameWire;
int main()
{
    std::vector<std::uint8_t> data;
    WireWriter w(data);
    w.u8(0x12); w.u16(0x3456); w.u32(0x789abcde); w.u64(0x0123456789abcdefULL);
    w.i32(-123456); w.f64(-3.25); w.bytes("ab", 2); assert(w.string("hello") == WireError::None);
    auto read = [](WireReader& r) {
        std::uint8_t a; std::uint16_t b; std::uint32_t c; std::uint64_t d; std::int32_t e; double f; char bytes[2]; std::string s;
        if (r.u8(a) != WireError::None || r.u16(b) != WireError::None || r.u32(c) != WireError::None || r.u64(d) != WireError::None || r.i32(e) != WireError::None || r.f64(f) != WireError::None || r.bytes(bytes, 2) != WireError::None || r.string(s) != WireError::None) return false;
        return a == 0x12 && b == 0x3456 && c == 0x789abcde && d == 0x0123456789abcdefULL && e == -123456 && f == -3.25 && bytes[0] == 'a' && bytes[1] == 'b' && s == "hello" && r.remaining() == 0;
    };
    WireReader full(data.data(), data.size()); assert(read(full));
    for (std::size_t n = 0; n < data.size(); ++n) { WireReader truncated(data.data(), n); assert(!read(truncated)); }
    WireReader counts(data.data(), 10);
    assert(counts.checkCount(5, 2, 5) == WireError::None);
    assert(counts.checkCount(6, 2, 9) == WireError::Truncated);
    assert(counts.checkCount(6, 1, 5) == WireError::LimitExceeded);
    assert(counts.checkCount(1, 0, 5) == WireError::InvalidArgument);
}
