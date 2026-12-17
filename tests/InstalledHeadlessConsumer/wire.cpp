#ifdef NDEBUG
#undef NDEBUG
#endif

#include <engine/GraphicsFrameBuilder.h>
#include <frameplane/GraphicsFrameWire.h>

#include <cassert>
#include <cstring>
#include <utility>

using namespace GraphicsFrameWire;

namespace {

// One backing, two non-overlapping slices. The wire contains offsets, not the pixels.
struct Storage final : GraphicsWireStorageResolver, GraphicsWireSpanImporter {
    GraphicsSpan<std::uint8_t> block;

    GraphicsResult<GraphicsWireStorageRef> resolve(
        const void* data, std::size_t bytes, std::size_t alignment) const noexcept override {
        const auto address = reinterpret_cast<std::uintptr_t>(data);
        const auto offset = address - reinterpret_cast<std::uintptr_t>(block.data());
        if (offset > block.size() || bytes > block.size() - offset || !alignment || address % alignment)
            return GraphicsFrameError::InvalidInput;
        return GraphicsWireStorageRef{0, offset};
    }

    GraphicsResult<GraphicsSpan<std::uint8_t>> import(
        std::uint32_t index, std::uint64_t offset, std::uint64_t bytes, std::size_t alignment) const noexcept override {
        if (index || offset > block.size() || bytes > block.size() - offset || !alignment
            || reinterpret_cast<std::uintptr_t>(block.data() + offset) % alignment)
            return GraphicsFrameError::InvalidInput;
        return GraphicsFrameBuilder::slice<std::uint8_t>(block, static_cast<std::size_t>(offset),
                                                         static_cast<std::size_t>(bytes));
    }
};

} // namespace

GraphicsFrame roundTrip(GraphicsFrameContext& context) {
    GraphicsFrameBuilder builder(context);
    Storage storage;
    const std::uint8_t pixels[] = {11, 12, 0xaa, 21, 22, 0xbb};
    const float depth[] = {1.5f, -2.5f};
    constexpr std::size_t depthOffset = 8;
    auto region = builder.reserve<std::uint8_t>(depthOffset + sizeof(depth), 16).value();
    std::memcpy(region.data(), pixels, sizeof(pixels));
    std::memcpy(region.data() + depthOffset, depth, sizeof(depth));
    storage.block = builder.seal(std::move(region));

    GraphicsImage image;
    image.width = image.height = 2;
    image.stride = 3;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    image.pixels = GraphicsFrameBuilder::slice<std::uint8_t>(storage.block, 0, sizeof(pixels)).value();
    RangeFrame range;
    range.width = 2;
    range.height = 1;
    range.zValues = GraphicsFrameBuilder::slice<float>(storage.block, depthOffset, 2).value();
    builder.addImage("image", image).addRange("depth", range);
    auto frame = std::move(builder).publish();
    assert(frame);

    std::vector<std::uint8_t> bytes;
    WireWriter writer(bytes);
    auto encoded = encodeGraphicsFrameBody(frame.value(), storage, writer);
    assert(encoded && !bytes.empty() && encoded.value() == bytes.size());
    WireReader reader(bytes.data(), bytes.size());
    auto decoded = decodeGraphicsFrameBody(reader, storage, context);
    assert(decoded && !reader.remaining());
    assert(decoded.value().images().size() == 1 && decoded.value().ranges().size() == 1);
    const auto& result = decoded.value().images()[0].payload;
    const auto& z = decoded.value().ranges()[0].payload.zValues;
    assert(result.stride == 3 && result.pixels.size() == sizeof(pixels));
    assert(result.pixels.data() == image.pixels.data() && z.data() == range.zValues.data());
    assert(z.size() == 2 && !std::memcmp(z.data(), depth, sizeof(depth)));
    assert(!std::memcmp(result.pixels.data(), pixels, sizeof(pixels)));
    WireReader truncated(bytes.data(), bytes.size() - 1);
    assert(!decodeGraphicsFrameBody(truncated, storage, context));
    return std::move(decoded).value();
}

#ifndef WITH_ENGINE
int main() {
    roundTrip(GraphicsFrameContext::local());
}
#endif
