#ifdef NDEBUG
#undef NDEBUG
#endif

#include "frameplane/GraphicsFrameWire.h"
#include "engine/GraphicsFrameInternals.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

namespace {

std::atomic<bool> gTrackAllocs{false};
std::atomic<std::size_t> gAllocCount{0};
std::atomic<std::size_t> gAllocBytes{0};

void* trackedAlloc(std::size_t size, std::size_t alignment) noexcept {
    if (gTrackAllocs.load(std::memory_order_relaxed)) {
        gAllocCount.fetch_add(1U, std::memory_order_relaxed);
        gAllocBytes.fetch_add(size, std::memory_order_relaxed);
    }
    const std::size_t requested = size == 0U ? 1U : size;
    if (alignment <= alignof(std::max_align_t)) return std::malloc(requested);
#ifdef _WIN32
    return _aligned_malloc(requested, alignment < sizeof(void*) ? sizeof(void*) : alignment);
#else
    const std::size_t effectiveAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
    const std::size_t padded = ((requested + effectiveAlign - 1U) / effectiveAlign) * effectiveAlign;
    void* ptr = nullptr;
    if (posix_memalign(&ptr, effectiveAlign, padded) != 0) return nullptr;
    return ptr;
#endif
}

void trackedFree(void* ptr, std::size_t alignment) noexcept {
#ifdef _WIN32
    if (alignment > alignof(std::max_align_t)) { _aligned_free(ptr); return; }
#else
    (void)alignment;
#endif
    std::free(ptr);
}

struct ScopedAllocTracker {
    ScopedAllocTracker() noexcept {
        gAllocCount.store(0U, std::memory_order_relaxed);
        gAllocBytes.store(0U, std::memory_order_relaxed);
        gTrackAllocs.store(true, std::memory_order_release);
    }
    ~ScopedAllocTracker() { gTrackAllocs.store(false, std::memory_order_release); }
    std::size_t count() const noexcept { return gAllocCount.load(std::memory_order_acquire); }
    std::size_t bytes() const noexcept { return gAllocBytes.load(std::memory_order_acquire); }
};

} // namespace

void* operator new(std::size_t size) {
    if (void* p = trackedAlloc(size, alignof(std::max_align_t))) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return trackedAlloc(size, alignof(std::max_align_t)); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return trackedAlloc(size, alignof(std::max_align_t)); }
void* operator new(std::size_t size, std::align_val_t al) {
    if (void* p = trackedAlloc(size, static_cast<std::size_t>(al))) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size, std::align_val_t al) { return ::operator new(size, al); }
void* operator new(std::size_t size, std::align_val_t al, const std::nothrow_t&) noexcept { return trackedAlloc(size, static_cast<std::size_t>(al)); }
void* operator new[](std::size_t size, std::align_val_t al, const std::nothrow_t&) noexcept { return trackedAlloc(size, static_cast<std::size_t>(al)); }
void operator delete(void* p) noexcept { trackedFree(p, alignof(std::max_align_t)); }
void operator delete[](void* p) noexcept { trackedFree(p, alignof(std::max_align_t)); }
void operator delete(void* p, std::size_t) noexcept { trackedFree(p, alignof(std::max_align_t)); }
void operator delete[](void* p, std::size_t) noexcept { trackedFree(p, alignof(std::max_align_t)); }
void operator delete(void* p, const std::nothrow_t&) noexcept { trackedFree(p, alignof(std::max_align_t)); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { trackedFree(p, alignof(std::max_align_t)); }
void operator delete(void* p, std::align_val_t al) noexcept { trackedFree(p, static_cast<std::size_t>(al)); }
void operator delete[](void* p, std::align_val_t al) noexcept { trackedFree(p, static_cast<std::size_t>(al)); }
void operator delete(void* p, std::size_t, std::align_val_t al) noexcept { trackedFree(p, static_cast<std::size_t>(al)); }
void operator delete[](void* p, std::size_t, std::align_val_t al) noexcept { trackedFree(p, static_cast<std::size_t>(al)); }
void operator delete(void* p, std::align_val_t al, const std::nothrow_t&) noexcept { trackedFree(p, static_cast<std::size_t>(al)); }
void operator delete[](void* p, std::align_val_t al, const std::nothrow_t&) noexcept { trackedFree(p, static_cast<std::size_t>(al)); }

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
    GraphicsFrameAssembler builder;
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
    GraphicsFrameAssembler builder;
    RangeFrame range; range.width = 1; range.height = 1;
    range.zValues = builder.adopt(std::vector<float>{1.0f}).value();
    builder.addRange("r", range);
    auto frame = std::move(builder).publish(); assert(frame);
    std::vector<std::uint8_t> output; WireWriter writer(output); Resolver resolver;
    auto result = encodeGraphicsFrameBody(frame.value(), resolver, writer); assert(result);
    const std::vector<std::uint8_t> expected = {
        // Frame header, names and attribute count.
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0,
        // Record header and names.
        2, 0, 0, 0, 37, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 114, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0,
        // Empty capture information.
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        // Payload and span rows.
        1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 2, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 240, 63, 0, 0, 0, 0, 0, 0, 240, 63,
        0, 0, 0, 0, 0, 0, 240, 63, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0, 114, 97, 110, 103,
        101, 5, 0, 0, 0, 82, 97, 110, 103, 101, 0, 0, 0, 0, 3, 0,
        2, 0, 0, 0, 0, 0, 9, 0, 0, 0, 105, 110, 116, 101, 110, 115,
        105, 116, 121, 9, 0, 0, 0, 73, 110, 116, 101, 110, 115, 105, 116, 121,
        0, 0, 0, 0, 1, 0, 2, 0, 0, 0, 0, 0, 10, 0, 0, 0,
        99, 111, 110, 102, 105, 100, 101, 110, 99, 101, 10, 0, 0, 0, 67, 111,
        110, 102, 105, 100, 101, 110, 99, 101, 0, 0, 0, 0, 1, 0, 2, 0,
        0, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 7, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
    };
    assert(result.value() == expected.size()); assert(output == expected);
}
void geometryEncoding(bool surface) {
    GraphicsFrameAssembler builder;
    auto xyz = builder.adopt(std::vector<float>{0, 1, 2}).value();
    ScalarField field; field.name = "s"; field.values = builder.adopt(std::vector<float>{3}).value();
    if (surface) { SurfaceMeshData p; p.xyz = xyz; p.triangles = builder.adopt(std::vector<std::uint32_t>{0, 0, 0}).value(); p.scalars = field.values; p.scalarFields.push_back(field); builder.addSurface("r", p); }
    else { PointCloudData p; p.xyz = xyz; p.scalarFields.push_back(field); builder.addPointCloud("r", p); }
    auto frame = std::move(builder).publish(); assert(frame);
    std::vector<std::uint8_t> output; WireWriter writer(output); Resolver resolver;
    auto result = encodeGraphicsFrameBody(frame.value(), resolver, writer); assert(result);
    const std::vector<std::uint8_t> cloud = {
        // Frame header, names and attribute count.
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0,
        // Record header and names.
        3, 0, 0, 0, 166, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 114, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0,
        // Empty capture information.
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        // Payload and span rows.
        1, 0, 0, 0, 1, 0, 0, 0, 115, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 1, 0, 2, 0, 0, 0, 0, 0, 14, 0, 0,
        0, 2, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0,
        0, 0, 0, 0, 0, 17, 0, 0, 0, 2, 0, 0, 0, 7, 0, 0,
        0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
    };
    const std::vector<std::uint8_t> mesh = {
        // Frame header, names and attribute count.
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0,
        // Record header and names.
        4, 0, 0, 0, 214, 0, 0, 0, 4, 0, 0, 0, 1, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 114, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0,
        // Empty capture information.
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        // Payload and span rows.
        1, 0, 0, 0, 1, 0, 0, 0, 115, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 1, 0, 2, 0, 0, 0, 0, 0, 14, 0, 0,
        0, 2, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0,
        0, 0, 0, 0, 0, 15, 0, 0, 0, 2, 0, 0, 0, 7, 0, 0,
        0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0,
        0, 2, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
        0, 0, 0, 0, 0, 17, 0, 0, 0, 2, 0, 0, 0, 7, 0, 0,
        0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
    };
    const auto& expected = surface ? mesh : cloud;
    assert(result.value() == expected.size()); assert(output == expected);
}
void imageEncoding() {
    GraphicsFrameAssembler builder;
    GraphicsImage image; image.width = 1; image.height = 1; image.stride = 1; image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    image.pixels = builder.adopt(std::vector<std::uint8_t>{42}).value();
    builder.addImage("i", image);
    auto frame = std::move(builder).publish(); assert(frame);
    std::vector<std::uint8_t> output; WireWriter writer(output); Resolver resolver;
    auto result = encodeGraphicsFrameBody(frame.value(), resolver, writer); assert(result);
    const std::vector<std::uint8_t> expected = {
        // Frame header, names and attribute count.
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0,
        // Record header and names.
        1, 0, 0, 0, 149, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 105, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0,
        // Empty capture information.
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        // Payload and span rows.
        1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 7, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
    };
    assert(result.value() == expected.size()); assert(output == expected);
}

struct StorageArena final : GraphicsWireStorageResolver, GraphicsWireSpanImporter {
    std::vector<GraphicsSpan<std::uint8_t>> blocks;

    std::size_t addBlock(GraphicsFrameAssembler& builder, std::size_t bytes, std::size_t alignment = 16) {
        auto region = builder.reserve<std::uint8_t>(bytes, alignment).value();
        std::memset(region.data(), 0, bytes);
        blocks.push_back(builder.seal(std::move(region)));
        return blocks.size() - 1U;
    }

    template<class T>
    GraphicsSpan<T> writeAt(std::size_t blockIndex, std::size_t byteOffset, const std::vector<T>& values) {
        const auto& block = blocks[blockIndex];
        assert(byteOffset <= block.size() && values.size() * sizeof(T) <= block.size() - byteOffset);
        auto* dst = const_cast<std::uint8_t*>(block.data() + byteOffset);
        assert(reinterpret_cast<std::uintptr_t>(dst) % alignof(T) == 0U);
        if (!values.empty()) std::memcpy(dst, values.data(), values.size() * sizeof(T));
        return GraphicsFrameAssembler::slice<T>(block, byteOffset, values.size()).value();
    }

    GraphicsResult<GraphicsWireStorageRef> resolve(const void* data, std::size_t bytes, std::size_t alignment) const noexcept override {
        const auto* target = static_cast<const std::uint8_t*>(data);
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            const auto* base = blocks[i].data();
            const std::size_t cap = blocks[i].size();
            if (target >= base && static_cast<std::size_t>(target - base) <= cap) {
                const std::size_t offset = static_cast<std::size_t>(target - base);
                if (bytes <= cap - offset && (reinterpret_cast<std::uintptr_t>(target) % alignment) == 0U) {
                    return GraphicsWireStorageRef{static_cast<std::uint32_t>(i), offset};
                }
            }
        }
        return GraphicsFrameError::InvalidInput;
    }

    GraphicsResult<GraphicsSpan<std::uint8_t>> import(std::uint32_t storageIndex, std::uint64_t byteOffset,
                                                      std::uint64_t bytes, std::size_t alignment) const noexcept override {
        if (storageIndex >= blocks.size()) return GraphicsFrameError::InvalidInput;
        const auto& block = blocks[storageIndex];
        if (byteOffset > block.size() || bytes > block.size() - byteOffset) return GraphicsFrameError::InvalidInput;
        if ((reinterpret_cast<std::uintptr_t>(block.data() + byteOffset) % alignment) != 0U) return GraphicsFrameError::InvalidInput;
        return GraphicsFrameAssembler::slice<std::uint8_t>(block, static_cast<std::size_t>(byteOffset), static_cast<std::size_t>(bytes));
    }
};

struct FailingImporter final : GraphicsWireSpanImporter {
    const GraphicsWireSpanImporter& inner;
    std::size_t failOnCall = 1;
    GraphicsFrameError error = GraphicsFrameError::StaleGeneration;
    mutable std::size_t calls = 0;

    FailingImporter(const GraphicsWireSpanImporter& i, std::size_t n, GraphicsFrameError e) : inner(i), failOnCall(n), error(e) {}
    GraphicsResult<GraphicsSpan<std::uint8_t>> import(std::uint32_t storageIndex, std::uint64_t byteOffset,
                                                      std::uint64_t bytes, std::size_t alignment) const noexcept override {
        if (++calls == failOnCall) return error;
        return inner.import(storageIndex, byteOffset, bytes, alignment);
    }
};

struct UnalignedBypassImporter final : GraphicsWireSpanImporter {
    GraphicsSpan<std::uint8_t> unaligned;
    GraphicsResult<GraphicsSpan<std::uint8_t>> import(std::uint32_t, std::uint64_t, std::uint64_t, std::size_t) const noexcept override {
        return unaligned;
    }
};

std::vector<std::uint8_t> encodeFrame(const GraphicsFrame& frame, const GraphicsWireStorageResolver& resolver) {
    std::vector<std::uint8_t> wire;
    WireWriter writer(wire);
    auto encoded = encodeGraphicsFrameBody(frame, resolver, writer);
    assert(encoded && encoded.value() == wire.size());
    return wire;
}

GraphicsResult<GraphicsFrame> decodeBytes(const std::vector<std::uint8_t>& wire, const GraphicsWireSpanImporter& importer,
                                          std::size_t* consumed = nullptr) {
    WireReader reader(wire.data(), wire.size());
    auto res = decodeGraphicsFrameBody(reader, importer, GraphicsFrameContext::local());
    if (consumed) *consumed = wire.size() - reader.remaining();
    return res;
}

void writeU32At(std::vector<std::uint8_t>& buf, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) buf[offset + i] = static_cast<std::uint8_t>(value >> (8U * i));
}

void writeU16At(std::vector<std::uint8_t>& buf, std::size_t offset, std::uint16_t value) {
    for (unsigned i = 0; i < 2; ++i) buf[offset + i] = static_cast<std::uint8_t>(value >> (8U * i));
}

void writeU64At(std::vector<std::uint8_t>& buf, std::size_t offset, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) buf[offset + i] = static_cast<std::uint8_t>(value >> (8U * i));
}

void roundTripImage() {
    StorageArena arena;
    GraphicsFrameAssembler srcBuilder;
    const auto blk = arena.addBlock(srcBuilder, 256, 16);

    GraphicsImage img;
    img.pixels = arena.writeAt<std::uint8_t>(blk, 17, {10, 20, 30, 40, 50, 60});
    img.width = 2; img.height = 2; img.stride = 3;
    img.bitsPerPixel = 12; img.declaredMonoSourceBits = 12; img.sourceFormat = -7;
    img.pixelFormat = GraphicsImagePixelFormat::Mono8;
    img.bitAlignment = GraphicsImageBitAlignment::LeastSignificant;
    img.frameSequence = 9876543210ULL;

    InitialView3D view{{0.1, 0.2, 0.3}, {0.0, 1.0, 0.0}, 2.5, true};
    GraphicsFrameMetadata meta{"src-\xED\x95\x9C\xEA\xB8\x80", "cohort-\xC2\xB5m", "frame-1", 42ULL};
    srcBuilder.metadata() = meta;
    srcBuilder.content().fileOrigin = {true, GraphicsFrameComponent::Image};
    srcBuilder.content().images.push_back({{"img-0", "Image 0", "grp", "", GraphicsImageRegistration::Unregistered, ""}, img, view});
    auto srcFrame = std::move(srcBuilder).publish();
    assert(srcFrame);

    const auto wire = encodeFrame(srcFrame.value(), arena);
    std::size_t consumed = 0;
    auto decoded = decodeBytes(wire, arena, &consumed);
    assert(decoded && consumed == wire.size());
    const auto& df = decoded.value();
    assert(df.isValid() && df.images().size() == 1 && df.ranges().empty() && df.pointClouds().empty() && df.surfaces().empty());
    assert(df.metadata().sourceName == meta.sourceName && df.metadata().cohortId == meta.cohortId && df.metadata().frameId == meta.frameId);
    assert(df.metadata().frameIndex == 42ULL && GraphicsFrameAccess::fileOrigin(df).loaded && GraphicsFrameAccess::fileOrigin(df).component == GraphicsFrameComponent::Image);
    const auto& di = df.images()[0];
    assert(di.descriptor.id == "img-0" && di.descriptor.displayName == "Image 0" && di.descriptor.groupId == "grp");
    assert(di.descriptor.registration == GraphicsImageRegistration::Unregistered && di.initialView == view);
    assert(di.payload.width == 2 && di.payload.height == 2 && di.payload.stride == 3);
    assert(di.payload.bitsPerPixel == 12 && di.payload.declaredMonoSourceBits == 12 && di.payload.sourceFormat == -7);
    assert(di.payload.pixelFormat == GraphicsImagePixelFormat::Mono8 && di.payload.bitAlignment == GraphicsImageBitAlignment::LeastSignificant);
    assert(di.payload.frameSequence == 9876543210ULL);
    assert(di.payload.pixels.data() == img.pixels.data() && di.payload.pixels.size() == img.pixels.size());
    assert(di.payload.pixels.allocation() == arena.blocks[blk].allocation());
}

void roundTripRangeAllChannels() {
    StorageArena arena;
    GraphicsFrameAssembler srcBuilder;
    const auto blk0 = arena.addBlock(srcBuilder, 1024, 16);
    const auto blk1 = arena.addBlock(srcBuilder, 1024, 16);

    RangeFrame r;
    r.width = 2; r.height = 2;
    r.lengthUnit = GraphicsLengthUnit::Micrometer;
    r.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    r.xScale = 0.5; r.yScale = 0.25; r.zScale = 0.1;
    r.xOffset = -1.0; r.yOffset = 2.0; r.zOffset = 3.0;
    r.rangeBits = 14; r.intensityBits = 12; r.confidenceBits = 8;
    r.sensorType = "Gocator"; r.frameId = "rf-1";
    r.rangeField = {"z", "Height", "\xC2\xB5m", MeasurementValueDomain::Calibrated, MeasurementSampleKind::GridSample, 14};
    r.intensityField = {"i", "Intensity", "", MeasurementValueDomain::Decoded, MeasurementSampleKind::GridSample, 12};
    r.confidenceField = {"c", "Confidence", "%", MeasurementValueDomain::Derived, MeasurementSampleKind::Scalar, 8};

    r.zValues = arena.writeAt<float>(blk0, 16, {1.f, 2.f, 3.f, 4.f});
    r.xValues = arena.writeAt<float>(blk0, 48, {0.f, 1.f, 0.f, 1.f});
    r.yValues = arena.writeAt<float>(blk0, 80, {0.f, 0.f, 1.f, 1.f});
    r.validMask = arena.writeAt<std::uint8_t>(blk0, 101, {1, 1, 0, 1});
    r.intensityValidMask = arena.writeAt<std::uint8_t>(blk0, 109, {1, 0, 1, 1});
    r.confidenceValidMask = arena.writeAt<std::uint8_t>(blk0, 117, {1, 1, 1, 1});
    r.intensity = arena.writeAt<float>(blk1, 8, {10.f, 20.f, 30.f, 40.f});
    r.confidence = arena.writeAt<float>(blk1, 32, {0.1f, 0.2f, 0.3f, 0.4f});
    r.rangeRaw = arena.writeAt<std::uint16_t>(blk1, 58, {100, 200, 300, 400});
    r.intensityRaw = arena.writeAt<std::uint16_t>(blk1, 70, {10, 20, 30, 40});
    r.confidenceRaw = arena.writeAt<std::uint16_t>(blk1, 82, {1, 2, 3, 4});
    r.rgb = arena.writeAt<std::uint8_t>(blk1, 95, {1,2,3, 4,5,6, 7,8,9, 10,11,12});

    InitialView3D view{{0.0, 0.0, -1.0}, {0.0, 1.0, 0.0}, 1.25, false};
    srcBuilder.content().ranges.push_back({{"rng-0", "Range 0", "g1", "", GraphicsImageRegistration::Unspecified, ""}, r, view});
    auto srcFrame = std::move(srcBuilder).publish();
    assert(srcFrame);

    const auto wire = encodeFrame(srcFrame.value(), arena);
    std::size_t consumed = 0;
    auto decoded = decodeBytes(wire, arena, &consumed);
    assert(decoded && consumed == wire.size());
    const auto& dr = decoded.value().ranges()[0];
    assert(dr.initialView == view);
    const auto& p = dr.payload;
    assert(p.width == 2 && p.height == 2 && p.lengthUnit == GraphicsLengthUnit::Micrometer);
    assert(p.xyCoordinateMode == RangeFrameXYCoordinateMode::ExplicitXY);
    assert(p.rangeBits == 14 && p.intensityBits == 12 && p.confidenceBits == 8);
    assert(p.sensorType == "Gocator" && p.frameId == "rf-1");
    assert(p.rangeField.id == "z" && p.rangeField.unitSymbol == "\xC2\xB5m" && p.rangeField.bitsPerSample == 14);
    assert(p.intensityField.domain == MeasurementValueDomain::Decoded && p.confidenceField.sampleKind == MeasurementSampleKind::Scalar);
    assert(p.zValues.data() == r.zValues.data() && p.xValues.data() == r.xValues.data() && p.yValues.data() == r.yValues.data());
    assert(p.validMask.data() == r.validMask.data() && p.intensityValidMask.data() == r.intensityValidMask.data() && p.confidenceValidMask.data() == r.confidenceValidMask.data());
    assert(p.intensity.data() == r.intensity.data() && p.confidence.data() == r.confidence.data());
    assert(p.rangeRaw.data() == r.rangeRaw.data() && p.intensityRaw.data() == r.intensityRaw.data() && p.confidenceRaw.data() == r.confidenceRaw.data());
    assert(p.rgb.data() == r.rgb.data());
    assert(p.zValues.allocation() == arena.blocks[blk0].allocation() && p.rgb.allocation() == arena.blocks[blk1].allocation());
}

void roundTripMixedOverlapping() {
    StorageArena arena;
    GraphicsFrameAssembler srcBuilder;
    const auto blk0 = arena.addBlock(srcBuilder, 1024, 16);
    const auto blk1 = arena.addBlock(srcBuilder, 1024, 16);

    GraphicsImage img;
    img.pixels = arena.writeAt<std::uint8_t>(blk0, 5, {7, 8, 9, 10});
    img.width = 2; img.height = 2; img.stride = 2;
    img.pixelFormat = GraphicsImagePixelFormat::Mono8;

    RangeFrame rng;
    rng.width = 2; rng.height = 1;
    rng.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
    rng.zValues = arena.writeAt<float>(blk0, 16, {1.5f, 2.5f});

    auto sharedXyz = arena.writeAt<float>(blk1, 16, {0.f, 0.f, 0.f,  1.f, 0.f, 0.f,  0.f, 1.f, 0.f});
    auto sharedScalars = arena.writeAt<float>(blk1, 64, {11.f, 22.f, 33.f});
    auto sharedRgb = arena.writeAt<std::uint8_t>(blk1, 83, {1,2,3, 4,5,6, 7,8,9});
    auto tris = arena.writeAt<std::uint32_t>(blk1, 100, {0, 1, 2});

    PointCloudData cloud;
    cloud.coordinateUnit = GraphicsLengthUnit::Nanometer;
    cloud.xyz = sharedXyz;
    cloud.rgb = sharedRgb;
    cloud.scalarFields.push_back({"height", sharedScalars, {"h", "Height", "nm", MeasurementValueDomain::Calibrated, MeasurementSampleKind::Point, 32}});
    cloud.scalarFields.push_back({"alias", sharedScalars, {"a", "Alias", "nm", MeasurementValueDomain::Derived, MeasurementSampleKind::Point, 32}});

    SurfaceMeshData mesh;
    mesh.coordinateUnit = GraphicsLengthUnit::Unspecified;
    mesh.xyz = sharedXyz;
    mesh.triangles = tris;
    mesh.scalars = sharedScalars;
    mesh.rgb = sharedRgb;
    mesh.scalarFields.push_back({"s0", sharedScalars, {"s0", "S0", "", MeasurementValueDomain::Native, MeasurementSampleKind::Point, 0}});

    srcBuilder.metadata() = {"mix", "c", "f", 9ULL};
    srcBuilder.content().fileOrigin.component = GraphicsFrameComponent::All;
    srcBuilder.content().images.push_back({{"img", "Img", "g", "rng", GraphicsImageRegistration::RegisteredToRange, ""}, img, std::nullopt});
    srcBuilder.content().ranges.push_back({{"rng", "Rng", "g", "", GraphicsImageRegistration::Unspecified, ""}, rng, std::nullopt});
    srcBuilder.content().pointClouds.push_back({{"pc", "PC", "g", "", GraphicsImageRegistration::Unspecified, "rng"}, cloud, std::nullopt});
    srcBuilder.content().surfaces.push_back({{"surf", "Surf", "g", "", GraphicsImageRegistration::Unspecified, "rng"}, mesh, std::nullopt});
    auto srcFrame = std::move(srcBuilder).publish();
    assert(srcFrame);

    const auto wire = encodeFrame(srcFrame.value(), arena);
    std::size_t consumed = 0;
    auto decoded = decodeBytes(wire, arena, &consumed);
    assert(decoded && consumed == wire.size());
    const auto& df = decoded.value();
    assert(df.isValid() && df.images().size() == 1 && df.ranges().size() == 1 && df.pointClouds().size() == 1 && df.surfaces().size() == 1);
    assert(df.images()[0].payload.pixels.data() == img.pixels.data());
    assert(df.ranges()[0].payload.zValues.data() == rng.zValues.data());
    assert(df.pointClouds()[0].payload.xyz.data() == sharedXyz.data());
    assert(df.pointClouds()[0].payload.scalarFields[0].values.data() == sharedScalars.data());
    assert(df.pointClouds()[0].payload.scalarFields[1].values.data() == sharedScalars.data());
    assert(df.surfaces()[0].payload.xyz.data() == sharedXyz.data());
    assert(df.surfaces()[0].payload.triangles.data() == tris.data());
    assert(df.surfaces()[0].payload.scalars.data() == sharedScalars.data());
    assert(df.surfaces()[0].payload.rgb.data() == sharedRgb.data());
    assert(df.surfaces()[0].payload.scalarFields[0].values.data() == sharedScalars.data());
    assert(df.surfaces()[0].descriptor.sourceGridResourceId == "rng");
    assert(df.images()[0].descriptor.registeredResourceId == "rng");
    assert(df.images()[0].descriptor.registration == GraphicsImageRegistration::RegisteredToRange);
}

void malformedInputs() {
    // Offsets in a frame with one resource that has a one-letter id and no other names.
    constexpr std::uint32_t kCapture = 48U; // empty capture information
    constexpr std::size_t kRecord = 36U; // frame header, three empty names and no attributes
    constexpr std::size_t kPayload = kRecord + 20U + 21U + kCapture; // record header and five names
    StorageArena arena;
    GraphicsFrameAssembler b;
    const auto blk = arena.addBlock(b, 1024, 16);

    // Build a small valid image frame for byte-by-byte truncation and mutation tests.
    GraphicsImage img;
    img.pixels = arena.writeAt<std::uint8_t>(blk, 0, {42});
    img.width = 1; img.height = 1; img.stride = 1; img.pixelFormat = GraphicsImagePixelFormat::Mono8;
    b.addImage("i", img);
    auto smallFrame = std::move(b).publish().value();
    const auto smallWire = encodeFrame(smallFrame, arena);

    // 1. Truncation at every byte
    for (std::size_t n = 0; n < smallWire.size(); ++n) {
        WireReader r(smallWire.data(), n);
        auto res = decodeGraphicsFrameBody(r, arena, GraphicsFrameContext::local());
        assert(!res && res.error() == GraphicsFrameError::InvalidInput);
    }

    // Helper for point cloud & surface & range mutation tests
    auto makeRangeWire = [&]() {
        GraphicsFrameAssembler rb;
        RangeFrame rf; rf.width = 1; rf.height = 1;
        rf.zValues = arena.writeAt<float>(blk, 16, {1.f});
        rb.addRange("r", rf);
        return encodeFrame(std::move(rb).publish().value(), arena);
    };
    auto makeSurfaceWire = [&]() {
        GraphicsFrameAssembler sb;
        SurfaceMeshData sm;
        sm.xyz = arena.writeAt<float>(blk, 32, {0.f, 0.f, 0.f,  1.f, 0.f, 0.f,  0.f, 1.f, 0.f});
        sm.triangles = arena.writeAt<std::uint32_t>(blk, 96, {0, 1, 2});
        ScalarField sf; sf.name = "s"; sf.values = arena.writeAt<float>(blk, 128, {1.f, 2.f, 3.f});
        sm.scalarFields.push_back(sf);
        sb.addSurface("m", sm);
        return encodeFrame(std::move(sb).publish().value(), arena);
    };
    const auto rangeWire = makeRangeWire();
    const auto surfaceWire = makeSurfaceWire();

    auto expectInvalid = [&](std::vector<std::uint8_t> mutated, GraphicsFrameError expected = GraphicsFrameError::InvalidInput) {
        auto res = decodeBytes(mutated, arena);
        assert(!res && res.error() == expected);
    };

    // 2. Length/count overflow
    {
        auto w = smallWire; writeU32At(w, kRecord + 4, 19U); expectInvalid(w); // resourceBytes < 20
        w = smallWire; writeU32At(w, kRecord + 4, 101U + kCapture + 1U); expectInvalid(w); // resourceBytes > remaining
        w = smallWire; w.push_back(0); writeU32At(w, kRecord + 4, 101U + kCapture + 1U); expectInvalid(w); // trailing unparsed byte inside resourceBytes
        // Image stride * height overflow & width > INT_MAX
        w = smallWire; writeU32At(w, kPayload + 0, 0x80000000U); expectInvalid(w); // width > INT_MAX
        w = smallWire; writeU32At(w, kPayload + 4, 0x7FFFFFFFU); writeU32At(w, kPayload + 8, 0x7FFFFFFFU); expectInvalid(w); // stride * height overflow
        // Span byteOffset + bytes overflow & elementCount * sizeof(T) overflow
        w = rangeWire; writeU64At(w, w.size() - 16, (std::numeric_limits<std::uint64_t>::max)() - 1U); expectInvalid(w);
        w = surfaceWire; writeU64At(w, surfaceWire.size() - 8, (std::numeric_limits<std::uint64_t>::max)() / 2U); expectInvalid(w);
        // Range width * height overflow
        w = rangeWire; writeU32At(w, kPayload + 0, 0x10000U); writeU32At(w, kPayload + 4, 0x10000U); expectInvalid(w);
        // bitsPerSample > 255 in Range rangeField
        w = rangeWire;
        // Locate rangeField.bitsPerSample in rangeWire (right before the 24-byte span row - wait: rangeField, intensityField, confidenceField)
        // Use surfaceWire's scalar descriptor bitsPerSample (in the payload: unit/res(4) + name(5) + 3 strings(12) + domain(2) + sampleKind(2) = 25)
        w = surfaceWire;
        writeU32At(w, kPayload + 25, 256U);
        expectInvalid(w);
    }

    // 3. Misalignment
    {
        auto w = rangeWire;
        writeU64At(w, w.size() - 16, 18ULL); // 18 is not 4-byte aligned for float Z
        expectInvalid(w);

        UnalignedBypassImporter badImporter;
        badImporter.unaligned = GraphicsFrameAssembler::slice<std::uint8_t>(arena.blocks[blk], 17, 4).value();
        auto res = decodeBytes(rangeWire, badImporter);
        assert(!res && res.error() == GraphicsFrameError::InvalidInput);
    }

    // 4. Out-of-range triangle
    {
        arena.writeAt<std::uint32_t>(blk, 96, {0, 1, 3}); // vertex count is 3 -> index 3 out of range
        expectInvalid(surfaceWire);
        arena.writeAt<std::uint32_t>(blk, 96, {0, 1, (std::numeric_limits<std::uint32_t>::max)()});
        expectInvalid(surfaceWire);
        arena.writeAt<std::uint32_t>(blk, 96, {0, 1, 2});
    }

    // 5. Duplicate or missing required role & invalid cross-resource relationships
    {
        // Image with spanCount = 0 (missing Pixels)
        auto w = smallWire; w.resize(w.size() - 24); writeU32At(w, kRecord + 4, 101U + kCapture - 24U); writeU32At(w, kRecord + 8, 0U); expectInvalid(w);
        // Image with spanCount = 2 (duplicate Pixels)
        w = smallWire; w.insert(w.end(), smallWire.end() - 24, smallWire.end()); writeU32At(w, kRecord + 4, 101U + kCapture + 24U); writeU32At(w, kRecord + 8, 2U); expectInvalid(w);
        // Image with wrong role (Z instead of Pixels)
        w = smallWire; writeU16At(w, w.size() - 24, static_cast<std::uint16_t>(SpanRole::Z)); expectInvalid(w);
        // Range missing Z (replaced with Intensity)
        w = rangeWire; writeU16At(w, w.size() - 24, static_cast<std::uint16_t>(SpanRole::Intensity)); expectInvalid(w);
        // Range duplicate Z
        w = rangeWire; w.insert(w.end(), rangeWire.end() - 24, rangeWire.end()); writeU32At(w, kRecord + 4, 245U + kCapture + 24U); writeU32At(w, kRecord + 8, 2U); expectInvalid(w);
        // Range X without Y
        {
            GraphicsFrameAssembler rb;
            RangeFrame rf; rf.width = 1; rf.height = 1; rf.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
            rf.zValues = arena.writeAt<float>(blk, 16, {1.f});
            rf.xValues = arena.writeAt<float>(blk, 20, {0.f});
            rf.yValues = arena.writeAt<float>(blk, 24, {0.f});
            rb.addRange("r", rf);
            auto rw = encodeFrame(std::move(rb).publish().value(), arena);
            rw.resize(rw.size() - 24); // drop Y row
            writeU32At(rw, kRecord + 4, 245U + kCapture + 24U);
            writeU32At(rw, kRecord + 8, 2U);
            expectInvalid(rw);
        }
        // Duplicate resource ID and missing registration target
        {
            GraphicsFrameAssembler db;
            db.addImage("dup", img);
            auto w1 = encodeFrame(std::move(db).publish().value(), arena);
            std::vector<std::uint8_t> two = w1;
            two.insert(two.end(), w1.begin() + kRecord, w1.end());
            writeU32At(two, 0, 2U);
            expectInvalid(two);

            GraphicsFrameAssembler mb;
            mb.content().images.push_back({{"img", "Img", "g", "missing-range", GraphicsImageRegistration::RegisteredToRange, ""}, img, std::nullopt});
            // Manually encode via wire by mutating a valid registered frame's registration target
            GraphicsFrameAssembler vb;
            RangeFrame rf; rf.width = 1; rf.height = 1; rf.zValues = arena.writeAt<float>(blk, 16, {1.f});
            vb.content().images.push_back({{"img", "Img", "g", "rng", GraphicsImageRegistration::RegisteredToRange, ""}, img, std::nullopt});
            vb.content().ranges.push_back({{"rng", "Rng", "g", "", GraphicsImageRegistration::Unspecified, ""}, rf, std::nullopt});
            auto mw = encodeFrame(std::move(vb).publish().value(), arena);
            // After the record header and the names "img", "Img" and "g".
            constexpr std::size_t kTarget = kRecord + 20U + 7U + 7U + 5U + 4U;
            assert(mw[kTarget] == 'r');
            mw[kTarget] = 'x'; // mutate registeredResourceId "rng" -> "xng"
            expectInvalid(mw);
        }
        // Surface missing Triangles (replaced with SurfaceScalars of wrong/right count)
        w = surfaceWire;
        const std::size_t triRow = w.size() - 48; // XYZ, Triangles, Field
        writeU16At(w, triRow, static_cast<std::uint16_t>(SpanRole::SurfaceScalars));
        expectInvalid(w);
        // Surface duplicate Field roleIndex 0
        w = surfaceWire;
        w.insert(w.end(), w.end() - 24, w.end());
        writeU32At(w, kRecord + 4, 166U + kCapture + 24U);
        writeU32At(w, kRecord + 8, 4U);
        expectInvalid(w);
        // Surface Field missing (roleIndex 1 instead of 0)
        w = surfaceWire;
        writeU16At(w, w.size() - 22, 1U);
        expectInvalid(w);
    }

    // 6. Bad enum
    {
        auto w = smallWire; writeU32At(w, 4, 2U); expectInvalid(w); // frameFlags
        w = smallWire; writeU32At(w, 16, 0x10U); expectInvalid(w); // component of the file
        w = smallWire; writeU16At(w, kRecord, 99U); expectInvalid(w); // ResourceKind
        w = smallWire; writeU16At(w, kRecord + 2, 2U); expectInvalid(w); // resource flags
        w = smallWire; writeU32At(w, kRecord + 16, 4U); expectInvalid(w); // registration
        w = smallWire; writeU32At(w, kPayload + 20, 1U); expectInvalid(w); // ImageFormat::Unknown
        w = smallWire; writeU32At(w, kPayload + 20, 999U); expectInvalid(w); // ImageFormat out of range
        w = smallWire; w[kPayload + 24] = 3U; expectInvalid(w); // bitAlignment
        w = rangeWire; writeU16At(w, kPayload + 8, 0U); expectInvalid(w); // lengthUnit 0
        w = rangeWire; writeU16At(w, kPayload + 10, 9U); expectInvalid(w); // xyMode 9
        w = surfaceWire; writeU16At(w, kPayload + 21, 0U); expectInvalid(w); // domain 0
        w = surfaceWire; writeU16At(w, kPayload + 23, 9U); expectInvalid(w); // sampleKind 9
    }

    // 7. Bad UTF-8
    {
        const std::array<std::vector<std::uint8_t>, 5> badUtf8 = {{
            {0x80},             // lone continuation
            {0xC0, 0xAF},       // overlong
            {0xED, 0xA0, 0x80}, // UTF-16 surrogate
            {0xF4, 0x90, 0x80, 0x80}, // > U+10FFFF
            {0xC2},             // truncated 2-byte
        }};
        for (const auto& bytes : badUtf8) {
            GraphicsFrameAssembler ub;
            ub.metadata().sourceName.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            ub.addImage("i", img);
            const auto wire = encodeFrame(std::move(ub).publish().value(), arena);
            expectInvalid(wire);
        }
    }

    // 8. Oversized counts
    {
        auto w = smallWire; writeU32At(w, 0, 0U); expectInvalid(w); // 0 resources
        w = smallWire; writeU32At(w, 0, static_cast<std::uint32_t>(kMaxResources + 1U)); expectInvalid(w, GraphicsFrameError::Capacity);
        w = smallWire; writeU32At(w, 0, 100U); expectInvalid(w); // exceeds remaining bytes
        w = smallWire; writeU32At(w, kRecord + 8, static_cast<std::uint32_t>(kMaxSpans + 1U)); expectInvalid(w, GraphicsFrameError::Capacity);
        w = surfaceWire; writeU32At(w, kRecord + 12, static_cast<std::uint32_t>(kMaxSpans + 1U)); expectInvalid(w, GraphicsFrameError::Capacity);
        w = smallWire; writeU32At(w, w.size() - 20, static_cast<std::uint32_t>(kMaxStorageRefs)); expectInvalid(w); // storageIndex >= kMaxStorageRefs
        // String > kMaxStringBytes
        w = smallWire; writeU32At(w, 20, static_cast<std::uint32_t>(kMaxStringBytes + 1U)); expectInvalid(w, GraphicsFrameError::Capacity);
    }

    // 9. Importer failure
    {
        FailingImporter failFirst(arena, 1, GraphicsFrameError::StaleGeneration);
        auto res = decodeBytes(rangeWire, failFirst);
        assert(!res && res.error() == GraphicsFrameError::StaleGeneration);

        FailingImporter failSecond(arena, 2, GraphicsFrameError::Disconnected);
        auto res2 = decodeBytes(surfaceWire, failSecond);
        assert(!res2 && res2.error() == GraphicsFrameError::Disconnected);
    }
}

void noAllocationProportionalToSampleBytes() {
    constexpr std::size_t kSmallBytes = 256U;
    constexpr std::size_t kLargeBytes = 16U * 1024U * 1024U;

    auto measure = [](std::size_t sampleBytes) {
        StorageArena arena;
        GraphicsFrameAssembler builder;
        const auto blk = arena.addBlock(builder, sampleBytes, 16);
        GraphicsImage img;
        img.pixels = GraphicsFrameAssembler::slice<std::uint8_t>(arena.blocks[blk], 0, sampleBytes).value();
        img.width = static_cast<int>(sampleBytes);
        img.height = 1;
        img.stride = static_cast<int>(sampleBytes);
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("img", img);
        const auto frame = std::move(builder).publish().value();

        std::vector<std::uint8_t> wire;
        wire.reserve(4096);
        WireWriter writer(wire);
        std::size_t encodeCount = 0, encodeBytes = 0;
        {
            ScopedAllocTracker tracker;
            auto encoded = encodeGraphicsFrameBody(frame, arena, writer);
            assert(encoded);
            encodeCount = tracker.count();
            encodeBytes = tracker.bytes();
        }
        assert(encodeCount == 0U && encodeBytes == 0U);

        WireReader reader(wire.data(), wire.size());
        std::size_t decodeCount = 0, decodeBytes = 0;
        GraphicsResult<GraphicsFrame> decoded(GraphicsFrameError::InvalidInput);
        {
            ScopedAllocTracker tracker;
            decoded = decodeGraphicsFrameBody(reader, arena, GraphicsFrameContext::local());
            decodeCount = tracker.count();
            decodeBytes = tracker.bytes();
        }
        assert(decoded && decoded.value().images()[0].payload.pixels.data() == img.pixels.data());
        return std::pair<std::size_t, std::size_t>{decodeCount, decodeBytes};
    };

    const auto smallStats = measure(kSmallBytes);
    const auto largeStats = measure(kLargeBytes);
    assert(smallStats == largeStats);
    assert(largeStats.second < 4096U);
}

void pooledDecodeWithLongNamesAllocatesNothing() {
    StorageArena arena;
    GraphicsFrameAssembler srcBuilder;
    const auto blk = arena.addBlock(srcBuilder, 256, 16);
    GraphicsImage img;
    img.pixels = GraphicsFrameAssembler::slice<std::uint8_t>(arena.blocks[blk], 0, 64).value();
    img.width = 8; img.height = 8; img.stride = 8;
    img.pixelFormat = GraphicsImagePixelFormat::Mono8;
    srcBuilder.addImage("wire.zero-alloc.intensity-image", img, "Wire image display name", "wire.zero-alloc.sensor-group");
    RangeFrame range;
    range.width = 4; range.height = 4;
    range.zValues = arena.writeAt<float>(blk, 128, std::vector<float>(16U, 2.5F));
    range.intensityField.id = "wire.zero-alloc.intensity-field";
    range.sensorType = "wire.zero-alloc.sensor-type";
    srcBuilder.addRange("wire.zero-alloc.height-range", range, "Wire range display name", "wire.zero-alloc.sensor-group");
    GraphicsFrameMetadata metadata;
    metadata.sourceName = "wire.zero-alloc.decoded-source-name";
    metadata.frameId = "wire.zero-alloc.frame-identifier";
    srcBuilder.metadata() = metadata;
    const auto wire = encodeFrame(std::move(srcBuilder).publish().value(), arena);

    // Each decoded frame is released before the next one, so one recycled slot serves every decode.
    auto pool = GraphicsFrameContentPool::create(2U);
    GraphicsFrameContext context = GraphicsFrameContext::local().withContentPool(pool);
    const auto decodeOnce = [&] {
        WireReader reader(wire.data(), wire.size());
        auto decoded = decodeGraphicsFrameBody(reader, arena, context);
        assert(decoded && reader.remaining() == 0U);
        assert(decoded.value().metadata().sourceName == metadata.sourceName);
        assert(decoded.value().ranges()[0].payload.intensityField.id == range.intensityField.id);
        assert(decoded.value().images()[0].descriptor.groupId == "wire.zero-alloc.sensor-group");
    };
    for (int i = 0; i < 4; ++i) decodeOnce();
    {
        ScopedAllocTracker tracker;
        for (int i = 0; i < 32; ++i) decodeOnce();
        assert(tracker.count() == 0U);
    }
    const auto stats = pool->stats();
    assert(stats.createdSlots == 1U && stats.inUse == 0U && stats.fallbacks == 0U && stats.acquisitions == 36U);

    // A refused body publishes nothing and returns its slot reset.
    std::vector<std::uint8_t> truncated(wire.begin(), wire.end() - 8);
    WireReader reader(truncated.data(), truncated.size());
    assert(!decodeGraphicsFrameBody(reader, arena, context));
    assert(pool->stats().inUse == 0U);
    decodeOnce();
}

int main()
{
    pooledDecodeWithLongNamesAllocatesNothing();
    geometryEncoding(false);
    geometryEncoding(true);
    rangeEncoding();
    resolverFailure();
    imageEncoding();
    roundTripImage();
    roundTripRangeAllChannels();
    roundTripMixedOverlapping();
    malformedInputs();
    noAllocationProportionalToSampleBytes();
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
