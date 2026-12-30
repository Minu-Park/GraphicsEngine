// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <GraphicsEngine/GraphicsFrame.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>
namespace {
using u8 = std::uint8_t; using u32 = std::uint32_t; using u64 = std::uint64_t; using i64 = std::int64_t;
using usize = std::size_t;
using Grid = std::vector<std::vector<double>>;
std::string g_context;
void reportFailure(const std::string& message) { std::fprintf(stderr, "FAIL [%s]: %s\n", g_context.c_str(), message.c_str()); std::fflush(stderr); }
void require(const bool condition, const char* const what) { if (!condition) reportFailure(what); assert(condition); }
bool startsWith(const std::string_view text, const std::string_view prefix) { return text.size() >= prefix.size() && text.substr(0U, prefix.size()) == prefix; }
bool endsWith(const std::string_view text, const std::string_view suffix) { return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix; }
bool contains(const std::string_view text, const std::string_view part) { return text.find(part) != std::string_view::npos; }
bool isDigit(const char value) { return value >= '0' && value <= '9'; }
u32 readDigits(const std::string& text, usize& position) {
    u32 value = 0U;
    while (position < text.size() && isDigit(text[position])) value = value * 10U + u32(text[position++] - '0');
    return value;
}
u32 digitsAfter(const std::string& text, const usize position) {
    usize at = position;
    const u32 value = readDigits(text, at);
    require(at != position, "a format name has no bit depth");
    return value;
}
u32 yuvDepth(const std::string& name) {
    for (usize i = 0U; i < name.size();) {
        if (!isDigit(name[i])) { ++i; continue; }
        usize at = i;
        const u32 value = readDigits(name, at);
        if (value == 8U || value == 10U || value == 12U || value == 14U || value == 16U || value == 32U || value == 64U) return value;
        i = at;
    }
    require(false, "a YUV or YCbCr name has no bit depth");
    return 0U;
}
GraphicsChannelRole roleOf(const char symbol) {
    static constexpr std::pair<char, GraphicsChannelRole> map[] = {
        {'M', GraphicsChannelRole::Mono}, {'F', GraphicsChannelRole::Mosaic}, {'W', GraphicsChannelRole::White},
        {'R', GraphicsChannelRole::Red}, {'G', GraphicsChannelRole::Green}, {'B', GraphicsChannelRole::Blue},
        {'T', GraphicsChannelRole::Alpha}, {'Y', GraphicsChannelRole::Luma}, {'U', GraphicsChannelRole::ChromaBlue},
        {'V', GraphicsChannelRole::ChromaRed}, {'1', GraphicsChannelRole::CoordinateA}, {'2', GraphicsChannelRole::CoordinateB},
        {'3', GraphicsChannelRole::CoordinateC}, {'C', GraphicsChannelRole::Confidence}};
    for (const auto& [key, role] : map) if (key == symbol) return role;
    return GraphicsChannelRole::Unknown;
}
enum class TestPacking : u8 { Bytes, Words, Bits, GigePairs };
struct TestFormat {
    std::string samples;
    GraphicsSampleType type = GraphicsSampleType::Unsigned;
    int bits = 0, step = 0, columns = 1, chromaRows = 1, padding = 0;
    TestPacking packing = TestPacking::Bytes;
    std::string mosaic;
};
std::string bayerMosaic(const std::string& name) {
    const std::string c = name.substr(5U, 2U);
    if (c == "GR") return "GRBG";
    if (c == "RG") return "RGGB";
    if (c == "GB") return "GBRG";
    if (c == "BG") return "BGGR";
    require(false, "unknown Bayer order");
    return {};
}
std::string scfMosaic(const std::string& name) {
    static constexpr std::pair<std::string_view, std::string_view> map[] = {
        {"SCF1WBWG", "WBWGBWGWWGWRGWRW"}, {"SCF1WGWB", "WGWBGWBWWRWGRWGW"},
        {"SCF1WGWR", "WGWRGWRWWBWGBWGW"}, {"SCF1WRWG", "WRWGRWGWWGWBGWBW"}};
    for (const auto& [prefix, mosaic] : map) if (name.substr(0U, 8U) == prefix) return std::string(mosaic);
    require(false, "unknown sparse color filter name");
    return {};
}
bool hasPackingLetterP(const std::string& name) {
    for (usize i = 0U; i < name.size(); ++i)
        if (name[i] == 'p' && name.compare(i, 6U, "planar") != 0) return true;
    return false;
}
u32 formatDepth(const std::string& name) {
    if (startsWith(name, "Mono")) return digitsAfter(name, 4U);
    if (startsWith(name, "Bayer")) return digitsAfter(name, 7U);
    if (startsWith(name, "SCF1")) return digitsAfter(name, 8U);
    if (startsWith(name, "BiColor")) {
        usize at = 7U;
        while (at < name.size() && !isDigit(name[at])) ++at;
        return digitsAfter(name, at);
    }
    if (startsWith(name, "Confidence")) return digitsAfter(name, 10U);
    if (startsWith(name, "Data")) return digitsAfter(name, 4U);
    if (startsWith(name, "Coord3D_")) {
        usize at = 8U;
        u32 depth = 0U;
        while (at < name.size()) {
            if (!isDigit(name[at])) { ++at; continue; }
            const usize start = at;
            const u32 value = readDigits(name, at);
            if (at > start) depth = value;
        }
        require(depth != 0U, "coordinate name has no depth");
        return depth;
    }
    if (startsWith(name, "RGB") || startsWith(name, "BGR")) {
        usize at = 3U;
        if (at < name.size() && name[at] == 'a') ++at;
        return digitsAfter(name, at);
    }
    if (name.size() >= 2U && (name[0] == 'R' || name[0] == 'G' || name[0] == 'B') && isDigit(name[1])) return digitsAfter(name, 1U);
    if (startsWith(name, "YUV") || startsWith(name, "YCbCr")) return yuvDepth(name);
    require(false, "the test has no bit depth rule for this format name");
    return 0U;
}
GraphicsSampleType typeFromName(const std::string& name) {
    std::string base = name;
    if (endsWith(base, "_Planar")) base.erase(base.size() - 7U);
    return endsWith(base, "f") ? GraphicsSampleType::Float : endsWith(base, "s") ? GraphicsSampleType::Signed : GraphicsSampleType::Unsigned;
}
TestFormat deriveFormat(const std::string& name) {
    TestFormat f;
    f.type = typeFromName(name);
    if (name == "RGB565p" || name == "BGR565p")
        return {name == "RGB565p" ? "RGB" : "BGR", f.type, 5, 0, 1, 1, 0, TestPacking::Bits, {}};
    if (name == "RGB10p32") return {"RGB", f.type, 10, 10, 1, 1, 2, TestPacking::Bits, {}};
    if (name == "RGB8a32" || name == "BGR8a32")
        return {name == "RGB8a32" ? "RGBx" : "BGRx", f.type, 8, 8, 1, 1, 0, TestPacking::Bytes, {}};
    if (name == "Confidence1") return {"C", f.type, 1, 8, 1, 1, 0, TestPacking::Bytes, {}};
    f.bits = static_cast<int>(formatDepth(name));
    if (endsWith(name, "Packed")) f.packing = TestPacking::GigePairs, f.step = 12;
    else if (hasPackingLetterP(name)) f.packing = TestPacking::Bits, f.step = f.bits;
    else if (f.bits == 8) f.packing = TestPacking::Bytes, f.step = 8;
    else f.packing = TestPacking::Words, f.step = (f.bits == 32 || f.bits == 64) ? f.bits : 16;
    if (startsWith(name, "Mono")) f.samples = "M";
    else if (startsWith(name, "Bayer")) f.samples = "F", f.mosaic = bayerMosaic(name);
    else if (startsWith(name, "SCF1")) f.samples = "F", f.mosaic = scfMosaic(name);
    else if (startsWith(name, "BiColor")) {
        usize at = 7U;
        while (at < name.size() && !isDigit(name[at])) ++at;
        f.samples = name.substr(7U, at - 7U);
        f.columns = 2;
    } else if (startsWith(name, "Coord3D_")) {
        usize at = 8U;
        while (at < name.size() && !isDigit(name[at])) ++at;
        const std::string component = name.substr(8U, at - 8U);
        const std::string symbols = component == "A" ? "1" : component == "B" ? "2" : component == "C" ? "3"
            : component == "AC" ? "13" : component == "ABC" ? "123" : "";
        require(!symbols.empty(), "unknown coordinate components");
        for (usize i = 0U; i < symbols.size(); ++i) {
            if (contains(name, "Planar") && i != 0U) f.samples.push_back('|');
            f.samples.push_back(symbols[i]);
        }
    } else if (startsWith(name, "Confidence")) f.samples = "C";
    else if (startsWith(name, "Data")) f.samples = "?";
    else if (startsWith(name, "RGB") || startsWith(name, "BGR")) {
        if (contains(name, "Planar")) f.samples = startsWith(name, "RGB") ? "R|G|B" : "B|G|R";
        else if (startsWith(name, "RGBa")) f.samples = "RGBT";
        else if (startsWith(name, "BGRa")) f.samples = "BGRT";
        else f.samples = startsWith(name, "RGB") ? "RGB" : "BGR";
    } else if (name.size() >= 2U && (name[0] == 'R' || name[0] == 'G' || name[0] == 'B') && isDigit(name[1]))
        f.samples = std::string(1U, name[0]);
    else if (startsWith(name, "YUV411_8_UYYVYY")) f.samples = "UYYVYY", f.columns = 4;
    else if (startsWith(name, "YUV422_8_UYVY")) f.samples = "UYVY", f.columns = 2;
    else if (startsWith(name, "YUV8_UYV")) f.samples = "UYV";
    else if (startsWith(name, "YUV422_8")) f.samples = "YUYV", f.columns = 2;
    else if (startsWith(name, "YCbCr")) {
        if (contains(name, "Semiplanar")) {
            f.samples = contains(name, "_YY_CbCr_") ? "YY|UV" : "YY|VU";
            require(contains(name, "_YY_CbCr_") || contains(name, "_YY_CrCb_"), "unknown semiplanar YCbCr name");
            f.columns = 2;
            f.chromaRows = contains(name, "420") ? 2 : 1;
        } else if (contains(name, "411")) {
            f.columns = 4;
            f.samples = contains(name, "CbYYCrYY") ? "UYYVYY" : "YYUYYV";
        } else if (contains(name, "422")) {
            f.columns = 2;
            f.samples = contains(name, "CbYCrY") ? "UYVY" : "YUYV";
        } else f.samples = contains(name, "CbYCr") || contains(name, "UYV") ? "UYV" : "YUV";
    } else require(false, "the test has no channel rule for this format name");
    return f;
}
int charBits(const TestFormat& f, const char symbol) { return symbol == 'G' && f.step == 0 && f.bits == 5 ? 6 : f.bits; }
int slotBits(const TestFormat& f, const char symbol) { return f.packing == TestPacking::Bits ? charBits(f, symbol) : f.step; }
std::vector<std::string> splitPlanes(const std::string& samples) {
    std::vector<std::string> result;
    usize start = 0U;
    while (true) {
        const usize end = samples.find('|', start);
        result.push_back(samples.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1U;
    }
    return result;
}
u64 maskForBits(const int bits) { return bits >= 64 ? ~u64{0U} : ((u64{1U} << bits) - 1U); }
double signedValue(const u64 code, const int bits) {
    const u64 sign = u64{1U} << (bits - 1);
    return (code & sign) == 0U ? double(code) : double(i64(code) - i64(sign << 1));
}
struct ExpectedChannel {
    GraphicsChannelRole role = GraphicsChannelRole::Unknown;
    GraphicsSampleType type = GraphicsSampleType::Unknown;
    u32 columnsPerSample = 1U, rowsPerSample = 1U, groupColumns = 1U;
    u8 bits = 0U; int part = 0; char symbol = 0; u64 groupStepBits = 0U; std::vector<GraphicsBitRange> ranges;
};
std::vector<ExpectedChannel> expectedChannels(const TestFormat& f) {
    const auto planes = splitPlanes(f.samples);
    std::vector<ExpectedChannel> result;
    for (usize p = 0U; p < planes.size(); ++p) {
        const std::string& plane = planes[p];
        if (f.packing == TestPacking::GigePairs) {
            const u8 low = static_cast<u8>(f.bits - 8);
            ExpectedChannel c;
            c.role = roleOf(plane[0]), c.type = f.type, c.bits = u8(f.bits), c.part = int(p), c.symbol = plane[0];
            c.groupStepBits = 24U, c.groupColumns = 2U, c.ranges = {{8U, low}, {0U, 8U}, {12U, low}, {16U, 8U}};
            result.push_back(std::move(c)); continue;
        }
        std::vector<int> frequency(256, 0); std::vector<char> order;
        std::vector<std::vector<GraphicsBitRange>> ranges(256);
        u32 groupBits = 0U;
        for (const char symbol : plane) {
            if (symbol != 'x') {
                const auto key = static_cast<unsigned char>(symbol);
                if (frequency[key]++ == 0) order.push_back(symbol);
                ranges[key].push_back({groupBits, u8(charBits(f, symbol))});
            }
            groupBits += static_cast<u32>(slotBits(f, symbol));
        }
        groupBits += static_cast<u32>(f.padding);
        for (const char symbol : order) {
            ExpectedChannel c;
            c.role = roleOf(symbol), c.type = f.type, c.bits = u8(charBits(f, symbol));
            c.groupColumns = u32(frequency[static_cast<unsigned char>(symbol)]);
            c.columnsPerSample = u32(f.columns) / c.groupColumns;
            c.rowsPerSample = (symbol == 'U' || symbol == 'V') ? u32(f.chromaRows) : 1U;
            c.part = int(p), c.symbol = symbol, c.groupStepBits = groupBits;
            c.ranges = std::move(ranges[static_cast<unsigned char>(symbol)]);
            result.push_back(std::move(c));
        }
    }
    return result;
}
struct Rng { u64 state = 0U; u64 next() { return state = state * 6364136223846793005ULL + 1442695040888963407ULL; } };
struct SampleValue { u64 code = 0U; double number = 0.0; };
u64 doubleBits(const double value) { u64 bits = 0U; std::memcpy(&bits, &value, sizeof(bits)); return bits; }
u32 floatBits(const float value) { u32 bits = 0U; std::memcpy(&bits, &value, sizeof(bits)); return bits; }
std::vector<std::vector<SampleValue>> generateValues(const std::vector<ExpectedChannel>& channels,
                                                      const int width, const int height, const u64 seedBase) {
    std::vector<std::vector<SampleValue>> result;
    for (usize channelIndex = 0U; channelIndex < channels.size(); ++channelIndex) {
        const auto& c = channels[channelIndex];
        const usize count = usize(width / int(c.columnsPerSample)) * (height / int(c.rowsPerSample));
        Rng rng{seedBase ^ (u64(channelIndex + 1U) * 0x9E3779B97F4A7C15ULL)};
        std::vector<SampleValue> values(count); const u64 mask = maskForBits(c.bits);
        for (usize i = 0U; i < count; ++i) {
            const u64 random = rng.next(); SampleValue v;
            if (c.type == GraphicsSampleType::Unsigned) {
                v.code = i == 0U ? 0U : i == 1U ? mask : random & mask; v.number = double(v.code);
            } else if (c.type == GraphicsSampleType::Signed) {
                v.code = i == 0U ? 0U : i == 1U ? mask : i == 2U ? (u64{1U} << (c.bits - 1U)) : random & mask;
                v.number = signedValue(v.code, c.bits);
            } else if (c.bits == 32U) {
                const float number = i == 0U ? 0.0F : i == 1U ? 1.25F : i == 2U ? -2.5F
                    : static_cast<float>(i64(random % 2000001ULL) - 1000000) / 64.0F;
                v.code = floatBits(number), v.number = double(number);
            } else {
                const double number = i == 0U ? 0.0 : i == 1U ? 1.25 : i == 2U ? -2.5
                    : double(i64(random % 2000001ULL) - 1000000) / 128.0;
                v.code = doubleBits(number), v.number = number;
            }
            values[i] = v;
        }
        result.push_back(std::move(values));
    }
    return result;
}
void setBitLSB(std::vector<u8>& bytes, const u64 bit, const bool one) { if (one) bytes[usize(bit / 8U)] |= static_cast<u8>(1U << (bit % 8U)); }
void writeBitsLSB(std::vector<u8>& bytes, const u64 bitPosition, const u64 code, const int bits) {
    for (int i = 0; i < bits; ++i) setBitLSB(bytes, bitPosition + u64(i), ((code >> i) & 1ULL) != 0U);
}
void writeWord(std::vector<u8>& bytes, const usize bytePosition, const u64 code, const int wordBits, const bool bigEndian) {
    const int count = wordBits / 8;
    for (int i = 0; i < count; ++i) bytes[bytePosition + usize(i)] = static_cast<u8>((code >> (bigEndian ? (count - 1 - i) * 8 : i * 8)) & 0xFFU);
}
int channelIndexFor(const std::vector<ExpectedChannel>& channels, const int part, const char symbol) {
    for (usize i = 0U; i < channels.size(); ++i)
        if (channels[i].part == part && channels[i].symbol == symbol) return int(i);
    require(false, "the encoder has no channel for a plane symbol");
    return -1;
}
struct PlaneSlot { char symbol = 0; u32 offset = 0U, occurrenceIndex = 0U, occurrenceCount = 0U; int bits = 0; };
std::vector<PlaneSlot> planeSlots(const TestFormat& f, const std::string& plane) {
    std::vector<int> counts(256, 0), seen(256, 0);
    for (const char symbol : plane) if (symbol != 'x') ++counts[static_cast<unsigned char>(symbol)];
    std::vector<PlaneSlot> slots;
    u32 offset = 0U;
    for (const char symbol : plane) {
        if (symbol != 'x') { const auto key = static_cast<unsigned char>(symbol);
            slots.push_back({symbol, offset, u32(seen[key]++), u32(counts[key]), charBits(f, symbol)}); }
        offset += static_cast<u32>(slotBits(f, symbol));
    }
    return slots;
}
struct EncodedStandard {
    std::vector<std::vector<u8>> parts;
    std::vector<ExpectedChannel> channels;
    std::vector<std::vector<SampleValue>> values;
    std::vector<int> partStrideBits, partRows;
};
EncodedStandard encodeStandard(const TestFormat& f, const int width, const int height, const int padBytes = 0,
    const bool bigEndian = false, const int firstBitOffset = 0, const bool continuous = false) {
    const auto planes = splitPlanes(f.samples); const usize planeCount = planes.size();
    EncodedStandard e; e.partStrideBits.resize(planeCount); e.partRows.resize(planeCount);
    std::vector<int> activeRowBits(planeCount);
    for (usize p = 0U; p < planeCount; ++p) {
        const std::string& plane = planes[p];
        if (f.packing == TestPacking::GigePairs) activeRowBits[p] = width / 2 * 24;
        else {
            u32 groupBits = static_cast<u32>(f.padding);
            for (const char symbol : plane) groupBits += static_cast<u32>(slotBits(f, symbol));
            activeRowBits[p] = width / f.columns * int(groupBits);
        }
        const bool chroma = f.chromaRows > 1 && (plane.find('U') != std::string::npos || plane.find('V') != std::string::npos);
        e.partRows[p] = chroma ? height / f.chromaRows : height;
        e.partStrideBits[p] = continuous ? activeRowBits[p] : ((firstBitOffset + activeRowBits[p] + 7) / 8 + padBytes) * 8;
    }
    e.channels = expectedChannels(f);
    e.values = generateValues(e.channels, width, height, u64(f.bits) * 0x100000001B3ULL + u64(f.columns));
    e.parts.resize(planeCount);
    for (usize p = 0U; p < planeCount; ++p) {
        const std::string& plane = planes[p];
        const int rows = e.partRows[p], strideBytes = e.partStrideBits[p] / 8; auto& bytes = e.parts[p];
        if (continuous) {
            require(f.packing == TestPacking::Bits, "continuous encoder supports packed bits");
            bytes.assign(static_cast<usize>((firstBitOffset + activeRowBits[p] * rows + 7) / 8), 0U);
        } else {
            bytes.assign(static_cast<usize>(strideBytes) * rows, padBytes > 0 ? u8{0xFFU} : u8{0U});
            if (padBytes > 0) {
                const int activeBytes = (firstBitOffset + activeRowBits[p] + 7) / 8;
                for (int y = 0; y < rows; ++y)
                    std::fill_n(bytes.begin() + static_cast<std::ptrdiff_t>(usize(y) * strideBytes), activeBytes, u8{0U});
            }
        }
        if (f.packing == TestPacking::GigePairs) {
            const int channelIndex = channelIndexFor(e.channels, int(p), plane[0]);
            const int lowBits = f.bits - 8;
            const u64 lowMask = maskForBits(lowBits);
            for (int y = 0; y < rows; ++y)
                for (int x = 0; x < width; x += 2) {
                    const auto& first = e.values[usize(channelIndex)][usize(y) * width + x];
                    const auto& second = e.values[usize(channelIndex)][usize(y) * width + x + 1];
                    const usize at = usize(y) * strideBytes + usize(x / 2) * 3U;
                    bytes[at] = static_cast<u8>((first.code >> lowBits) & 0xFFU);
                    bytes[at + 1U] = static_cast<u8>(((first.code & lowMask) | ((second.code & lowMask) << 4U)) & 0xFFU);
                    bytes[at + 2U] = static_cast<u8>((second.code >> lowBits) & 0xFFU);
                }
            continue;
        }
        const auto slots = planeSlots(f, plane);
        u32 groupBits = static_cast<u32>(f.padding);
        for (const char symbol : plane) groupBits += static_cast<u32>(slotBits(f, symbol));
        const int groups = width / f.columns;
        for (int y = 0; y < rows; ++y)
            for (int g = 0; g < groups; ++g)
                for (const auto& slot : slots) {
                    const int channelIndex = channelIndexFor(e.channels, int(p), slot.symbol);
                    const auto& c = e.channels[usize(channelIndex)];
                    const int sampleWidth = width / int(c.columnsPerSample);
                    const int sampleCol = g * int(slot.occurrenceCount) + int(slot.occurrenceIndex);
                    const auto& value = e.values[usize(channelIndex)][usize(y) * sampleWidth + sampleCol];
                    const u64 rowBit = continuous ? u64(y) * u64(activeRowBits[p]) : u64(y) * u64(strideBytes) * 8U;
                    if (f.packing == TestPacking::Bits) {
                        const u64 bit = firstBitOffset + rowBit + u64(g) * groupBits + slot.offset;
                        writeBitsLSB(bytes, bit, value.code & maskForBits(slot.bits), slot.bits);
                    } else {
                        const usize rowStart = continuous ? 0U : usize(y) * usize(strideBytes);
                        writeWord(bytes, rowStart + (usize(g) * groupBits + slot.offset) / 8U, value.code, f.step, bigEndian);
                    }
                }
    }
    return e;
}
GraphicsSampleComponentLayout standardLayout(const std::string_view authority, const u32 code, const int width,
    const int height, const std::vector<GraphicsSampleExtent>& extents, const std::vector<u64>& strides,
    const GraphicsSampleByteOrder byteOrder, const GraphicsSampleBitOrder bitOrder, const bool continuous = false,
    const u8 firstBitOffset = 0U) {
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{std::string(authority), code, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{u64(width), u64(height)}; layout.parts.resize(extents.size());
    for (usize p = 0U; p < extents.size(); ++p) {
        auto& part = layout.parts[p];
        part.kind = GraphicsSampleStorageKind::Raster; part.extent = extents[p];
        part.raster = GraphicsRasterLayout{continuous ? GraphicsSampleRowBoundary::ImageContinuous
                                                      : GraphicsSampleRowBoundary::LinePadded,
                                           continuous ? std::nullopt : std::optional<u64>{strides[p]}};
        part.byteOrder = byteOrder, part.bitOrder = bitOrder, part.firstBitOffset = firstBitOffset;
    }
    return layout;
}
GraphicsFrame publishComponent(const GraphicsSampleComponentLayout& layout, const std::vector<std::vector<u8>>& parts) {
    std::vector<GraphicsSamplePartSource> sources;
    for (const auto& part : parts) sources.push_back({part.data(), part.size()});
    GraphicsFrameBuilder builder; builder.addSourceComponent("source", layout, sources, "Source", "capture");
    GraphicsResult<GraphicsFrame> result = builder.publish();
    if (!result) reportFailure("publish failed: " + result.reason());
    assert(result);
    GraphicsFrame frame = std::move(result).value();
    if (!frame.isValid()) reportFailure("the published frame is not valid");
    assert(frame.isValid()); return frame;
}
GraphicsFrame publishStandard(const std::string_view authority, const u32 code, const int width, const int height,
    const std::vector<GraphicsSampleExtent>& extents, const std::vector<u64>& strides,
    const GraphicsSampleByteOrder byteOrder, const GraphicsSampleBitOrder bitOrder,
    const std::vector<std::vector<u8>>& parts, const bool continuous = false, const u8 firstBitOffset = 0U) {
    return publishComponent(standardLayout(authority, code, width, height, extents, strides, byteOrder, bitOrder,
        continuous, firstBitOffset), parts);
}
const GraphicsSampleComponent& singleComponent(const GraphicsFrame& frame) { return frame.sourceComponents()[0].payload; }
GraphicsChannelReader openReader(const GraphicsSampleComponent& component, const GraphicsChannelLayout& layout,
                                 const usize index = 0U) {
    GraphicsChannelReader reader(component, layout, index);
    if (!reader) reportFailure(std::string("reader problem: ") + (reader.problem() ? reader.problem() : "unknown"));
    require(static_cast<bool>(reader), "the reader refused a valid channel");
    return reader;
}
bool sameNumber(const double expected, const double got) { return expected == got || (std::isnan(expected) && std::isnan(got)); }
void failValue(const char* const path, const int x, const int y, const double expected, const double got) {
    char message[192]; std::snprintf(message, sizeof(message), "%s(%d,%d): expected %.17g, got %.17g", path, x, y, expected, got);
    reportFailure(message); assert(false);
}
void checkChannel(const GraphicsChannelReader& reader, const Grid& expected) {
    const int width = int(expected.empty() ? 0U : expected.front().size()), height = int(expected.size());
    require(reader.width() == width && reader.height() == height, "reader size differs");
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const auto got = reader.value(x, y);
            if (!got || !sameNumber(expected[usize(y)][usize(x)], *got)) {
                reportFailure("value() differs or is absent");
                assert(got);
                failValue("value", x, y, expected[usize(y)][usize(x)], *got);
            }
        }
    bool visited = false;
    reader.visit([&](const auto& samples) {
        visited = true;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const double want = expected[usize(y)][usize(x)], got = samples(x, y);
                if (!sameNumber(want, got)) failValue("visit", x, y, want, got);
            }
    });
    require(visited, "visit() did not call the body");
    std::vector<double> row(static_cast<usize>(width));
    for (int y = 0; y < height; ++y) {
        require(reader.readRow(y, 0, row.data(), width) != reader.hasWideIntegers(), "readRow<double> must be exact");
        require(reader.readRow(y, 0, row.data(), width, GraphicsSampleConversion::AllowLoss), "readRow<double> failed");
        for (int x = 0; x < width; ++x) {
            const double want = expected[usize(y)][usize(x)];
            if (!sameNumber(want, row[usize(x)])) failValue("readRow<double>", x, y, want, row[usize(x)]);
        }
    }
}
Grid gridFromEncoded(const EncodedStandard& encoded, const usize channelIndex, const int width, const int height) {
    const auto& c = encoded.channels[channelIndex];
    const int sampleWidth = width / int(c.columnsPerSample);
    Grid grid(static_cast<usize>(height), std::vector<double>(static_cast<usize>(width)));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            grid[usize(y)][usize(x)] = encoded.values[channelIndex]
                [usize(y / int(c.rowsPerSample)) * sampleWidth + usize(x / int(c.columnsPerSample))].number;
    return grid;
}
void checkMosaic(const GraphicsChannelLayout& layout, const std::string& colors) {
    const usize side = colors.size() == 16U ? 4U : 2U;
    require(layout.mosaic.has_value(), "the format mosaic is missing");
    if (!layout.mosaic) return;
    const auto& pattern = *layout.mosaic;
    require(pattern.columns == side && pattern.rows == side && pattern.colors.size() == colors.size(),
        "mosaic dimensions or count differ");
    for (usize i = 0U; i < colors.size(); ++i) {
        require(pattern.colors[i] == roleOf(colors[i]) && pattern.at(i % side, i / side) == roleOf(colors[i])
            && pattern.at(i % side + side, i / side + side) == roleOf(colors[i]), "mosaic differs");
    }
}
const char* const kUndescribed[] = {
    "RGB10V1Packed", "RGB12V1Packed", "R10_Deprecated", "G10_Deprecated", "B10_Deprecated",
    "R12_Deprecated", "G12_Deprecated", "B12_Deprecated"};
bool isUndescribed(const std::string_view name) {
    for (const char* const value : kUndescribed) if (name == value) return true;
    return false;
}
usize g_samplesChecked = 0U;
// Without padding, a row is exactly as long as its groups: the shortest distance that must not be refused.
void checkStandardFormat(const GraphicsRegisteredFormat& registered, const int padBytes) {
    char code[24];
    std::snprintf(code, sizeof(code), " 0x%08llX", static_cast<unsigned long long>(registered.code));
    g_context = std::string(registered.authority) + "/" + std::string(registered.name) + code;
    const TestFormat format = deriveFormat(std::string(registered.name));
    constexpr int width = 16, height = 6;
    const EncodedStandard encoded = encodeStandard(format, width, height, padBytes);
    const auto planes = splitPlanes(format.samples);
    std::vector<GraphicsSampleExtent> extents;
    for (usize p = 0U; p < planes.size(); ++p) {
        const bool chroma = format.chromaRows > 1
            && (planes[p].find('U') != std::string::npos || planes[p].find('V') != std::string::npos);
        if (planes.size() == 1U) extents.push_back(GraphicsSampleExtent{u64(width), u64(height)});
        else extents.push_back(GraphicsSampleExtent{u64(chroma ? width / format.columns : width),
            u64(chroma ? height / format.chromaRows : height)});
    }
    std::vector<u64> strides;
    for (const int stride : encoded.partStrideBits) strides.push_back(u64(stride));
    const GraphicsFrame frame = publishStandard(registered.authority, registered.code, width, height, extents, strides,
        format.packing == TestPacking::Words ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::NotApplicable,
        GraphicsSampleBitOrder::LeastSignificantFirst, encoded.parts);
    const auto& component = singleComponent(frame);
    require(component.partBytes.size() == encoded.parts.size(), "component part count differs");
    for (usize p = 0U; p < encoded.parts.size(); ++p)
        require(component.partBytes[p].size() == encoded.parts[p].size()
            && std::memcmp(component.partBytes[p].data(), encoded.parts[p].data(), encoded.parts[p].size()) == 0,
            "the builder changed the source bytes");
    const GraphicsChannelLayout layout = graphicsChannelLayout(component.layout);
    if (layout.problem != nullptr) reportFailure(std::string("layout problem: ") + layout.problem);
    require(layout.problem == nullptr && layout.width == u64(width) && layout.height == u64(height)
        && layout.channels.size() == encoded.channels.size(), "standard layout metadata differs");
    require(format.mosaic.empty() != layout.mosaic.has_value(), "mosaic presence differs");
    if (!format.mosaic.empty()) checkMosaic(layout, format.mosaic);
    for (usize i = 0U; i < layout.channels.size(); ++i) {
        const auto& expected = encoded.channels[i];
        const auto& actual = layout.channels[i];
        require(actual.role == expected.role && actual.type == expected.type && actual.bits == expected.bits
            && actual.columnsPerSample == expected.columnsPerSample && actual.rowsPerSample == expected.rowsPerSample,
            "channel description differs");
        const GraphicsChannelReader reader = openReader(component, layout, i);
        require(reader.channel().role == actual.role && reader.channel().bits == actual.bits, "reader channel differs");
        require(reader.isComplete(), "a complete standard image is incomplete");
        checkChannel(reader, gridFromEncoded(encoded, i, width, height));
        g_samplesChecked += usize(width) * height;
    }
}
struct OpaqueFixture { std::vector<std::vector<u8>> parts; GraphicsSampleComponentLayout layout; };
OpaqueFixture opaqueFixture(const int width, const int height, std::vector<std::vector<u8>> parts) {
    OpaqueFixture result;
    result.parts = std::move(parts);
    result.layout.extent = GraphicsSampleExtent{u64(width), u64(height)};
    result.layout.parts.resize(result.parts.size());
    for (auto& part : result.layout.parts) part.kind = GraphicsSampleStorageKind::Opaque, part.extent = result.layout.extent;
    return result;
}
GraphicsSamplePosition position(const u32 part, const u64 firstBit, const u64 groupStepBits, const u32 groupColumns,
    std::vector<GraphicsBitRange> ranges, const i64 rowStepBits, const int wordBits = 8,
    const GraphicsSampleByteOrder byteOrder = GraphicsSampleByteOrder::LittleEndian,
    const GraphicsSampleBitOrder bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst) {
    return GraphicsSamplePosition{part, firstBit, groupStepBits, groupColumns, std::move(ranges), rowStepBits,
                                  static_cast<u8>(wordBits), byteOrder, bitOrder};
}
GraphicsChannel makeChannel(const GraphicsChannelRole role, const GraphicsSampleType type, const int bits,
    GraphicsSamplePosition pos, const u32 columnsPerSample = 1U, const u32 rowsPerSample = 1U) {
    return GraphicsChannel{role, type, static_cast<u8>(bits), columnsPerSample, rowsPerSample, std::move(pos)};
}
GraphicsChannelLayout singleLayout(const int width, const int height, GraphicsChannel channel) {
    GraphicsChannelLayout layout;
    layout.width = u64(width), layout.height = u64(height), layout.channels.push_back(std::move(channel));
    return layout;
}
struct HandFixture {
    GraphicsFrame frame;
    GraphicsChannelLayout channels;
    const GraphicsSampleComponent& component() const { return singleComponent(frame); }
    GraphicsChannelReader reader(const usize index = 0U) const { return openReader(component(), channels, index); }
};
HandFixture makeHand(const int width, const int height, std::vector<std::vector<u8>> parts, GraphicsChannelLayout layout) {
    OpaqueFixture fixture = opaqueFixture(width, height, std::move(parts));
    return HandFixture{publishComponent(fixture.layout, fixture.parts), std::move(layout)};
}
HandFixture makeHandSingle(const int width, const int height, std::vector<u8> bytes, const GraphicsChannel& channel) {
    return makeHand(width, height, {std::move(bytes)}, singleLayout(width, height, channel));
}
struct NamedFixture {
    GraphicsFrame frame;
    GraphicsChannelLayout layout;
    EncodedStandard encoded;
    const GraphicsSampleComponent& component() const { return singleComponent(frame); }
    GraphicsChannelReader reader(const usize index = 0U) const { return openReader(component(), layout, index); }
};
NamedFixture makeNamed(const char* const name, const u32 code, const int width, const int height, const int padBytes = 0,
    const bool bigEndian = false, const int firstBitOffset = 0, const bool continuous = false) {
    const TestFormat format = deriveFormat(name);
    EncodedStandard encoded = encodeStandard(format, width, height, padBytes, bigEndian, firstBitOffset, continuous);
    std::vector<GraphicsSampleExtent> extents;
    std::vector<u64> strides;
    for (usize p = 0U; p < encoded.parts.size(); ++p) {
        extents.push_back(GraphicsSampleExtent{u64(width), u64(height)});
        strides.push_back(u64(encoded.partStrideBits[p]));
    }
    const auto order = bigEndian ? GraphicsSampleByteOrder::BigEndian
        : format.packing == TestPacking::Words ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::NotApplicable;
    GraphicsFrame frame = publishStandard(GraphicsFormatAuthority::Pfnc, code, width, height, extents, strides, order,
        GraphicsSampleBitOrder::LeastSignificantFirst, encoded.parts, continuous, static_cast<u8>(firstBitOffset));
    const GraphicsChannelLayout layout = graphicsChannelLayout(singleComponent(frame).layout);
    require(layout.problem == nullptr, "named layout has a problem");
    return NamedFixture{std::move(frame), layout, std::move(encoded)};
}
template <typename T>
void checkView(const GraphicsChannelReader& reader, const Grid& expected, const std::ptrdiff_t columnStep, const std::ptrdiff_t rowStep) {
    const auto view = reader.view<T>();
    require(view.has_value(), "an expected native view is absent");
    if (!view) return;
    const int width = static_cast<int>(expected.front().size()), height = static_cast<int>(expected.size());
    require(view->width == width && view->height == height && view->columnStep == columnStep && view->rowStep == rowStep,
        "view size or steps differ");
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            require(double((*view)(x, y)) == expected[usize(y)][usize(x)], "view value differs");
}
template <typename T>
void expectNoView(const GraphicsChannelReader& reader) {
    require(!reader.view<T>().has_value(), "an unexpected native view is present");
}
void testHandWrittenLayouts() {
    g_context = "hand-written positions";
    constexpr int width = 4, height = 3;
    constexpr std::uint16_t codes[height][width] = {
        {0x1001, 0x2002, 0x3003, 0x4004}, {0x5005, 0x6006, 0x7007, 0x8008}, {0x9009, 0xA00A, 0xB00B, 0xC00C}};
    std::vector<u8> bottomBytes(usize(width) * height * 2U); Grid bottomExpected(height, std::vector<double>(width));
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
            const std::uint16_t code = codes[y][x];
            const usize at = (usize(height - 1 - y) * width + x) * 2U;
            bottomBytes[at] = static_cast<u8>(code & 0xFFU), bottomBytes[at + 1U] = static_cast<u8>(code >> 8);
            bottomExpected[usize(y)][usize(x)] = code; }
    const int rowBits = width * 16;
    auto bottom = makeHandSingle(width, height, bottomBytes, makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 16, position(0U, u64((height - 1) * rowBits), 16U, 1U, {{0U, 16U}}, -rowBits, 16)));
    const auto bottomReader = bottom.reader();
    checkChannel(bottomReader, bottomExpected); checkView<std::uint16_t>(bottomReader, bottomExpected, 1, -width);
    constexpr std::uint16_t leftValues[] = {0xABC, 0x001, 0xFFF, 0x4D2}; std::vector<u8> leftBytes(8U);
    for (int x = 0; x < 4; ++x) {
        const auto word = static_cast<std::uint16_t>(leftValues[x] << 4);
        leftBytes[usize(x) * 2U] = static_cast<u8>(word & 0xFFU), leftBytes[usize(x) * 2U + 1U] = static_cast<u8>(word >> 8);
    }
    auto left = makeHandSingle(4, 1, leftBytes, makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 12, position(0U, 4U, 16U, 1U, {{0U, 12U}}, 16, 16)));
    checkChannel(left.reader(), {{leftValues[0], leftValues[1], leftValues[2], leftValues[3]}});
    expectNoView<std::uint16_t>(left.reader());
    constexpr int msbBits = 12; constexpr std::uint16_t msbValues[3] = {0xABC, 0x123, 0xFFF};
    std::vector<u8> msbBytes((3 * msbBits + 7) / 8, 0U); u64 cursor = 0U;
    for (int x = 0; x < 3; ++x)
        for (int i = msbBits - 1; i >= 0; --i) {
            if ((msbValues[x] >> i) & 1U) msbBytes[usize(cursor / 8U)] |= static_cast<u8>(1U << (7U - cursor % 8U));
            ++cursor;
        }
    auto msb = makeHandSingle(3, 1, msbBytes, makeChannel(GraphicsChannelRole::Mono, GraphicsSampleType::Unsigned,
        msbBits, position(0U, 0U, msbBits, 1U, {{0U, 12U}}, msbBits, 8, GraphicsSampleByteOrder::LittleEndian,
            GraphicsSampleBitOrder::MostSignificantFirst)));
    checkChannel(msb.reader(), {{msbValues[0], msbValues[1], msbValues[2]}});
    constexpr int rgbWidth = 3, rgbHeight = 2;
    constexpr u8 colors[rgbHeight][rgbWidth][3] = {
        {{19, 71, 203}, {0, 255, 17}, {234, 43, 99}}, {{110, 7, 65}, {35, 129, 254}, {8, 90, 170}}};
    constexpr std::array<GraphicsChannelRole, 3> rgbRoles{
        GraphicsChannelRole::Red, GraphicsChannelRole::Green, GraphicsChannelRole::Blue};
    const auto rgbGrid = [&](const int c) {
        Grid grid(rgbHeight, std::vector<double>(rgbWidth));
        for (int y = 0; y < rgbHeight; ++y)
            for (int x = 0; x < rgbWidth; ++x) grid[usize(y)][usize(x)] = colors[y][x][c];
        return grid;
    };
    const int rgbRowBytes = rgbWidth * 3; std::vector<u8> pixelBytes(usize(rgbRowBytes) * rgbHeight);
    for (int y = 0; y < rgbHeight; ++y)
        for (int x = 0; x < rgbWidth; ++x)
            for (int c = 0; c < 3; ++c) pixelBytes[usize(y) * rgbRowBytes + x * 3 + c] = colors[y][x][c];
    GraphicsChannelLayout pixelLayout; pixelLayout.width = rgbWidth, pixelLayout.height = rgbHeight;
    for (int c = 0; c < 3; ++c)
        pixelLayout.channels.push_back(makeChannel(rgbRoles[usize(c)], GraphicsSampleType::Unsigned, 8,
            position(0U, u64(c * 8), 24U, 1U, {{0U, 8U}}, rgbRowBytes * 8)));
    auto pixelFx = makeHand(rgbWidth, rgbHeight, {pixelBytes}, std::move(pixelLayout));
    for (int c = 0; c < 3; ++c) checkChannel(pixelFx.reader(usize(c)), rgbGrid(c));
    const int rgbRowBits = rgbWidth * 3 * 8; std::vector<u8> lineBytes(usize(rgbWidth) * 3U * rgbHeight);
    for (int y = 0; y < rgbHeight; ++y)
        for (int c = 0; c < 3; ++c)
            for (int x = 0; x < rgbWidth; ++x)
                lineBytes[usize(y) * rgbWidth * 3U + usize(c) * rgbWidth + x] = colors[y][x][c];
    GraphicsChannelLayout lineLayout; lineLayout.width = rgbWidth, lineLayout.height = rgbHeight;
    for (int c = 0; c < 3; ++c)
        lineLayout.channels.push_back(makeChannel(rgbRoles[usize(c)], GraphicsSampleType::Unsigned, 8,
            position(0U, u64(c * rgbWidth * 8), 8U, 1U, {{0U, 8U}}, rgbRowBits)));
    auto lineFx = makeHand(rgbWidth, rgbHeight, {lineBytes}, std::move(lineLayout));
    for (int c = 0; c < 3; ++c) checkChannel(lineFx.reader(usize(c)), rgbGrid(c));
    constexpr std::uint16_t halfCodes[] = {0x3C00U, 0xC100U, 0x0001U, 0x7C00U, 0x7E00U}; std::vector<u8> halfBytes(10U);
    for (int x = 0; x < 5; ++x)
        halfBytes[usize(x) * 2U] = static_cast<u8>(halfCodes[x] & 0xFFU), halfBytes[usize(x) * 2U + 1U] = static_cast<u8>(halfCodes[x] >> 8);
    auto half = makeHandSingle(5, 1, halfBytes, makeChannel(GraphicsChannelRole::Mono, GraphicsSampleType::Float, 16,
        position(0U, 0U, 16U, 1U, {{0U, 16U}}, 16, 16)));
    checkChannel(half.reader(), {{1.0, -2.5, std::ldexp(1.0, -24), std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN()}});
    constexpr int signedBits = 5, signedValues[5] = {-16, -1, 0, 1, 15}; std::vector<u8> signedBytes((5 * signedBits + 7) / 8, 0U);
    for (int x = 0; x < 5; ++x) writeBitsLSB(signedBytes, u64(x * signedBits), u64(signedValues[x]) & 0x1FU, signedBits);
    auto signedFx = makeHandSingle(5, 1, signedBytes, makeChannel(GraphicsChannelRole::Mono, GraphicsSampleType::Signed,
        signedBits, position(0U, 0U, signedBits, 1U, {{0U, 5U}}, signedBits)));
    checkChannel(signedFx.reader(), {{-16.0, -1.0, 0.0, 1.0, 15.0}});
    constexpr std::uint16_t rangeValues[] = {0xFFFFU, 0x1234U, 0x8001U}; std::vector<u8> rangeBytes(9U, 0U);
    for (int x = 0; x < 3; ++x) {
        rangeBytes[usize(x) * 3U] = static_cast<u8>(rangeValues[x] & 0x0FU);
        rangeBytes[usize(x) * 3U + 1U] = static_cast<u8>((rangeValues[x] >> 4U) & 0x3FU);
        rangeBytes[usize(x) * 3U + 2U] = static_cast<u8>((rangeValues[x] >> 10U) & 0x3FU);
    }
    auto rangeFx = makeHandSingle(3, 1, rangeBytes, makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 16, position(0U, 0U, 24U, 1U, {{0U, 4U}, {8U, 6U}, {16U, 6U}}, 24)));
    checkChannel(rangeFx.reader(), {{rangeValues[0], rangeValues[1], rangeValues[2]}});
    // Groups of four columns in the order 0, 2, 1, 3; the part is exactly as long as the samples.
    constexpr u8 logical[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    const std::vector<u8> groupBytes{logical[0], logical[2], logical[1], logical[3], logical[4], logical[6], logical[5], logical[7]};
    auto groupFx = makeHandSingle(8, 1, groupBytes, makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 8, position(0U, 0U, 32U, 4U, {{0U, 8U}, {16U, 8U}, {8U, 8U}, {24U, 8U}}, 64)));
    checkChannel(groupFx.reader(), {{10, 20, 30, 40, 50, 60, 70, 80}});
    // Groups of three columns in the order 0, 2, 1: not a power of two.
    auto threeFx = makeHandSingle(9, 1, {10, 30, 20, 40, 60, 50, 70, 90, 80}, makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 8, position(0U, 0U, 24U, 3U, {{0U, 8U}, {16U, 8U}, {8U, 8U}}, 72)));
    checkChannel(threeFx.reader(), {{10, 20, 30, 40, 50, 60, 70, 80, 90}});
    // One sample for all pixels, shared by more columns than a shift of the column can count together with the group.
    std::vector<GraphicsBitRange> manyRanges(4U, GraphicsBitRange{0U, 8U});
    auto sharedFx = makeHandSingle(3, 1, {77, 0, 0, 0, 0, 0, 0, 0}, makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 8, position(0U, 0U, 32U, 4U, manyRanges, 32), 1U << 30U));
    checkChannel(sharedFx.reader(), {{77, 77, 77}});
    // Two ranges in groups from the bottom up. The last row begins before the part, but its samples do not.
    auto splitFx = makeHandSingle(1, 2, {0xA5, 0x3C, 0x7E, 0, 0, 0, 0, 0, 0}, makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 12, position(0U, 0U, 24U, 1U, {{12U, 4U}, {16U, 8U}}, -8)));
    checkChannel(splitFx.reader(), {{0x7E3}, {0x3CA}});
    // The same two ranges in every column, except that their sizes are exchanged in the second one.
    auto unequalFx = makeHandSingle(2, 1, {0xA5, 0x3C, 0x7E, 0, 0, 0, 0, 0, 0}, makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 12, position(0U, 0U, 24U, 2U, {{0U, 4U}, {4U, 8U}, {12U, 8U}, {20U, 4U}}, 24)));
    checkChannel(unequalFx.reader(), {{0xCA5, 0x7E3}});
}
// Rows that share a group of samples are one long row, so the expected bytes come from an image with that one row.
void testRowsThatShareGroups() {
    struct Shared { const char* name; u32 code; int width, height; usize missingEnd; };
    for (const auto& item : std::array<Shared, 7>{
             Shared{"Mono12Packed", 0x010C0006U, 3, 2, 0U}, Shared{"Mono12Packed", 0x010C0006U, 5, 3, 1U},
             Shared{"Mono10Packed", 0x010C0004U, 1, 5, 1U}, Shared{"Mono12Packed", 0x010C0006U, 4, 2, 0U},
             Shared{"YUV422_8", 0x02100032U, 3, 3, 0U}, Shared{"YCbCr422_8", 0x0210003BU, 5, 2, 0U},
             Shared{"Mono12p", 0x010C0047U, 3, 3, 0U}}) {
        g_context = std::string("rows sharing groups ") + item.name;
        const TestFormat format = deriveFormat(item.name);
        const int pixels = item.width * item.height;
        auto encoded = encodeStandard(format, pixels + pixels % 2, 1);
        // The end that belongs to no pixel of the image does not have to be there.
        encoded.parts[0].resize(encoded.parts[0].size() - item.missingEnd);
        const auto publish = [&] {
            return publishStandard((std::string(item.name).find("Packed") != std::string::npos ? GraphicsFormatAuthority::GigEVision
                                                                                    : GraphicsFormatAuthority::Pfnc), item.code, item.width, item.height,
                {GraphicsSampleExtent{u64(item.width), u64(item.height)}}, {0U}, GraphicsSampleByteOrder::NotApplicable,
                GraphicsSampleBitOrder::LeastSignificantFirst, encoded.parts, true);
        };
        const GraphicsFrame frame = publish();
        const auto& component = singleComponent(frame);
        const auto layout = graphicsChannelLayout(component.layout);
        require(layout.problem == nullptr && layout.channels.size() == encoded.channels.size(), "shared rows have a problem");
        for (usize i = 0U; i < layout.channels.size(); ++i) {
            const Grid line = gridFromEncoded(encoded, i, pixels + pixels % 2, 1);
            Grid expected(usize(item.height), std::vector<double>(usize(item.width)));
            for (int p = 0; p < pixels; ++p) expected[usize(p / item.width)][usize(p % item.width)] = line[0][usize(p)];
            const auto reader = openReader(component, layout, i);
            require(reader.isComplete(), "shared rows are incomplete");
            checkChannel(reader, expected);
        }
        // Without the bytes of the last pixel, only that pixel is missing.
        encoded.parts[0].resize((usize(pixels - 1) * usize(format.packing == TestPacking::Bytes ? 16 : 12)) / 8U);
        const GraphicsFrame shorter = publish();
        const auto shorterLayout = graphicsChannelLayout(singleComponent(shorter).layout);
        const auto reader = openReader(singleComponent(shorter), shorterLayout);
        require(!reader.isComplete() && !reader.value(item.width - 1, item.height - 1), "a missing pixel was read");
        require(reader.value(0, 0).has_value(), "a present pixel was not read");
    }
    // Samples that also belong to several rows cannot be one long row.
    GraphicsChannel channel = makeChannel(GraphicsChannelRole::Mono, GraphicsSampleType::Unsigned, 8,
        position(0U, 0U, 8U, 1U, {}, 0));
    channel.position->continuousRows = true;
    require(graphics_frame_detail::channelProblem(channel, *channel.position) == nullptr, "shared rows were refused");
    channel.rowsPerSample = 2U;
    require(graphics_frame_detail::channelProblem(channel, *channel.position) != nullptr,
        "shared rows with samples of two rows were accepted");
}
void testPackingVariants() {
    g_context = "packing variants";
    for (const auto& item : std::array<std::pair<const char*, u32>, 2>{{{"Mono10p", 0x010A0046U}, {"Mono1p", 0x01010037U}}}) {
        const int width = std::string(item.first) == "Mono10p" ? 5 : 11;
        g_context = std::string("continuous ") + item.first;
        auto fx = makeNamed(item.first, item.second, width, 3, 0, false, 0, true);
        const auto reader = fx.reader();
        require(reader.isComplete(), "continuous layout is incomplete");
        checkChannel(reader, gridFromEncoded(fx.encoded, 0U, width, 3));
    }
    {
        g_context = "firstBitOffset packed";
        auto fx = makeNamed("Mono10p", 0x010A0046U, 8, 2, 1, false, 3);
        const auto reader = fx.reader();
        require(reader.isComplete(), "offset layout is incomplete");
        checkChannel(reader, gridFromEncoded(fx.encoded, 0U, 8, 2));
    }
    struct BigEndian { const char* name; u32 code; int width, height; int view; };
    for (const auto& item : std::array<BigEndian, 3>{
             BigEndian{"Mono10", 0x01100003U, 5, 2, 16}, BigEndian{"Mono32f", 0x0120012FU, 4, 2, 32},
             BigEndian{"RGB16", 0x02300033U, 3, 2, 16}}) {
        // Rows with an odd number of bytes begin between the words of the first row.
        for (const int padBytes : {0, 3}) {
            g_context = std::string("big-endian ") + item.name + (padBytes != 0 ? " with padding" : "");
            auto fx = makeNamed(item.name, item.code, item.width, item.height, padBytes, true);
            require(fx.layout.channels.size() == fx.encoded.channels.size(), "big-endian channel count differs");
            for (usize i = 0U; i < fx.layout.channels.size(); ++i) {
                const auto reader = fx.reader(i);
                require(reader.isComplete(), "big-endian reader is incomplete");
                checkChannel(reader, gridFromEncoded(fx.encoded, i, item.width, item.height));
                if (item.view == 16) expectNoView<std::uint16_t>(reader);
                else if (item.view == 32) expectNoView<float>(reader);
            }
        }
    }
}
void checkInvalidLayout(const GraphicsSampleComponent& component, const GraphicsChannelLayout& layout, const std::string& where) {
    g_context = where;
    require(layout.problem != nullptr && *layout.problem != '\0', "expected a problem text");
    for (const auto& channel : layout.channels) require(!channel.position.has_value(), "an invalid layout kept a channel position");
    const usize indices = layout.channels.empty() ? 1U : layout.channels.size();
    for (usize i = 0U; i < indices; ++i) {
        const GraphicsChannelReader reader(component, layout, i);
        require(!reader && reader.problem() != nullptr && *reader.problem() != '\0'
            && reader.width() == 0 && reader.height() == 0, "an invalid reader is open or has no problem");
        require(!reader.value(0, 0).has_value(), "an invalid reader returned a value");
        bool called = false;
        reader.visit([&](const auto&) { called = true; });
        require(!called, "an invalid reader called the visit body");
        double output[4] = {};
        require(!reader.readRow(0, 0, output, 4) && !reader.view<double>().has_value(), "an invalid reader read data");
    }
}
GraphicsSampleComponentLayout singleRaster(const u32 code, const int width, const int height,
    const std::optional<u64> strideBits, const GraphicsSampleByteOrder byteOrder, const GraphicsSampleBitOrder bitOrder) {
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{u64(width), u64(height)};
    layout.parts.resize(1U);
    auto& part = layout.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster, part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, strideBits};
    part.byteOrder = byteOrder, part.bitOrder = bitOrder;
    return layout;
}
void requireBytes(const GraphicsSampleComponent& component, const std::vector<u8>& bytes) {
    require(component.partBytes[0].size() == bytes.size()
        && std::memcmp(component.partBytes[0].data(), bytes.data(), bytes.size()) == 0, "the bytes changed or were lost");
}
void testMissingOrContradictoryFacts() {
    const auto invalid = [](const char* const where, const GraphicsSampleComponentLayout& layout, const std::vector<u8>& bytes) {
        g_context = where;
        const GraphicsFrame frame = publishComponent(layout, {bytes});
        const auto& component = singleComponent(frame);
        checkInvalidLayout(component, graphicsChannelLayout(component.layout), where);
        requireBytes(component, bytes);
    };
    invalid("no row distance", singleRaster(0x01080001U, 4, 2, std::nullopt, GraphicsSampleByteOrder::NotApplicable,
        GraphicsSampleBitOrder::LeastSignificantFirst), {1, 2, 3, 4, 5, 6, 7, 8});
    invalid("unspecified word byte order", singleRaster(0x01100007U, 4, 1, 64U, GraphicsSampleByteOrder::Unspecified,
        GraphicsSampleBitOrder::LeastSignificantFirst), {0x34, 0x12, 0x78, 0x56, 0xBC, 0x9A, 0xF0, 0xDE});
    invalid("MSB packed contradiction", singleRaster(0x010C0047U, 4, 1, 48U, GraphicsSampleByteOrder::NotApplicable,
        GraphicsSampleBitOrder::MostSignificantFirst), {0x9A, 0xBC, 0xDE, 0xF0, 0x12, 0x34});
    invalid("wrong plane count", singleRaster(0x02180021U, 4, 2, 32U, GraphicsSampleByteOrder::NotApplicable,
        GraphicsSampleBitOrder::LeastSignificantFirst), std::vector<u8>(8U, 0x5AU));
    {
        auto layout = singleRaster(0x01080001U, 4, 2, 32U, GraphicsSampleByteOrder::NotApplicable, GraphicsSampleBitOrder::LeastSignificantFirst);
        layout.extent.reset(), layout.parts[0].extent.reset();
        invalid("missing size", layout, {1, 2, 3, 4, 5, 6, 7, 8});
    }
    {
        g_context = "unknown vendor format";
        auto layout = singleRaster(0x01080001U, 4, 1, 32U, GraphicsSampleByteOrder::NotApplicable, GraphicsSampleBitOrder::NotApplicable);
        layout.format = GraphicsFormatIdentity{"Vendor", 0x81000001ULL, std::nullopt, "Acme"};
        const std::vector<u8> bytes{1, 2, 3, 4};
        const GraphicsFrame frame = publishComponent(layout, {bytes});
        const auto& component = singleComponent(frame);
        const auto channels = graphicsChannelLayout(component.layout);
        checkInvalidLayout(component, channels, "unknown vendor format");
        require(channels.channels.empty(), "an unknown format produced channels");
        requireBytes(component, bytes);
    }
    {
        auto layout = singleRaster(0x01080001U, 4, 2, std::nullopt, GraphicsSampleByteOrder::Unspecified, GraphicsSampleBitOrder::Unspecified);
        layout.parts[0].kind = GraphicsSampleStorageKind::Encoded, layout.parts[0].raster.reset();
        layout.parts[0].encoding = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTLPayloadType, 5U, std::nullopt, {}};
        invalid("encoded part", layout, std::vector<u8>(16U, 0xA5U));
    }
    {
        // An odd width ends inside a group: five samples of Mono12Packed need 60 bits, not the 48 of two groups.
        auto packed = singleRaster(0x010C0006U, 5, 2, 48U, GraphicsSampleByteOrder::NotApplicable, GraphicsSampleBitOrder::LeastSignificantFirst);
        packed.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GigEVision, 0x010C0006U, std::nullopt, {}};
        std::vector<u8> bytes(16U, 0U);
        for (const usize row : {usize{0U}, usize{8U}}) bytes[row + 6U] = 0xAB, bytes[row + 7U] = 0x0C;
        invalid("rows shorter than the last group", packed, bytes);
        packed.parts[0].raster->rowStrideBits = 56U;
        invalid("rows that end inside the last sample", packed, bytes);
        packed.parts[0].raster->rowStrideBits = 64U;
        g_context = "odd width with complete rows";
        const GraphicsFrame frame = publishComponent(packed, {bytes});
        const auto layout = graphicsChannelLayout(singleComponent(frame).layout);
        require(layout.problem == nullptr, "complete rows of an odd width were refused");
        checkChannel(openReader(singleComponent(frame), layout), {{0, 0, 0, 0, 0xABC}, {0, 0, 0, 0, 0xABC}});
    }
    {
        g_context = "odd width of shared chroma";
        const std::vector<u8> bytes(24U, 7U);
        const auto problemAt = [&](const u64 strideBits) {
            const GraphicsFrame frame = publishComponent(singleRaster(0x0210003BU, 5, 2, strideBits,
                GraphicsSampleByteOrder::NotApplicable, GraphicsSampleBitOrder::LeastSignificantFirst), {bytes});
            const auto layout = graphicsChannelLayout(singleComponent(frame).layout);
            const auto red = layout.find(GraphicsChannelRole::ChromaRed);
            require(red.has_value() && layout.channels[*red].position.has_value() == (layout.problem == nullptr),
                "the last chroma sample and the problem disagree");
            return layout.problem != nullptr;
        };
        require(problemAt(80U) && !problemAt(96U), "the last chroma sample does not decide the shortest row");
    }
    {
        g_context = "single row without row distance";
        const GraphicsFrame frame = publishComponent(singleRaster(0x01080001U, 4, 1, std::nullopt,
            GraphicsSampleByteOrder::NotApplicable, GraphicsSampleBitOrder::LeastSignificantFirst), {{10, 20, 30, 40}});
        const auto& component = singleComponent(frame);
        const auto layout = graphicsChannelLayout(component.layout);
        require(layout.problem == nullptr, "a single row without row distance must be readable");
        const auto reader = openReader(component, layout);
        require(reader.isComplete(), "single-row reader is incomplete");
        checkChannel(reader, {{10, 20, 30, 40}});
    }
}
struct TruncationFormat { const char* name; u32 code; int width; };
void checkTruncation(const TruncationFormat& spec) {
    g_context = std::string("truncation ") + spec.name;
    const GraphicsRegisteredFormat* registered = GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, spec.code);
    if (registered == nullptr || std::string(registered->name) != spec.name)
        registered = GraphicsFormatRegistry::find(GraphicsFormatAuthority::GigEVision, spec.code);
    require(registered != nullptr && std::string(registered->name) == spec.name, "truncation test format not registered");
    const TestFormat format = deriveFormat(spec.name); const int width = spec.width;
    const EncodedStandard encoded = encodeStandard(format, width, 1, 0); const auto& full = encoded.parts[0];
    const auto order = format.packing == TestPacking::Words ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::NotApplicable;
    const auto frameFor = [&](const int length) {
        return publishStandard(registered->authority, registered->code, width, 1, {GraphicsSampleExtent{u64(width), 1U}},
            {u64(full.size() * 8U)}, order, GraphicsSampleBitOrder::LeastSignificantFirst,
            {std::vector<u8>(full.begin(), full.begin() + length)});
    };
    {
        const GraphicsFrame frame = frameFor(int(full.size()));
        const auto& component = singleComponent(frame);
        const auto layout = graphicsChannelLayout(component.layout);
        require(layout.problem == nullptr, "full truncation fixture has a layout problem");
        g_context = std::string("truncation full ") + spec.name;
        require(openReader(component, layout).isComplete(), "full truncation fixture is incomplete");
    }
    for (int length = int(full.size()) - 1; length >= 1; --length) {
        g_context = std::string("truncation ") + spec.name + " len " + std::to_string(length);
        const GraphicsFrame frame = frameFor(length);
        const auto& component = singleComponent(frame);
        require(component.partBytes[0].size() == usize(length), "truncated byte span differs");
        const auto layout = graphicsChannelLayout(component.layout);
        require(layout.problem == nullptr && layout.channels.size() == encoded.channels.size(), "truncated layout differs");
        bool someIncomplete = false;
        for (usize channelIndex = 0U; channelIndex < layout.channels.size(); ++channelIndex) {
            const auto& expected = encoded.channels[channelIndex];
            const GraphicsChannelReader reader = openReader(component, layout, channelIndex);
            const auto& values = encoded.values[channelIndex];
            const usize rangesPerSample = expected.ranges.size() / expected.groupColumns;
            std::vector<bool> present(usize(width), false);
            bool anyMissing = false;
            for (int x = 0; x < width; ++x) {
                const int sx = x / int(expected.columnsPerSample), group = sx / int(expected.groupColumns);
                const usize slot = usize(sx) % expected.groupColumns;
                i64 lastEnd = 0;
                for (usize r = 0U; r < rangesPerSample; ++r) {
                    const auto& range = expected.ranges[slot * rangesPerSample + r];
                    const i64 begin = i64(group) * i64(expected.groupStepBits) + range.firstBit;
                    if (begin + range.bits > lastEnd) lastEnd = begin + range.bits;
                }
                present[usize(x)] = lastEnd <= i64(length) * 8;
                if (!present[usize(x)]) anyMissing = true;
                const auto got = reader.value(x, 0);
                const double want = values[usize(sx)].number;
                if (present[usize(x)]) {
                    if (!got || *got != want) failValue("truncated value", x, 0, want, got ? *got : 0.0);
                } else require(!got.has_value(), "a missing sample returned a value");
            }
            require(reader.isComplete() == !anyMissing, "truncated completeness does not match sample presence");
            if (anyMissing) someIncomplete = true; bool visited = false;
            reader.visit([&](const auto& samples) {
                visited = true;
                for (int x = 0; x < width; ++x) {
                    const double got = samples(x, 0), want = values[usize(x / int(expected.columnsPerSample))].number;
                    if (present[usize(x)]) {
                        if (!(got == want)) failValue("truncated visit", x, 0, want, got);
                    } else require(std::isnan(got), "truncated visit missing sample was not NaN");
                }
            });
            require(visited, "truncated visit did not call the body");
            if (expected.type == GraphicsSampleType::Float) {
                std::vector<double> row(usize(width), 0.0);
                require(reader.readRow(0, 0, row.data(), width), "truncated float readRow<double> failed");
                for (int x = 0; x < width; ++x)
                    require(present[usize(x)] ? row[usize(x)] == values[usize(x)].number : std::isnan(row[usize(x)]),
                        "truncated float readRow value differs");
            } else {
                const auto readAs = [&](auto* output) {
                    using T = std::remove_pointer_t<decltype(output)>;
                    std::vector<T> row(static_cast<usize>(width), T{}); const bool ok = reader.readRow(0, 0, row.data(), width);
                    if (anyMissing) require(!ok, "truncated integer readRow succeeded with a missing sample");
                    else for (int x = 0; x < width; ++x)
                        require(ok && double(row[usize(x)]) == values[usize(x / int(expected.columnsPerSample))].number,
                            "truncated integer readRow differs");
                };
                if (expected.bits <= 8U) readAs(static_cast<u8*>(nullptr));
                else if (expected.bits <= 16U) readAs(static_cast<std::uint16_t*>(nullptr));
                else readAs(static_cast<u32*>(nullptr));
            }
        }
        require(someIncomplete, "a truncated part had no incomplete channel");
    }
    if (std::string(spec.name) == "Mono8") {
        g_context = "short part Mono8";
        auto shortFrame = [&](const std::vector<u8>& bytes) {
            const GraphicsFrame frame = publishStandard(GraphicsFormatAuthority::Pfnc, 0x01080001U, 4, 1, {{4, 1}}, {32},
                GraphicsSampleByteOrder::NotApplicable, GraphicsSampleBitOrder::LeastSignificantFirst, {bytes});
            const auto& component = singleComponent(frame);
            const auto layout = graphicsChannelLayout(component.layout);
            require(layout.problem == nullptr, "short Mono8 layout has a problem");
            return std::pair<GraphicsChannelReader, bool>{openReader(component, layout), true};
        };
        auto four = shortFrame({1, 2, 3, 4}); require(four.first.isComplete(), "short complete Mono8 is incomplete");
        checkChannel(four.first, {{1, 2, 3, 4}});
        require(four.first.view<u8>().has_value(), "short complete Mono8 has no view");
        auto three = shortFrame({1, 2, 3}); require(!three.first.isComplete(), "short truncated Mono8 is complete");
        require(three.first.value(2, 0) && *three.first.value(2, 0) == 3.0 && !three.first.value(3, 0).has_value(),
            "short truncated value differs");
        bool called = false;
        three.first.visit([&](const auto& samples) {
            called = true;
            require(samples(2, 0) == 3.0 && std::isnan(samples(3, 0)), "short truncated visit differs");
        });
        require(called, "short truncated visit did not call body");
        u8 out[4] = {};
        require(!three.first.readRow(0, 0, out, 4), "short truncated integer readRow succeeded with missing");
        expectNoView<u8>(three.first);
    }
}
void testTruncation() {
    for (const TruncationFormat& format : std::array<TruncationFormat, 5>{{
            {"Mono8", 0x01080001U, 16}, {"Mono12p", 0x010C0047U, 8}, {"Mono12Packed", 0x010C0006U, 8},
            {"YCbCr422_8", 0x0210003BU, 16}, {"Mono32f", 0x0120012FU, 4}}})
        checkTruncation(format);
}
void testReadRowRules() {
    g_context = "readRow rules";
    {
        constexpr int width = 4, height = 2;
        constexpr std::uint16_t values[height][width] = {{0, 1, 255, 256}, {1000, 65535, 123, 456}}; std::vector<u8> bytes(16U);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) writeWord(bytes, (usize(y) * width + x) * 2U, values[y][x], 16, false);
        auto fx = makeHandSingle(width, height, bytes, makeChannel(GraphicsChannelRole::Mono, GraphicsSampleType::Unsigned,
            16, position(0U, 0U, 16U, 1U, {{0U, 16U}}, 64, 16)));
        const auto reader = fx.reader(); std::uint16_t output[4] = {};
        require(reader.readRow(0, 0, output, 4), "exact readRow<uint16_t> failed");
        for (int x = 0; x < width; ++x) require(output[x] == values[0][x], "readRow<uint16_t> value differs");
        require(!reader.readRow(-1, 0, output, 4) && !reader.readRow(height, 0, output, 4), "row bounds not refused");
        require(!reader.readRow(0, -1, output, 1) && !reader.readRow(0, width - 1, output, 2)
            && !reader.readRow(0, width, output, 1) && !reader.readRow(0, width, output, -1), "column bounds not refused");
        u8 narrow[4] = {};
        require(!reader.readRow(0, 0, narrow, 4), "uint16 to uint8 accepted without AllowLoss");
        require(reader.readRow(0, 0, narrow, 4, GraphicsSampleConversion::AllowLoss), "uint16 to uint8 refused with AllowLoss");
        require(narrow[0] == 0 && narrow[1] == 1 && narrow[2] == 255 && narrow[3] == 255, "AllowLoss did not limit");
        double untouched = 42.0;
        require(reader.readRow(0, 0, output, 0) && reader.readRow(0, 0, &untouched, 0) && untouched == 42.0, "count 0 failed");
    }
    {
        constexpr std::int16_t values[4] = {-200, -1, 0, 200};
        std::vector<u8> bytes(8U);
        for (int x = 0; x < 4; ++x) writeWord(bytes, usize(x) * 2U, static_cast<std::uint16_t>(values[x]), 16, false);
        auto fx = makeHandSingle(4, 1, bytes, makeChannel(GraphicsChannelRole::Mono, GraphicsSampleType::Signed,
            16, position(0U, 0U, 16U, 1U, {{0U, 16U}}, 64, 16)));
        const auto reader = fx.reader();
        std::uint16_t unsignedOutput[4] = {};
        std::int8_t narrow[4] = {};
        require(!reader.readRow(0, 0, unsignedOutput, 4), "signed to unsigned accepted");
        require(!reader.readRow(0, 0, narrow, 4), "signed16 to int8 accepted without AllowLoss");
        require(reader.readRow(0, 0, narrow, 4, GraphicsSampleConversion::AllowLoss), "signed16 to int8 refused with AllowLoss");
        require(narrow[0] == -128 && narrow[1] == -1 && narrow[2] == 0 && narrow[3] == 127, "signed narrowing limit differs");
        std::int16_t exact[4] = {};
        require(reader.readRow(0, 0, exact, 4), "signed16 exact readRow<int16_t> failed");
        for (int x = 0; x < 4; ++x) require(exact[x] == values[x], "signed16 exact value differs");
    }
    {
        constexpr float values[4] = {1.0F, -2.5F, 3.9F, 1000.0F};
        std::vector<u8> bytes(16U);
        for (int x = 0; x < 4; ++x) writeWord(bytes, usize(x) * 4U, floatBits(values[x]), 32, false);
        auto fx = makeHandSingle(4, 1, bytes, makeChannel(GraphicsChannelRole::Mono, GraphicsSampleType::Float,
            32, position(0U, 0U, 32U, 1U, {{0U, 32U}}, 128, 32)));
        const auto reader = fx.reader();
        std::int32_t ints[4] = {};
        u8 narrow[4] = {};
        require(!reader.readRow(0, 0, ints, 4) && !reader.readRow(0, 0, ints, 4, GraphicsSampleConversion::AllowLoss),
            "float32 to int32 accepted");
        require(!reader.readRow(0, 0, narrow, 4) && !reader.readRow(0, 0, narrow, 4, GraphicsSampleConversion::AllowLoss),
            "float32 to uint8 accepted");
        float exact[4] = {};
        require(reader.readRow(0, 0, exact, 4), "float32 exact readRow<float> failed");
        for (int x = 0; x < 4; ++x) require(exact[x] == values[x], "float32 exact value differs");
    }
    {
        constexpr double doubleValues[4] = {1.25, -2.5, 100.0, 0.5};
        std::vector<u8> bytes(32U);
        for (int x = 0; x < 4; ++x) writeWord(bytes, usize(x) * 8U, doubleBits(doubleValues[x]), 64, false);
        auto fx = makeHandSingle(4, 1, bytes, makeChannel(GraphicsChannelRole::Mono, GraphicsSampleType::Float,
            64, position(0U, 0U, 64U, 1U, {{0U, 64U}}, 256, 64)));
        const auto reader = fx.reader();
        float outFloat[4] = {};
        require(!reader.readRow(0, 0, outFloat, 4), "float64 to float accepted without AllowLoss");
        require(reader.readRow(0, 0, outFloat, 4, GraphicsSampleConversion::AllowLoss), "float64 to float refused with AllowLoss");
        for (int x = 0; x < 4; ++x) require(outFloat[x] == static_cast<float>(doubleValues[x]), "float64 AllowLoss differs");
        double outDouble[4] = {};
        require(reader.readRow(0, 0, outDouble, 4), "float64 exact readRow<double> failed");
        for (int x = 0; x < 4; ++x) require(outDouble[x] == doubleValues[x], "float64 exact value differs");
        constexpr u32 intCodes[2] = {16777216U, 16777217U};
        std::vector<u8> intBytes(8U);
        for (int x = 0; x < 2; ++x) writeWord(intBytes, usize(x) * 4U, intCodes[x], 32, false);
        auto intFx = makeHandSingle(2, 1, intBytes, makeChannel(GraphicsChannelRole::Mono,
            GraphicsSampleType::Signed, 32, position(0U, 0U, 32U, 1U, {{0U, 32U}}, 128, 32)));
        const auto intReader = intFx.reader();
        double intDoubles[2] = {};
        require(intReader.readRow(0, 0, intDoubles, 2), "int32 exact readRow<double> failed");
        require(intDoubles[0] == 16777216.0 && intDoubles[1] == 16777217.0 && intDoubles[0] != intDoubles[1],
            "int32 values did not stay distinct as double");
        float intFloats[2] = {};
        require(!intReader.readRow(0, 0, intFloats, 2), "int32 to float accepted without AllowLoss");
    }
}
void testViews() {
    g_context = "view<T>";
    {
        auto fx = makeNamed("Mono16", 0x01100007U, 4, 2);
        const auto reader = fx.reader(); const Grid expected = gridFromEncoded(fx.encoded, 0U, 4, 2);
        checkView<std::uint16_t>(reader, expected, 1, 4);
        expectNoView<u8>(reader);
        expectNoView<float>(reader);
    }
    {
        auto fx = makeNamed("RGB8", 0x02180014U, 3, 2);
        constexpr std::array<GraphicsChannelRole, 3> roles{
            GraphicsChannelRole::Red, GraphicsChannelRole::Green, GraphicsChannelRole::Blue};
        for (usize c = 0U; c < 3U; ++c) {
            const auto found = fx.layout.find(roles[c]);
            require(found.has_value(), "RGB8 missing color role");
            if (found) checkView<u8>(fx.reader(*found), gridFromEncoded(fx.encoded, c, 3, 2), 3, 9);
        }
    }
    {
        auto fx = makeNamed("Mono32f", 0x0120012FU, 3, 2);
        const auto reader = fx.reader();
        checkView<float>(reader, gridFromEncoded(fx.encoded, 0U, 3, 2), 1, 3);
        expectNoView<double>(reader);
        expectNoView<u32>(reader);
    }
    {
        auto fx = makeNamed("Mono12p", 0x010C0047U, 4, 1); const auto reader = fx.reader();
        expectNoView<u8>(reader);
        expectNoView<std::uint16_t>(reader);
        expectNoView<u32>(reader);
    }
    {
        auto fx = makeNamed("YCbCr422_8", 0x0210003BU, 4, 2);
        const auto luma = fx.layout.find(GraphicsChannelRole::Luma), chroma = fx.layout.find(GraphicsChannelRole::ChromaBlue);
        require(luma.has_value() && chroma.has_value(), "YCbCr422_8 roles are missing");
        checkView<u8>(fx.reader(*luma), gridFromEncoded(fx.encoded, *luma, 4, 2), 2, 8);
        expectNoView<u8>(fx.reader(*chroma));
    }
    for (const int firstBit : {8, 4}) {
        auto fx = makeHandSingle(4, 1, std::vector<u8>(9U, 0U), makeChannel(GraphicsChannelRole::Mono,
            GraphicsSampleType::Unsigned, 16, position(0U, u64(firstBit), 16U, 1U, {{0U, 16U}}, 16, 16)));
        expectNoView<std::uint16_t>(fx.reader());
    }
    expectNoView<std::uint16_t>(makeNamed("Mono16", 0x01100007U, 4, 2, 0, true).reader());
    {
        auto fx = makeNamed("Mono16", 0x01100007U, 4, 2);
        std::vector<u8> truncated(fx.encoded.parts[0].begin(), fx.encoded.parts[0].end() - 1);
        const GraphicsFrame frame = publishStandard(GraphicsFormatAuthority::Pfnc, 0x01100007U, 4, 2, {{4, 2}},
            {u64(fx.encoded.partStrideBits[0])}, GraphicsSampleByteOrder::LittleEndian,
            GraphicsSampleBitOrder::LeastSignificantFirst, {truncated});
        const auto& component = singleComponent(frame);
        const auto layout = graphicsChannelLayout(component.layout);
        require(layout.problem == nullptr, "view truncated layout problem");
        const auto reader = openReader(component, layout);
        require(!reader.isComplete(), "view truncated fixture is complete");
        expectNoView<std::uint16_t>(reader);
    }
}
void checkInvalidReaderLayout(const GraphicsSampleComponent& component, const GraphicsChannelLayout& layout,
                              const usize index, const std::string& where) {
    g_context = where;
    const GraphicsChannelReader reader(component, layout, index);
    require(!reader && reader.problem() != nullptr && *reader.problem() != '\0'
        && reader.width() == 0 && reader.height() == 0, "an invalid hand-written reader is open or has no problem");
    require(!reader.value(0, 0).has_value() && !reader.view<double>().has_value(), "an invalid hand-written reader read data");
    bool called = false;
    reader.visit([&](const auto&) { called = true; });
    double output[4] = {};
    require(!called && !reader.readRow(0, 0, output, 4), "an invalid hand-written reader used data");
}
void testChannelWithoutBitRanges() {
    g_context = "channel without bit ranges";
    std::vector<u8> bytes(16U);
    for (usize i = 0; i < bytes.size(); ++i) bytes[i] = u8(17U * i + 3U);
    const auto fixture = makeHandSingle(4, 2, bytes, makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 16, position(0U, 0U, 16U, 1U, {{0U, 16U}}, 64, 16)));
    GraphicsChannelLayout layout = fixture.channels;
    layout.channels[0].position->bitRanges.clear();
    const auto expected = fixture.reader();
    const GraphicsChannelReader reader(fixture.component(), layout, 0U);
    require(static_cast<bool>(reader) && reader.isComplete(), "a sample whose bits follow each other was refused");
    require(reader.view<std::uint16_t>().has_value() == expected.view<std::uint16_t>().has_value(), "the view differs");
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 4; ++x)
            require(reader.value(x, y) && reader.value(x, y) == expected.value(x, y), "a value differs");
}
void testInvalidHandWrittenLayouts() {
    auto baseFixture = makeHandSingle(4, 2, std::vector<u8>(64U, 0U), makeChannel(GraphicsChannelRole::Mono,
        GraphicsSampleType::Unsigned, 16, position(0U, 0U, 16U, 1U, {{0U, 16U}}, 64, 16)));
    const auto& component = baseFixture.component(); const auto& base = baseFixture.channels;
    require(static_cast<bool>(baseFixture.reader()), "the valid baseline hand-written layout was refused");
    const auto check = [&](const std::string& label, auto&& modify) {
        GraphicsChannelLayout layout = base;
        modify(layout);
        checkInvalidReaderLayout(component, layout, 0U, label);
    };
    check("zero groupColumns", [](auto& l) { l.channels[0].position->groupColumns = 0U; });
    check("empty ranges of two columns", [](auto& l) {
        l.channels[0].position->bitRanges.clear();
        l.channels[0].position->groupColumns = 2U;
    });
    check("ranges do not add up", [](auto& l) { l.channels[0].position->bitRanges = {{0U, 8U}}; });
    check("two ranges do not add up", [](auto& l) { l.channels[0].position->bitRanges = {{0U, 8U}, {16U, 4U}}; });
    for (const i64 step : std::array<i64, 4>{(std::numeric_limits<i64>::max)(), (std::numeric_limits<i64>::max)() - 7,
             (std::numeric_limits<i64>::min)(), (std::numeric_limits<i64>::min)() + 7})
        check("huge row step " + std::to_string(step), [step](auto& l) {
            l.height = 2, l.channels[0].position->rowStepBits = step;
        });
    check("part index outside", [](auto& l) { l.channels[0].position->part = 3U; });
    check("zero width", [](auto& l) { l.width = 0U; });
    check("zero height", [](auto& l) { l.height = 0U; });
    const u64 tooLarge = u64((std::numeric_limits<int>::max)()) + 1U;
    check("width above INT_MAX", [tooLarge](auto& l) { l.width = tooLarge; });
    check("height above INT_MAX", [tooLarge](auto& l) { l.height = tooLarge; });
    checkInvalidReaderLayout(component, base, base.channels.size(), "channel index outside");
    checkInvalidReaderLayout(component, base, base.channels.size() + 10U, "far channel index outside");
}
void testReaderOutlivesFrame() {
    g_context = "reader outlives frame";
    std::optional<GraphicsChannelReader> kept;
    Grid expected;
    {
        auto fx = makeNamed("Mono8", 0x01080001U, 4, 1);
        kept.emplace(fx.reader()); expected = gridFromEncoded(fx.encoded, 0U, 4, 1);
    }
    require(kept.has_value() && kept->isComplete(), "the reader did not survive its frame");
    checkChannel(*kept, expected);
}
} // namespace
/** Integers that differ only in bits that a double does not have, with every depth and arrangement. */
void testIntegersThatDoubleRounds() {
    static constexpr int width = 6;
    const auto check = [](const GraphicsChannelReader& reader, const std::vector<u64>& codes, const int bits, const bool isSigned) {
        require(reader.hasWideIntegers() == (bits > 53), "hasWideIntegers() differs");
        std::vector<u64> positive(codes.size());
        std::vector<i64> negative(codes.size());
        require(reader.readRow(0, 0, positive.data(), width) == !isSigned, "readRow<uint64_t> accepts the wrong samples");
        require(reader.readRow(0, 0, negative.data(), width) == (isSigned || bits < 64), "readRow<int64_t> accepts the wrong samples");
        for (int x = 0; x < width; ++x) {
            const u64 code = codes[usize(x)];
            const auto exact = reader.exactValue(x, 0);
            require(exact.has_value(), "exactValue() is absent");
            if (isSigned) {
                const u64 sign = u64{1U} << (bits - 1);
                const i64 number = static_cast<i64>((code ^ sign) - sign);
                require(exact->as<i64>() == number && negative[usize(x)] == number, "a signed integer was rounded");
                require(reader.value(x, 0) == static_cast<double>(number), "value() is not the nearest double");
            } else {
                require(exact->as<u64>() == code && positive[usize(x)] == code, "an unsigned integer was rounded");
                require(reader.value(x, 0) == static_cast<double>(code), "value() is not the nearest double");
            }
        }
        require(!reader.exactValue(-1, 0) && !reader.exactValue(width, 0) && !reader.exactValue(0, 1), "outside has a value");
        std::int32_t limited[width] = {};
        require(!reader.readRow(0, 0, limited, width)
            && reader.readRow(0, 0, limited, width, GraphicsSampleConversion::AllowLoss), "limiting differs");
        const i64 first = isSigned ? negative[1] : 0;
        if (isSigned && first < std::numeric_limits<std::int32_t>::min())
            require(limited[1] == std::numeric_limits<std::int32_t>::min(), "a small integer was not limited");
        std::uint16_t narrow[width] = {};
        require(reader.readRow(0, 0, narrow, width, GraphicsSampleConversion::AllowLoss), "limiting to uint16 failed");
        if (isSigned) require(narrow[1] == 0U, "a negative integer was not limited to zero");
        else require(narrow[0] == 65535U, "a large integer was not limited");
    };
    for (const int bits : {53, 54, 57, 61, 63, 64}) {
        const u64 mask = maskForBits(bits), top = u64{1U} << (bits - 1);
        for (const bool isSigned : {false, true}) {
            g_context = std::to_string(bits) + (isSigned ? "-bit signed integers" : "-bit unsigned integers");
            const std::vector<u64> codes{isSigned ? top - 1U : mask, isSigned ? top : mask - 1U, top + 1U, top | 2U,
                                         (u64{1U} << 52U) + 1U, 0U};
            const auto type = isSigned ? GraphicsSampleType::Signed : GraphicsSampleType::Unsigned;
            const auto role = GraphicsChannelRole::Mono;
            for (const int firstBit : {0, 3}) { // Side by side without padding.
                std::vector<u8> bytes(usize(firstBit + bits * width + 7) / 8U);
                for (int x = 0; x < width; ++x) writeBitsLSB(bytes, u64(firstBit + x * bits), codes[usize(x)], bits);
                const auto packed = makeHandSingle(width, 1, bytes, makeChannel(role, type, bits, position(0U, u64(firstBit),
                    u64(bits), 1U, {}, i64(bytes.size()) * 8)));
                check(packed.reader(), codes, bits, isSigned);
            }
            for (const bool big : {false, true}) { // Low bits of a 64-bit word, with another sample between them.
                std::vector<u8> bytes(usize(width) * 16U);
                for (int x = 0; x < width; ++x) writeWord(bytes, usize(x) * 16U, codes[usize(x)], 64, big);
                const auto order = big ? GraphicsSampleByteOrder::BigEndian : GraphicsSampleByteOrder::LittleEndian;
                const auto words = makeHandSingle(width, 1, bytes, makeChannel(role, type, bits,
                    position(0U, 0U, 128U, 1U, {}, width * 128, 64, order)));
                check(words.reader(), codes, bits, isSigned);
            }
            { // The high bits before the low ones.
                std::vector<u8> bytes(usize(width) * 8U);
                for (int x = 0; x < width; ++x) {
                    writeBitsLSB(bytes, u64(x) * 64U, codes[usize(x)] >> 20U, bits - 20);
                    writeBitsLSB(bytes, u64(x) * 64U + u64(bits - 20), codes[usize(x)] & 0xFFFFFU, 20);
                }
                const auto split = makeHandSingle(width, 1, bytes, makeChannel(role, type, bits, position(0U, 0U, 64U, 1U,
                    {{u32(bits - 20), 20U}, {0U, static_cast<u8>(bits - 20)}}, width * 64)));
                check(split.reader(), codes, bits, isSigned);
            }
        }
    }
    g_context = "missing 64-bit integers";
    std::vector<u8> cut(15U, u8{0xFFU});
    const auto missing = makeHandSingle(2, 1, cut, makeChannel(GraphicsChannelRole::Mono, GraphicsSampleType::Unsigned, 64,
        position(0U, 0U, 64U, 1U, {}, 128, 64)));
    const auto reader = missing.reader();
    u64 row[2] = {};
    require(!reader.isComplete() && reader.exactValue(0, 0)->as<u64>() == maskForBits(64) && !reader.exactValue(1, 0)
        && !reader.value(1, 0) && !reader.readRow(0, 0, row, 2) && reader.readRow(0, 0, row, 1), "missing samples differ");
}
/** Exact floating destinations must retain wide codes when their own
 * significand is sufficient, independently of value()/AllowLoss's double. */
void testExactWideFloatingRows() {
    constexpr int width = 4;
    constexpr int digits = std::numeric_limits<long double>::digits;
    for (const int bits : {54, 64}) {
        const u64 mask = maskForBits(bits), sign = u64{1} << (bits - 1);
        for (const bool isSigned : {false, true}) {
            const auto type = isSigned ? GraphicsSampleType::Signed : GraphicsSampleType::Unsigned;
            const std::vector<u64> codes{
                isSigned ? sign - 1U : mask,
                isSigned ? sign + 1U : (u64{1} << 53U) + 1U,
                bits == 64 ? (u64{1} << 53U) + 1U : (u64{1} << 52U) + 1U,
                0U};
            const bool representable = bits - (isSigned ? 1 : 0) <= digits;
            for (const bool big : {false, true}) {
                const auto order = big ? GraphicsSampleByteOrder::BigEndian : GraphicsSampleByteOrder::LittleEndian;
                for (const bool missingFinal : {false, true}) {
                    g_context = std::string("exact long double ") + std::to_string(bits)
                        + (isSigned ? " signed" : " unsigned") + (big ? " BE" : " LE")
                        + (missingFinal ? " one unreceived sample" : " complete");
                    // A valid producer observation of a wide scalar row.
                    // The final sample may be wholly unreceived.
                    const int present = width - int(missingFinal);
                    std::vector<u8> bytes(usize(present) * 8U);
                    for (int x = 0; x < present; ++x)
                        writeWord(bytes, usize(x) * 8U, codes[usize(x)], 64, big);
                    const auto fixture = makeHandSingle(width, 1, bytes, makeChannel(GraphicsChannelRole::Mono,
                        type, bits, position(0U, 0U, 64U, 1U, {}, width * 64, 64, order)));
                    const auto reader = fixture.reader();
                    require(static_cast<bool>(reader), "valid declared scalar observation was refused");
                    long double exact[width]{}, lossy[width]{};
                    require(reader.readRow(0, 0, exact, width) == representable,
                        "Exact did not respect destination precision");
                    require(reader.readRow(0, 0, lossy, width, GraphicsSampleConversion::AllowLoss),
                        "AllowLoss refused a valid floating destination");
                    for (int x = 0; x < present; ++x) {
                        const auto code = codes[usize(x)];
                        const auto signedCode = code < sign ? static_cast<i64>(code)
                            : -static_cast<i64>(mask - code) - 1;
                        const long double expected = isSigned ? static_cast<long double>(signedCode)
                                                              : static_cast<long double>(code);
                        const double rounded = isSigned ? static_cast<double>(signedCode) : static_cast<double>(code);
                        require(reader.value(x, 0) == rounded && lossy[x] == static_cast<long double>(rounded),
                            "AllowLoss or value no longer uses the nearest double");
                        if (representable)
                            require(exact[x] == expected, "successful Exact floating result rounded a native code");
                    }
                    if (missingFinal) {
                        require(std::isnan(lossy[width - 1]), "a missing floating sample was not NaN");
                        if (representable)
                            require(std::isnan(exact[width - 1]), "a missing Exact floating sample was not NaN");
                    }
                }
            }
        }
    }
    std::printf("exact wide floating rows passed (long double digits=%d)\n", digits);
}

/** Fixed-seed layouts compare isComplete() with reading every sample, including the fast-loop paths. */
void testCompletenessMatchesEverySample() {
    g_context = "generated completeness";
    Rng rng{0xC0FFEE123456789ULL};
    const auto next = [&rng] { return rng.next(); };
    const auto pick = [&](const int count) { return int(next() % u64(count)); };
    const std::array<int, 8> sampleBits{1, 2, 4, 5, 8, 10, 12, 16};
    const std::array<i64, 30> rowSteps{-80, -64, -48, -40, -33, -32, -24, -17, -16, -12, -9, -8, -7,
        -5, -4, -3, -1, 0, 1, 2, 3, 4, 5, 7, 8, 9, 12, 16, 24, 32};
    const std::array<u64, 8> firstBits{0, 1, 3, 4, 7, 8, 12, 16};
    const std::array<u64, 4> words{8, 16, 32, 64};
    const std::array<int, 4> groupCounts{1, 1, 2, 3};
    for (int iteration = 0; iteration < 4096; ++iteration) {
        const int width = 1 + pick(4), height = 1 + pick(4);
        const int kind = pick(3);
        const GraphicsSampleType type = kind == 0 ? GraphicsSampleType::Unsigned
            : kind == 1 ? GraphicsSampleType::Signed : GraphicsSampleType::Float;
        const int bits = kind == 2 ? std::array<int, 3>{16, 32, 64}[pick(3)] : sampleBits[std::size_t(pick(8))];
        const u8 wordBits = static_cast<u8>(words[std::size_t(pick(4))]);
        GraphicsSampleBitOrder bitOrder = pick(2) == 0
            ? GraphicsSampleBitOrder::LeastSignificantFirst : GraphicsSampleBitOrder::MostSignificantFirst;
        if (wordBits != 8U) bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
        const GraphicsSampleByteOrder byteOrder = wordBits == 8U ? GraphicsSampleByteOrder::LittleEndian
            : pick(2) == 0 ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
        const u32 columnsPerSample = static_cast<u32>(pick(2) == 0 ? 2 : 1);
        const bool continuous = pick(4) == 0;
        const u32 rowsPerSample = continuous ? 1U : static_cast<u32>(pick(3) == 0 ? 2 : 1);
        const u32 groupColumns = static_cast<u32>(groupCounts[std::size_t(pick(4))]);
        const int rangeCount = bits == 1 ? 1 : (pick(3) == 0 ? 2 : 1);
        std::vector<GraphicsBitRange> ranges;
        std::vector<int> parts;
        int remaining = bits;
        for (int part = 0; part < rangeCount; ++part) {
            const int left = rangeCount - part - 1;
            const int widthPart = left == 0 ? remaining : 1 + pick(remaining - left > 0 ? remaining - left : 1);
            parts.push_back(widthPart);
            remaining -= widthPart;
        }
        if (remaining != 0) parts.back() += remaining;
        // Build the ranges of each group column; the low part comes first.
        for (u32 slot = 0; slot < groupColumns; ++slot) {
            u64 offset = rangeCount > 1 ? static_cast<u64>(pick(3)) : 0U;
            for (const int part : parts) {
                ranges.push_back(GraphicsBitRange{static_cast<u32>(offset), static_cast<u8>(part)});
                offset += static_cast<u64>(part) + (rangeCount > 1 ? static_cast<u64>(pick(3)) : 0U);
            }
        }
        u64 groupBits = 0U;
        for (const int part : parts) groupBits += static_cast<u64>(part);
        groupBits *= groupColumns;
        if (pick(2) == 0) groupBits += static_cast<u64>(pick(12));
        const u64 firstBit = bitOrder == GraphicsSampleBitOrder::MostSignificantFirst ? 0U : firstBits[std::size_t(pick(8))];
        const i64 rowStep = continuous ? 0 : rowSteps[std::size_t(pick(int(rowSteps.size())))];
        const int size = 1 + pick(40);
        std::vector<u8> bytes(static_cast<usize>(size));
        for (u8& byte : bytes) byte = static_cast<u8>(next());
        auto position = GraphicsSamplePosition{0U, firstBit, groupBits, groupColumns, std::move(ranges), rowStep,
                                               wordBits, byteOrder, bitOrder};
        if (groupColumns == 1U && rangeCount == 1 && pick(4) == 0) {
            position.bitRanges.clear();
            position.firstBit = 0;
        }
        position.continuousRows = continuous;
        const auto channel = makeChannel(GraphicsChannelRole::Mono, type, bits, position, columnsPerSample, rowsPerSample);
        const HandFixture fixture = makeHandSingle(width, height, std::move(bytes), channel);
        const GraphicsChannelReader reader = fixture.reader();
        bool everySample = true;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const bool present = reader.value(x, y).has_value();
                require(reader.exactValue(x, y).has_value() == present, "value() and exactValue() disagree on presence");
                if (!present) everySample = false;
            }
        if (reader.isComplete() != everySample) {
            std::fprintf(stderr, "iteration %d: isComplete=%d but everySample=%d (width %d height %d bits %d word %u first %llu group %u/%llu row %lld size %d)\n",
                iteration, int(reader.isComplete()), int(everySample), width, height, bits, unsigned(wordBits),
                static_cast<unsigned long long>(position.firstBit), position.groupColumns,
                static_cast<unsigned long long>(position.groupStepBits), static_cast<long long>(position.rowStepBits), size);
            reportFailure("isComplete() disagrees with reading every sample");
            return;
        }
    }
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--exact-wide-floating") {
        testExactWideFloatingRows();
        return 0;
    }
    usize registered = 0U, described = 0U, undescribed = 0U;
    for (const auto* it = GraphicsFormatRegistry::begin(); it != GraphicsFormatRegistry::end(); ++it) {
        ++registered; if (isUndescribed(it->name)) { ++undescribed;
            g_context = std::string(it->authority) + "/" + std::string(it->name) + " undescribed";
            const GraphicsFrame frame = publishStandard(it->authority, it->code, 16, 6, {{16, 6}}, {128},
                GraphicsSampleByteOrder::NotApplicable, GraphicsSampleBitOrder::LeastSignificantFirst,
                {std::vector<u8>(96U, 0U)});
            const auto& component = singleComponent(frame);
            const auto layout = graphicsChannelLayout(component.layout);
            require(layout.problem != nullptr && *layout.problem != '\0', "an undescribed format produced no problem");
            const GraphicsChannelReader reader(component, layout, 0U);
            require(!reader && reader.problem() != nullptr, "an undescribed format produced a reader");
            continue;
        }
        checkStandardFormat(*it, 3);
        checkStandardFormat(*it, 0);
        ++described;
    }
    std::printf("checked %zu registered formats: %zu described with values, %zu explicitly undescribed; %zu value() results\n",
        registered, described, undescribed, g_samplesChecked);
    std::fflush(stdout);
    testHandWrittenLayouts();
    testRowsThatShareGroups();
    testPackingVariants();
    testMissingOrContradictoryFacts();
    testTruncation();
    testReadRowRules();
    testIntegersThatDoubleRounds();
    testExactWideFloatingRows();
    testViews();
    testChannelWithoutBitRanges();
    testInvalidHandWrittenLayouts();
    testReaderOutlivesFrame();
    testCompletenessMatchesEverySample();
    std::printf("all sample channel checks passed\n");
    return 0;
}
