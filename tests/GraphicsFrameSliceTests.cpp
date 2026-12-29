#ifdef NDEBUG
#undef NDEBUG
#endif
#include "data/GraphicsResourceAssembly.h"
#include "engine/GraphicsFrameAccounting.h"
#include "engine/GraphicsFrameInternals.h"
#include "backend/GraphicsEngine.h"
#include <array>
#include <cassert>
#include <limits>
#include <memory>

namespace {
class SliceAllocator final : public GraphicsFrameAllocator
{
    class Backing final : public GraphicsAllocation
    {
    public:
        Backing(std::byte* storage, int* publishes) : GraphicsAllocation(storage, 512, GraphicsAllocationOrigin::Managed, 1, GraphicsAllocationState::Writable), m_publishes(publishes) {}
    private:
        void onPublish() noexcept override { ++*m_publishes; }
        void destroy() noexcept override { delete this; }
        int* m_publishes;
    };
public:
    SliceAllocator() : backing(GraphicsAllocationRef::adoptNew(new Backing(storage.data(), &publishes))) {}
    GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t bytes, std::size_t alignment) noexcept override
    {
        if (backing->state() != GraphicsAllocationState::Writable) return GraphicsFrameError::Allocation;
        if (alignment > 64) return GraphicsFrameError::Allocation;
        if (bad == 1) return GraphicsAllocationSlice{backing, 1, bytes};
        if (bad == 2) return GraphicsAllocationSlice{backing, 512, bytes};
        const auto offset = (cursor + alignment - 1) & ~(alignment - 1);
        if (offset > 512 || bytes > 512 - offset) return GraphicsFrameError::Allocation;
        cursor = offset + bytes;
        return GraphicsAllocationSlice{backing, offset, bytes};
    }
    alignas(64) std::array<std::byte, 512> storage{};
    int publishes = 0;
    GraphicsAllocationRef backing;
    std::size_t cursor = 0;
    int bad = 0;
};

template<class T> GraphicsSpan<T> reserve(GraphicsFrameAssembler& b, std::size_t count, std::size_t alignment)
{
    auto region = b.reserve<T>(count, alignment).value();
    for (auto& value : region) value = T{};
    return b.seal(std::move(region));
}

struct Visitor
{
    std::size_t seen = 0;
    const GraphicsAllocation* backing = nullptr;
    template<class T> void operator()(const GraphicsSpan<T>& span, std::size_t alignment, std::size_t offset) noexcept
    {
        assert(alignment >= alignof(T) && offset % alignment == 0U);
        assert(offset == span.byteOffset());
        if (!span.empty()) { assert(span.allocation().get() == backing); ++seen; }
    }
};

void sharedSlices()
{
    auto allocator = std::make_shared<SliceAllocator>();
    GraphicsFrameContext context(allocator);
    GraphicsFrameAssembler builder(context);
    // Allocate in a different order from resource traversal.
    auto xyz = reserve<float>(builder, 9, 16);       // 0
    auto pixels = reserve<std::uint8_t>(builder, 3, 1); // 36
    auto triangles = reserve<std::uint32_t>(builder, 3, 8); // 40
    auto z = reserve<float>(builder, 3, 16);         // 64
    auto intensity = reserve<float>(builder, 3, 4);  // 76
    auto colors = reserve<std::uint8_t>(builder, 9, 1); // 88
    assert(xyz.byteOffset() == 0 && pixels.byteOffset() == 36 && triangles.byteOffset() == 40);
    assert(z.byteOffset() == 64 && intensity.byteOffset() == 76 && colors.byteOffset() == 88);
    assert(z.subspan(1, 1).byteOffset() == 68);
    assert(xyz.allocation() == pixels.allocation() && z.allocation() == colors.allocation());
    auto empty = builder.reserve<float>(0);
    assert(empty && builder.seal(std::move(empty).value()).empty());
    assert(builder.reserve<float>(1, 128).error() == GraphicsFrameError::Allocation);
    assert(builder.reserve<float>((std::numeric_limits<std::size_t>::max)()).error() == GraphicsFrameError::InvalidInput);

    GraphicsImage image; image.width = 3; image.height = 1; image.stride = 3; image.bitsPerPixel = 8;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8; image.pixels = pixels;
    RangeFrame range; range.width = 3; range.height = 1;
    GraphicsResourceSamples samples(builder, "range", {}, 3, 1);
    samples.add(z, GraphicsChannelRole::CoordinateC, range.z.samples);
    samples.add(intensity, GraphicsChannelRole::Intensity, range.intensity.samples);
    PointCloudData cloud; cloud.xyz = xyz; cloud.rgb = colors;
    SurfaceMeshData surface; surface.xyz = xyz; surface.triangles = triangles; surface.scalars = intensity;
    builder.addImage("image", image).addRange("range", range).addPointCloud("cloud", cloud).addSurface("surface", surface);
    auto published = std::move(builder).publish();
    assert(published);
    assert(allocator->publishes == 1 && allocator->backing->state() == GraphicsAllocationState::Published);
    assert(builder.reserve<int>(1).error() == GraphicsFrameError::InvalidInput);
    const auto report = GraphicsFrameAccounting::measure(published.value());
    assert(report.valid && report.allocations == 1 && report.backingBytes == 512);
    Visitor visitor; visitor.backing = allocator->backing.get();
    graphics_frame_detail::forEachSpan(published.value(), visitor);
    assert(visitor.seen == 8);
}

void badSlices()
{
    auto allocator = std::make_shared<SliceAllocator>();
    GraphicsFrameContext context(allocator);
    GraphicsFrameAssembler builder(context);
    allocator->bad = 1;
    assert(builder.reserve<float>(1).error() == GraphicsFrameError::Allocation);
    allocator->bad = 2;
    assert(builder.reserve<float>(1).error() == GraphicsFrameError::Allocation);
    assert(builder.openWriteRegions() == 0);
}

void localAndManaged()
{
    auto local = GraphicsFrameContext::local().allocate(16, 8);
    assert(local && local.value().offset == 0 && local.value().size == 16);
    GraphicsEngine engine({1024});
    auto producer = engine.registerProducer({"test", 0, 1024});
    assert(producer);
    auto managed = producer.value().context().allocate(16, 8);
    assert(managed && managed.value().offset == 0 && managed.value().size == 16);
}
}
int main() { sharedSlices(); badSlices(); localAndManaged(); }
