#include "frameplane/GraphicsFrameWire.h"
#include "engine/GraphicsFrameBuilder.h"
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

using namespace GraphicsFrameWire;
struct Resolver final : GraphicsWireStorageResolver {
    GraphicsResult<GraphicsWireStorageRef> resolve(const void*, std::size_t, std::size_t) const noexcept override { return GraphicsWireStorageRef{2, 7}; }
};
struct FailSecond final : GraphicsWireStorageResolver {
    mutable unsigned calls = 0;
    GraphicsResult<GraphicsWireStorageRef> resolve(const void*, std::size_t, std::size_t) const noexcept override {
        if (++calls == 2) return GraphicsFrameError::Allocation;
        return GraphicsWireStorageRef{0, 0};
    }
};
void resolverFailure() {
    GraphicsFrameBuilder builder;
    GraphicsImage image; image.width = 1; image.height = 1; image.stride = 1; image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    image.pixels = builder.adopt(std::vector<std::uint8_t>{1}).value();
    builder.addImage("a", image).addImage("b", image);
    auto frame = std::move(builder).publish(); assert(frame);
    std::vector<std::uint8_t> output{5, 6}; WireWriter writer(output); FailSecond resolver;
    auto result = encodeGraphicsFrameBody(frame.value(), resolver, writer);
    assert(!result && result.error() == GraphicsFrameError::Allocation && resolver.calls == 2);
    assert((output == std::vector<std::uint8_t>{5, 6}));
}
void rangeEncoding() {
    GraphicsFrameBuilder builder;
    RangeFrame range; range.width = 1; range.height = 1;
    range.zValues = builder.adopt(std::vector<float>{1.0f}).value();
    builder.addRange("r", range);
    auto frame = std::move(builder).publish(); assert(frame);
    std::vector<std::uint8_t> output; WireWriter writer(output); Resolver resolver;
    auto result = encodeGraphicsFrameBody(frame.value(), resolver, writer); assert(result);
    const std::vector<std::uint8_t> expected = {
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        2, 0, 0, 0, 245, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 114, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0,
        0, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 240,
        63, 0, 0, 0, 0, 0, 0, 240, 63, 0, 0, 0, 0, 0, 0, 240,
        63, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 5, 0, 0, 0, 114, 97, 110, 103, 101, 5, 0, 0, 0, 82, 97,
        110, 103, 101, 0, 0, 0, 0, 3, 0, 2, 0, 0, 0, 0, 0, 9,
        0, 0, 0, 105, 110, 116, 101, 110, 115, 105, 116, 121, 9, 0, 0, 0,
        73, 110, 116, 101, 110, 115, 105, 116, 121, 0, 0, 0, 0, 1, 0, 2,
        0, 0, 0, 0, 0, 10, 0, 0, 0, 99, 111, 110, 102, 105, 100, 101,
        110, 99, 101, 10, 0, 0, 0, 67, 111, 110, 102, 105, 100, 101, 110, 99,
        101, 0, 0, 0, 0, 1, 0, 2, 0, 0, 0, 0, 0, 2, 0, 0,
        0, 2, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
        0, 0, 0, 0, 0,
    };
    assert(result.value() == expected.size()); assert(output == expected);
}
void geometryEncoding(bool surface) {
    GraphicsFrameBuilder builder;
    auto xyz = builder.adopt(std::vector<float>{0, 1, 2}).value();
    ScalarField field; field.name = "s"; field.values = builder.adopt(std::vector<float>{3}).value();
    if (surface) { SurfaceMeshData p; p.xyz = xyz; p.triangles = builder.adopt(std::vector<std::uint32_t>{0, 0, 0}).value(); p.scalars = field.values; p.scalarFields.push_back(field); builder.addSurface("r", p); }
    else { PointCloudData p; p.xyz = xyz; p.scalarFields.push_back(field); builder.addPointCloud("r", p); }
    auto frame = std::move(builder).publish(); assert(frame);
    std::vector<std::uint8_t> output; WireWriter writer(output); Resolver resolver;
    auto result = encodeGraphicsFrameBody(frame.value(), resolver, writer); assert(result);
    const std::vector<std::uint8_t> cloud = {
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        3, 0, 0, 0, 118, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 114, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0,
        0, 115, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0,
        2, 0, 0, 0, 0, 0, 14, 0, 0, 0, 2, 0, 0, 0, 7, 0,
        0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 17, 0,
        0, 0, 2, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 1, 0,
        0, 0, 0, 0, 0, 0,
    };
    const std::vector<std::uint8_t> mesh = {
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        4, 0, 0, 0, 166, 0, 0, 0, 4, 0, 0, 0, 1, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 114, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0,
        0, 115, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0,
        2, 0, 0, 0, 0, 0, 14, 0, 0, 0, 2, 0, 0, 0, 7, 0,
        0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 15, 0,
        0, 0, 2, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 3, 0,
        0, 0, 0, 0, 0, 0, 16, 0, 0, 0, 2, 0, 0, 0, 7, 0,
        0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 17, 0,
        0, 0, 2, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 1, 0,
        0, 0, 0, 0, 0, 0,
    };
    const auto& expected = surface ? mesh : cloud;
    assert(result.value() == expected.size()); assert(output == expected);
}
void imageEncoding() {
    GraphicsFrameBuilder builder;
    GraphicsImage image; image.width = 1; image.height = 1; image.stride = 1; image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    image.pixels = builder.adopt(std::vector<std::uint8_t>{42}).value();
    builder.addImage("i", image);
    auto frame = std::move(builder).publish(); assert(frame);
    std::vector<std::uint8_t> output; WireWriter writer(output); Resolver resolver;
    auto result = encodeGraphicsFrameBody(frame.value(), resolver, writer); assert(result);
    const std::vector<std::uint8_t> expected = {
        1,0,0,0, 0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,
        0,0,0,0, 0,0,0,0, 0,0,0,0,
        1,0, 0,0, 101,0,0,0, 1,0,0,0, 0,0,0,0, 0,0,0,0,
        1,0,0,0,'i', 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
        1,0,0,0, 1,0,0,0, 1,0,0,0, 0,0,0,0, 0,0,0,0, 2,0,0,0, 0,0,0,0, 0,0,0,0,0,0,0,0,
        1,0, 0,0, 2,0,0,0, 7,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0
    };
    assert(result.value() == expected.size()); assert(output == expected);
}

int main()
{
    geometryEncoding(false);
    geometryEncoding(true);
    rangeEncoding();
    resolverFailure();
    imageEncoding();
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
