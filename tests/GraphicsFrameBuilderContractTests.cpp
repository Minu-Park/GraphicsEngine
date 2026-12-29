// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsResourceFixture.h"
#include "engine/GraphicsFrameAccounting.h"
#include "engine/GraphicsFrameInternals.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>
#include <numeric>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#ifdef _WIN32
#include <malloc.h>
#endif

// Counts heap allocations made on the measuring thread while countNew is set.
namespace {
thread_local bool countNew = false;
thread_local std::size_t newCount = 0;

void* countedAlloc(std::size_t size, std::size_t alignment) noexcept
{
    if (countNew) ++newCount;
    const std::size_t requested = size == 0U ? 1U : size;
    if (alignment <= alignof(std::max_align_t)) return std::malloc(requested);
#ifdef _WIN32
    return _aligned_malloc(requested, alignment);
#else
    void* pointer = nullptr;
    return posix_memalign(&pointer, alignment, requested) == 0 ? pointer : nullptr;
#endif
}

void countedFree(void* pointer, std::size_t alignment) noexcept
{
#ifdef _WIN32
    if (alignment > alignof(std::max_align_t))
    {
        _aligned_free(pointer);
        return;
    }
#else
    (void)alignment;
#endif
    std::free(pointer);
}

void* countedAllocOrThrow(std::size_t size, std::size_t alignment)
{
    if (void* pointer = countedAlloc(size, alignment)) return pointer;
    throw std::bad_alloc();
}

struct ScopedNewCounter
{
    ScopedNewCounter() noexcept
    {
        newCount = 0;
        countNew = true;
    }
    ~ScopedNewCounter() { countNew = false; }
    [[nodiscard]] std::size_t count() const noexcept { return newCount; }
};
} // namespace

void* operator new(std::size_t size) { return countedAllocOrThrow(size, alignof(std::max_align_t)); }
void* operator new[](std::size_t size) { return countedAllocOrThrow(size, alignof(std::max_align_t)); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return countedAlloc(size, alignof(std::max_align_t)); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return countedAlloc(size, alignof(std::max_align_t)); }
void* operator new(std::size_t size, std::align_val_t alignment) { return countedAllocOrThrow(size, static_cast<std::size_t>(alignment)); }
void* operator new[](std::size_t size, std::align_val_t alignment) { return countedAllocOrThrow(size, static_cast<std::size_t>(alignment)); }
void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept { return countedAlloc(size, static_cast<std::size_t>(alignment)); }
void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept { return countedAlloc(size, static_cast<std::size_t>(alignment)); }
void operator delete(void* pointer) noexcept { countedFree(pointer, alignof(std::max_align_t)); }
void operator delete[](void* pointer) noexcept { countedFree(pointer, alignof(std::max_align_t)); }
void operator delete(void* pointer, std::size_t) noexcept { countedFree(pointer, alignof(std::max_align_t)); }
void operator delete[](void* pointer, std::size_t) noexcept { countedFree(pointer, alignof(std::max_align_t)); }
void operator delete(void* pointer, const std::nothrow_t&) noexcept { countedFree(pointer, alignof(std::max_align_t)); }
void operator delete[](void* pointer, const std::nothrow_t&) noexcept { countedFree(pointer, alignof(std::max_align_t)); }
void operator delete(void* pointer, std::align_val_t alignment) noexcept { countedFree(pointer, static_cast<std::size_t>(alignment)); }
void operator delete[](void* pointer, std::align_val_t alignment) noexcept { countedFree(pointer, static_cast<std::size_t>(alignment)); }
void operator delete(void* pointer, std::size_t, std::align_val_t alignment) noexcept { countedFree(pointer, static_cast<std::size_t>(alignment)); }
void operator delete[](void* pointer, std::size_t, std::align_val_t alignment) noexcept { countedFree(pointer, static_cast<std::size_t>(alignment)); }
void operator delete(void* pointer, std::align_val_t alignment, const std::nothrow_t&) noexcept { countedFree(pointer, static_cast<std::size_t>(alignment)); }
void operator delete[](void* pointer, std::align_val_t alignment, const std::nothrow_t&) noexcept { countedFree(pointer, static_cast<std::size_t>(alignment)); }

// Published samples are read-only: no mutable accessor and no vector bridge.
static_assert(std::is_same_v<decltype(std::declval<GraphicsSpan<float>&>().data()), const float*>);
static_assert(std::is_same_v<decltype(std::declval<GraphicsSpan<float>&>()[0]), const float&>);
static_assert(!std::is_convertible_v<GraphicsSpan<float>, std::vector<float>>);
static_assert(!std::is_constructible_v<GraphicsSpan<float>, const float*, std::size_t>);
// Write authority is unique: regions move but never copy, and the builder never moves.
static_assert(!std::is_copy_constructible_v<GraphicsWriteRegion<float>>);
static_assert(std::is_nothrow_move_constructible_v<GraphicsWriteRegion<float>>);
static_assert(!std::is_move_constructible_v<GraphicsFrameAssembler>);
static_assert(std::is_copy_constructible_v<GraphicsExternalBacking>);
static_assert(std::is_copy_assignable_v<GraphicsExternalBacking>);

namespace {

struct CountingOwner
{
    std::vector<std::uint16_t> samples;
};

class TrackingAllocator final : public GraphicsFrameAllocator
{
public:
    class TrackedAllocation final : public GraphicsAllocation
    {
    public:
        static GraphicsAllocation* create(std::atomic<std::size_t>* liveCount,
                                          std::atomic<GraphicsAllocationState>* lastDestroyedState,
                                          const std::size_t bytes,
                                          const std::size_t alignment) noexcept
        {
            const std::size_t effectiveAlign = alignment < alignof(TrackedAllocation) ? alignof(TrackedAllocation) : alignment;
            const std::size_t header = graphics_frame_detail::roundUp(sizeof(TrackedAllocation), effectiveAlign);
            void* raw = ::operator new(header + bytes, std::align_val_t(effectiveAlign), std::nothrow);
            if (!raw) return nullptr;
            auto* data = static_cast<std::byte*>(raw) + header;
            liveCount->fetch_add(1, std::memory_order_relaxed);
            return ::new (raw) TrackedAllocation(liveCount, lastDestroyedState, data, bytes, effectiveAlign);
        }

    private:
        TrackedAllocation(std::atomic<std::size_t>* liveCount,
                          std::atomic<GraphicsAllocationState>* lastDestroyedState,
                          std::byte* data, const std::size_t bytes,
                          const std::size_t alignment) noexcept
            : GraphicsAllocation(data, bytes, GraphicsAllocationOrigin::Managed, 1U, GraphicsAllocationState::Writable)
            , m_liveCount(liveCount)
            , m_lastDestroyedState(lastDestroyedState)
            , m_alignment(alignment)
        {
        }
        void destroy() noexcept override
        {
            m_lastDestroyedState->store(state(), std::memory_order_relaxed);
            m_liveCount->fetch_sub(1, std::memory_order_relaxed);
            const std::size_t alignment = m_alignment;
            this->~TrackedAllocation();
            ::operator delete(static_cast<void*>(this), std::align_val_t(alignment));
        }
        std::atomic<std::size_t>* m_liveCount;
        std::atomic<GraphicsAllocationState>* m_lastDestroyedState;
        std::size_t m_alignment;
    };

    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes, const std::size_t alignment) noexcept override
    {
        auto* allocation = TrackedAllocation::create(&live, &lastDestroyedState, bytes, alignment);
        if (!allocation) return GraphicsFrameError::Allocation;
        return GraphicsAllocationSlice{GraphicsAllocationRef::adoptNew(allocation), 0U, bytes};
    }

    std::atomic<std::size_t> live{0};
    std::atomic<GraphicsAllocationState> lastDestroyedState{GraphicsAllocationState::Writable};
};

void reserveAndSeal()
{
    GraphicsFrameAssembler builder;
    auto region = builder.reserve<float>(1024, 64);
    assert(region);
    assert(builder.openWriteRegions() == 1);
    assert(reinterpret_cast<std::uintptr_t>(region.value().data()) % 64 == 0);
    std::iota(region.value().begin(), region.value().end(), 0.0f);
    const float* written = region.value().data();
    auto span = builder.seal(std::move(region).value());
    assert(builder.openWriteRegions() == 0);
    assert(span.size() == 1024 && span.data() == written && span[1023] == 1023.0f);
    assert(span.allocation()->origin() == GraphicsAllocationOrigin::LocalHeap);
    assert(span.allocation()->capacity() == 1024 * sizeof(float));
    assert(span.byteOffset() == 0);
}

void abandonedRegionClosesAndFrees()
{
    GraphicsFrameAssembler builder;
    {
        auto region = builder.reserve<std::uint8_t>(16);
        assert(region && builder.openWriteRegions() == 1);
        auto moved = std::move(region).value();
        assert(moved.isOpen() && builder.openWriteRegions() == 1);
    }
    assert(builder.openWriteRegions() == 0);
}

void sealRejectsForeignRegion()
{
    GraphicsFrameAssembler first;
    GraphicsFrameAssembler second;
    auto region = first.reserve<int>(4);
    assert(region);
    auto span = second.seal(std::move(region).value());
    assert(span.empty());
    assert(first.openWriteRegions() == 1);
}

void copySharesNothingWithSource()
{
    GraphicsFrameAssembler builder;
    std::vector<double> source{1.0, 2.0, 3.0};
    auto span = builder.copy(source.data(), source.size());
    assert(span && span.value().size() == 3);
    source[0] = 9.0;
    assert(span.value()[0] == 1.0);
    assert(!builder.copy<double>(nullptr, 2));
    assert(builder.copy<double>(nullptr, 0).value().empty());
}

void adoptMovesWithoutCopy()
{
    GraphicsFrameAssembler builder;
    std::vector<std::uint32_t> values(1000, 7U);
    values.reserve(2000);
    const auto* original = values.data();
    auto span = builder.adopt(std::move(values));
    assert(span && span.value().data() == original && span.value().size() == 1000);
    // The allocation keeps the vector's whole block alive and accounts for it.
    assert(span.value().allocation()->capacity() == 2000 * sizeof(std::uint32_t));
    assert(span.value().allocation()->origin() == GraphicsAllocationOrigin::Adopted);
    assert(span.value().allocation()->state() == GraphicsAllocationState::Published);
}

void borrowReferencesImmutableAndCopiesMutable()
{
    GraphicsFrameAssembler builder;
    auto owner = std::make_shared<CountingOwner>();
    owner->samples.assign(64, 5U);
    std::weak_ptr<CountingOwner> watch = owner;
    const auto* samples = owner->samples.data();

    auto shared = builder.borrow(owner, samples, 64, GraphicsBorrow::Immutable);
    assert(shared && shared.value().data() == samples);
    assert(shared.value().allocation()->origin() == GraphicsAllocationOrigin::Borrowed);

    auto copied = builder.borrow(owner, samples, 64, GraphicsBorrow::Mutable);
    assert(copied && copied.value().data() != samples && copied.value()[63] == 5U);

    owner.reset();
    assert(!watch.expired());
    {
        auto keep = std::move(shared).value();
        assert(keep[0] == 5U);
    }
    assert(watch.expired());

    std::uint8_t bytes[8] = {};
    assert(!builder.borrow<std::uint16_t>(nullptr, reinterpret_cast<const std::uint16_t*>(bytes + 1), 2,
                                          GraphicsBorrow::Immutable));
}

void spanCopiesShareTheAllocation()
{
    GraphicsFrameAssembler builder;
    auto span = builder.adopt(std::vector<float>(8, 1.0f)).value();
    GraphicsSpan<float> copy = span;
    assert(copy.allocation() == span.allocation() && copy.data() == span.data());
    auto tail = span.subspan(6, 2);
    assert(tail.size() == 2 && tail.allocation() == span.allocation() && tail.byteOffset() == 6 * sizeof(float));
    assert(span.subspan(7, 2).empty());
}

void spansOutliveTheirBuilder()
{
    GraphicsSpan<int> kept;
    {
        GraphicsFrameAssembler builder;
        auto region = builder.reserve<int>(3).value();
        region[0] = 4; region[1] = 5; region[2] = 6;
        kept = builder.seal(std::move(region));
    }
    assert(kept.size() == 3 && kept[2] == 6);
}

void invalidRequestsAreTyped()
{
    GraphicsFrameAssembler builder;
    assert(builder.reserve<float>(1, 2).error() == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<float>((std::numeric_limits<std::size_t>::max)()).error()
           == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<std::uint8_t>(1, 3).error() == GraphicsFrameError::InvalidInput);
}

GraphicsImage makeMonoImage(GraphicsFrameAssembler& builder, const int width, const int height, const std::uint8_t fill)
{
    const std::size_t bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    auto region = builder.reserve<std::uint8_t>(bytes).value();
    std::fill(region.begin(), region.end(), fill);
    GraphicsImage image;
    image.pixels = builder.seal(std::move(region));
    image.width = width;
    image.height = height;
    image.stride = width;
    image.bitsPerPixel = 8;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    return image;
}

void addRange(GraphicsFrameAssembler& builder, const int width, const int height, const float zValue)
{
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    RangeSamples(width, height, std::vector<float>(count, zValue)).addTo(builder, "rng", "Rng", "grp");
}

/** Refers to coordinates of 2 x 2 samples that share an allocation. */
void addExplicitRange(GraphicsFrameAssembler& builder, const GraphicsSpan<float>& z, const GraphicsSpan<float>& xy)
{
    RangeFrame range;
    range.width = 2;
    range.height = 2;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    GraphicsResourceSamples samples(builder, "r", {}, 2, 2);
    samples.add(z, GraphicsChannelRole::CoordinateC, range.z.samples);
    samples.add(xy, GraphicsChannelRole::CoordinateA, range.x.samples);
    samples.add(xy, GraphicsChannelRole::CoordinateB, range.y.samples);
    builder.addRange("r", std::move(range));
}

/** The first height of the only Range. */
float firstHeight(const GraphicsFrame& frame)
{
    const auto bytes = samplesOf(frame, frame.ranges()[0].payload.z.samples);
    return GraphicsFrameAssembler::slice<float>(bytes, 0U, 1U).value()[0];
}

void emptyHandleIsSafeToRead()
{
    GraphicsFrame empty;
    assert(!empty.isValid());
    assert(!empty.hasImage());
    assert(!empty.hasRangeFrame());
    assert(!empty.hasPointCloud());
    assert(!empty.hasSurfaceMesh());
    assert(empty.firstImage() == nullptr);
    assert(empty.firstRange() == nullptr);
    assert(empty.firstPointCloud() == nullptr);
    assert(empty.firstSurface() == nullptr);
    assert(empty.images().empty());
    assert(empty.ranges().empty());
    assert(empty.pointClouds().empty());
    assert(empty.surfaces().empty());
    assert(empty.metadata().sourceName.empty());
    assert(empty.validationFailureReason() == "frame has no resources");
}

void frameCopySharesAllocations()
{
    GraphicsFrameAssembler builder;
    builder.addImage("img", makeMonoImage(builder, 4, 4, 42U), "Img", "grp");
    addRange(builder, 2, 2, 3.5F);
    auto published = std::move(builder).publish();
    assert(published);
    const GraphicsFrame frame = std::move(published).value();
    const GraphicsFrame copy = frame;

    assert(copy.isValid());
    assert(copy.firstImage() == frame.firstImage());
    assert(copy.images()[0].payload.pixels.allocation() == frame.images()[0].payload.pixels.allocation());
    const auto& z = frame.ranges()[0].payload.z.samples;
    assert(samplesOf(copy, z).allocation() && samplesOf(copy, z).allocation() == samplesOf(frame, z).allocation());

    const auto report = GraphicsFrameAccounting::measure({&frame, &copy});
    assert(report.valid);
    assert(report.allocations == 2U);
    assert(report.backingBytes == 16U + 4U * sizeof(float));
    assert(report.logicalBytes == 2U * (16U + 4U * sizeof(float)));
}

void reviseSharesUnchangedSpans()
{
    GraphicsFrame original;
    {
        GraphicsFrameAssembler builder;
        builder.addImage("img", makeMonoImage(builder, 3, 2, 9U), "Image");
        addRange(builder, 2, 2, 1.0F);
        original = std::move(builder).publish().value();
    }

    GraphicsFrameAssembler reviser;
    reviser.revise(original);
    reviser.content().ranges.clear();
    reviser.content().sourceComponents.clear();
    addRange(reviser, 2, 2, 2.0F);
    const GraphicsFrame revised = std::move(reviser).publish().value();

    assert(revised.images()[0].payload.pixels.allocation() == original.images()[0].payload.pixels.allocation());
    assert(revised.images()[0].payload.data() == original.images()[0].payload.data());
    const auto& z = revised.ranges()[0].payload.z.samples;
    assert(samplesOf(revised, z).allocation() != samplesOf(original, z).allocation());
    assert(firstHeight(original) == 1.0F && firstHeight(revised) == 2.0F);

    const auto report = GraphicsFrameAccounting::measure({&original, &revised});
    assert(report.valid);
    assert(report.allocations == 3U);
    assert(report.backingBytes == 6U + 2U * 4U * sizeof(float));

    GraphicsFrameAssembler remover;
    remover.revise(revised);
    remover.content().ranges.clear();
    remover.content().sourceComponents.clear();
    const GraphicsFrame imageOnly = std::move(remover).publish().value();
    assert(imageOnly.hasImage() && !imageOnly.hasRangeFrame());
    assert(imageOnly.images()[0].payload.pixels.allocation() == original.images()[0].payload.pixels.allocation());
}

void publishRefusesOpenRegionAndInvalidContent()
{
    {
        GraphicsFrameAssembler builder;
        builder.addImage("img", makeMonoImage(builder, 2, 2, 1U));
        auto open = builder.reserve<float>(4).value();
        auto result = std::move(builder).publish();
        assert(!result);
        assert(result.error() == GraphicsFrameError::UnsealedWrite);
    }

    {
        GraphicsFrameAssembler builder;
        auto result = std::move(builder).publish();
        assert(!result);
        assert(result.error() == GraphicsFrameError::InvalidInput);
    }

    {
        GraphicsFrameAssembler builder;
        auto region = builder.reserve<std::uint8_t>(4).value();
        std::fill(region.begin(), region.end(), 7U);
        GraphicsImage image;
        image.pixels = builder.seal(std::move(region));
        image.width = 2;
        image.height = 2;
        image.stride = 2;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        assert(image.pixels.allocation()->state() == GraphicsAllocationState::Writable);
        builder.addImage("img", image);
        auto published = std::move(builder).publish();
        assert(published);
        assert(published.value().images()[0].payload.pixels.allocation()->state() == GraphicsAllocationState::Published);
    }
}

void abortedBuilderFreesEverything()
{
    auto allocator = std::make_shared<TrackingAllocator>();
    GraphicsFrameContext context(allocator);
    auto owner = std::make_shared<CountingOwner>();
    owner->samples.assign(8, 3U);
    std::weak_ptr<CountingOwner> watch = owner;

    {
        GraphicsFrameAssembler builder(context);
        auto region = builder.reserve<float>(16).value();
        auto span = builder.seal(std::move(region));
        auto borrowed = builder.borrow(owner, owner->samples.data(), owner->samples.size(),
                                       GraphicsBorrow::Immutable).value();
        auto openRegion = builder.reserve<std::uint8_t>(32).value();
        owner.reset();
        assert(allocator->live.load() == 2U);
        assert(!watch.expired());
        RangeFrame range;
        range.width = 4;
        range.height = 4;
        GraphicsResourceSamples(builder, "r", {}, 4, 4).add(span, GraphicsChannelRole::CoordinateC, range.z.samples);
        builder.addRange("r", range);
    }

    assert(allocator->live.load() == 0U);
    assert(watch.expired());
}

void accountingCountsSharedAllocationOnce()
{
    GraphicsFrameAssembler builder;
    auto block = builder.reserve<std::uint8_t>(64, 16).value();
    auto sealed = builder.seal(std::move(block));
    auto firstHalf = GraphicsFrameAssembler::slice<float>(sealed, 0U, 4U).value();
    auto secondHalf = GraphicsFrameAssembler::slice<float>(sealed, 32U, 4U).value();
    addExplicitRange(builder, firstHalf, secondHalf);
    const GraphicsFrame frame = std::move(builder).publish().value();

    const auto report = GraphicsFrameAccounting::measure({nullptr, &frame});
    assert(report.valid);
    assert(report.allocations == 1U);
    assert(report.backingBytes == 64U);
    assert(report.logicalBytes == 3U * 4U * sizeof(float));

    GraphicsFrame empty;
    const auto emptyReport = GraphicsFrameAccounting::measure(empty);
    assert(emptyReport.valid && emptyReport.allocations == 0U && emptyReport.backingBytes == 0U && emptyReport.logicalBytes == 0U);

    // Exercise more than 32 unique allocations to cover the overflow dedup set.
    GraphicsFrameAssembler manyBuilder;
    PointCloudData cloud;
    cloud.xyz = manyBuilder.adopt(std::vector<float>{0.0F, 1.0F, 2.0F}).value();
    for (int i = 0; i < 40; ++i)
    {
        auto values = manyBuilder.adopt(std::vector<float>{static_cast<float>(i)}).value();
        cloud.scalarFields.push_back({"f" + std::to_string(i), values, {}});
    }
    manyBuilder.addPointCloud("pc", cloud);
    const GraphicsFrame many = std::move(manyBuilder).publish().value();
    const auto manyReport = GraphicsFrameAccounting::measure({&many, &many});
    assert(manyReport.valid);
    assert(manyReport.allocations == 41U);
}

void publishedFrameOutlivesBuilder()
{
    GraphicsFrame kept;
    {
        GraphicsFrameAssembler builder;
        GraphicsFrameMetadata meta;
        meta.sourceName = "sensor";
        meta.frameIndex = 99U;
        builder.metadata() = meta;
        builder.addImage("img", makeMonoImage(builder, 2, 2, 55U));
        kept = std::move(builder).publish().value();
    }
    assert(kept.isValid());
    assert(kept.metadata().sourceName == "sensor");
    assert(kept.metadata().frameIndex == 99U);
    assert(kept.images()[0].payload.pixels[3] == 55U);
}

void publishMarksCrossBuilderSealedSpanPublished()
{
    auto allocator = std::make_shared<TrackingAllocator>();
    GraphicsFrameContext context(allocator);
    GraphicsFrame published;
    {
        GraphicsFrameAssembler publisher;
        {
            GraphicsFrameAssembler writerA(context);
            auto imgRegion = writerA.reserve<std::uint8_t>(4).value();
            std::fill(imgRegion.begin(), imgRegion.end(), 11U);
            GraphicsImage image;
            image.pixels = writerA.seal(std::move(imgRegion));
            image.width = 2;
            image.height = 2;
            image.stride = 2;
            image.bitsPerPixel = 8;
            image.pixelFormat = GraphicsImagePixelFormat::Mono8;

            auto pcRegion = writerA.reserve<float>(3).value();
            pcRegion[0] = 1.0F;
            pcRegion[1] = 2.0F;
            pcRegion[2] = 3.0F;
            PointCloudData cloud;
            cloud.xyz = writerA.seal(std::move(pcRegion));

            assert(image.pixels.allocation()->state() == GraphicsAllocationState::Writable);
            assert(cloud.xyz.allocation()->state() == GraphicsAllocationState::Writable);
            publisher.addImage("img", std::move(image))
                     .addPointCloud("pc", std::move(cloud));
        }
        assert(allocator->live.load() == 2U);
        published = std::move(publisher).publish().value();
    }
    assert(allocator->live.load() == 2U);
    assert(published.images()[0].payload.pixels.allocation()->state() == GraphicsAllocationState::Published);
    assert(published.pointClouds()[0].payload.xyz.allocation()->state() == GraphicsAllocationState::Published);
    published = {};
    assert(allocator->live.load() == 0U);
    assert(allocator->lastDestroyedState.load() == GraphicsAllocationState::Published);
}

void publishMarksSharedAllocationOnceAndStaysConsistent()
{
    auto allocator = std::make_shared<TrackingAllocator>();
    GraphicsFrameContext context(allocator);
    GraphicsFrameAssembler builder(context);
    auto block = builder.reserve<std::uint8_t>(32, 16).value();
    auto sealed = builder.seal(std::move(block));
    auto first = GraphicsFrameAssembler::slice<float>(sealed, 0U, 4U).value();
    auto second = GraphicsFrameAssembler::slice<float>(sealed, 16U, 4U).value();
    addExplicitRange(builder, first, second);
    const GraphicsFrame frame = std::move(builder).publish().value();
    assert(frame.isValid());
    assert(allocator->live.load() == 1U);
    const auto& range = frame.ranges()[0].payload;
    assert(samplesOf(frame, range.z.samples).allocation()->state() == GraphicsAllocationState::Published);
    assert(samplesOf(frame, range.x.samples).allocation() == samplesOf(frame, range.z.samples).allocation());
    const auto report = GraphicsFrameAccounting::measure(frame);
    assert(report.valid && report.allocations == 1U && report.backingBytes == 32U);
}

class SliceAllocator final : public GraphicsFrameAllocator
{
public:
    SliceAllocator() : backing(GraphicsFrameContext::local().allocate(128, 64).value().backing) {}
    GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t bytes, std::size_t alignment) noexcept override
    {
        const auto offset = (cursor + alignment - 1U) & ~(alignment - 1U);
        if (offset > 128U || bytes > 128U - offset) return GraphicsFrameError::Capacity;
        cursor = offset + bytes;
        return GraphicsAllocationSlice{backing, offset, bytes};
    }
    GraphicsAllocationRef backing;
    std::size_t cursor = 1U;
};

void sharedBackingSlices()
{
    auto allocator = std::make_shared<SliceAllocator>();
    GraphicsFrameContext context(allocator);
    GraphicsFrameAssembler builder(context);
    auto a = builder.reserve<std::uint8_t>(3).value();
    auto b = builder.reserve<float>(2, 16).value();
    auto first = builder.seal(std::move(a));
    auto second = builder.seal(std::move(b));
    assert(first.byteOffset() == 1U && second.byteOffset() == 16U);
    assert(first.allocation() == second.allocation());
    assert(second.subspan(1, 1).byteOffset() == 20U);
    assert(builder.reserve<float>((std::numeric_limits<std::size_t>::max)()).error() == GraphicsFrameError::InvalidInput);
}

void abandonedReservedAllocationStaysWritableAndFrees()
{
    auto allocator = std::make_shared<TrackingAllocator>();
    GraphicsFrameContext context(allocator);
    {
        GraphicsFrameAssembler builder(context);
        auto region = builder.reserve<float>(8).value();
        auto span = builder.seal(std::move(region));
        assert(allocator->live.load() == 1U);
        assert(span.allocation()->state() == GraphicsAllocationState::Writable);
    }
    assert(allocator->live.load() == 0U);
    assert(allocator->lastDestroyedState.load() == GraphicsAllocationState::Writable);
}

void externalBackingTokenContractAndLocalBorrow()
{
    struct AlignedBlock
    {
        alignas(64) std::byte bytes[256]{};
    };
    auto block = std::make_shared<AlignedBlock>();
    std::weak_ptr<AlignedBlock> watch = block;
    auto* floats = reinterpret_cast<float*>(block->bytes);
    floats[0] = 1.5F;
    floats[16] = 7.25F;

    // Factory validation: owner, base, nonzero capacity, power-of-two alignment, base alignment.
    assert(makeGraphicsExternalBacking(nullptr, block->bytes, 256U, 64U).error() == GraphicsFrameError::InvalidInput);
    assert(makeGraphicsExternalBacking(block, nullptr, 256U, 64U).error() == GraphicsFrameError::InvalidInput);
    assert(makeGraphicsExternalBacking(block, block->bytes, 0U, 64U).error() == GraphicsFrameError::InvalidInput);
    assert(makeGraphicsExternalBacking(block, block->bytes, 256U, 0U).error() == GraphicsFrameError::InvalidInput);
    assert(makeGraphicsExternalBacking(block, block->bytes, 256U, 3U).error() == GraphicsFrameError::InvalidInput);
    assert(makeGraphicsExternalBacking(block, block->bytes + 1, 255U, 4U).error()
           == GraphicsFrameError::InvalidInput);
    assert(makeGraphicsExternalBacking(block, block->bytes, (std::numeric_limits<std::size_t>::max)(), 64U).error()
           == GraphicsFrameError::InvalidInput);

    auto backingRes = makeGraphicsExternalBacking(block, block->bytes, 256U, 64U);
    assert(backingRes && static_cast<bool>(backingRes.value()));
    GraphicsExternalBacking backing = std::move(backingRes).value();
    GraphicsExternalBacking backingCopy = backing;
    assert(backingCopy == backing);

    // Local context works without GraphicsEngine, and two spans share one Published allocation.
    GraphicsFrame published;
    {
        GraphicsFrameAssembler localBuilder;
        auto first = localBuilder.borrow<float>(backing, 0U, 4U);
        auto second = localBuilder.borrow<float>(backingCopy, 64U, 4U);
        assert(first && second);
        assert(first.value().allocation() == second.value().allocation());
        assert(first.value().allocation()->origin() == GraphicsAllocationOrigin::Borrowed);
        assert(first.value().allocation()->state() == GraphicsAllocationState::Published);
        assert(first.value().allocation()->capacity() == 256U);
        assert(first.value()[0] == 1.5F && second.value()[0] == 7.25F);

        // Offset, extent, and alignment overflow are refused.
        assert(localBuilder.borrow<float>(GraphicsExternalBacking{}, 0U, 1U).error()
               == GraphicsFrameError::InvalidInput);
        assert(localBuilder.borrow<float>(backing, 257U, 0U).error() == GraphicsFrameError::InvalidInput);
        assert(localBuilder.borrow<float>(backing, 256U, 1U).error() == GraphicsFrameError::InvalidInput);
        assert(localBuilder.borrow<float>(backing, 248U, 3U).error() == GraphicsFrameError::InvalidInput);
        assert(localBuilder.borrow<float>(backing, 0U, (std::numeric_limits<std::size_t>::max)()).error()
               == GraphicsFrameError::InvalidInput);
        assert(localBuilder.borrow<float>(backing, 2U, 4U).error() == GraphicsFrameError::InvalidInput);
        assert(localBuilder.borrow<float>(backing, 0U, 0U).value().empty());

        RangeFrame rng;
        rng.width = 2;
        rng.height = 2;
        GraphicsResourceSamples added(localBuilder, "rng", {}, 2, 2);
        added.add(first.value(), GraphicsChannelRole::CoordinateC, rng.z.samples);
        added.add(second.value(), GraphicsChannelRole::Intensity, rng.intensity.samples);
        localBuilder.addRange("rng", rng);
        auto publishRes = std::move(localBuilder).publish();
        assert(publishRes);
        published = std::move(publishRes).value();
        assert(localBuilder.borrow<float>(backing, 0U, 1U).error() == GraphicsFrameError::InvalidInput);
    }

    const auto report = GraphicsFrameAccounting::measure(published);
    assert(report.valid && report.allocations == 1U && report.backingBytes == 256U);

    block.reset();
    backing = {};
    backingCopy = {};
    assert(!watch.expired());
    published = {};
    assert(watch.expired());
}

// Names longer than every supported small-string buffer, so a fresh std::string would allocate.
constexpr const char* kLongSourceName = "contract.zero-alloc.local-source-name";
constexpr const char* kLongImageId = "contract.zero-alloc.intensity-image";
constexpr const char* kLongRangeId = "contract.zero-alloc.height-range";
constexpr const char* kLongFieldId = "contract.zero-alloc.intensity-field";
constexpr const char* kLongGroupId = "contract.zero-alloc.sensor-group";

struct AlignedSamples
{
    alignas(64) std::byte bytes[512]{};
};

/** One producer run: names, metadata and range descriptors kept across frames, samples borrowed from one backing. */
struct SteadyProducer
{
    std::shared_ptr<AlignedSamples> samples = std::make_shared<AlignedSamples>();
    GraphicsExternalBacking backing;
    GraphicsFrameMetadata metadata;
    RangeFrame rangeTemplate;

    SteadyProducer()
    {
        backing = makeGraphicsExternalBacking(samples, samples->bytes, sizeof(AlignedSamples), 64U).value();
        metadata.sourceName = kLongSourceName;
        metadata.cohortId = "contract.zero-alloc.cohort-identifier";
        metadata.frameId = "contract.zero-alloc.frame-identifier";
        rangeTemplate.width = 4;
        rangeTemplate.height = 4;
        rangeTemplate.intensityField.id = kLongFieldId;
        rangeTemplate.intensityField.displayName = "Contract intensity display name";
        rangeTemplate.sensorType = "contract.zero-alloc.sensor-type";
    }

    /** Builds, publishes and returns one frame; the caller drops it to release. */
    GraphicsFrame publish(GraphicsFrameContext& context, const std::uint64_t index)
    {
        GraphicsFrameAssembler builder(context);
        GraphicsImage image;
        image.pixels = builder.borrow<std::uint8_t>(backing, 0U, 64U).value();
        image.width = 8;
        image.height = 8;
        image.stride = 8;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage(kLongImageId, std::move(image), "Contract image display name", kLongGroupId);

        const auto heights = builder.borrow<float>(backing, 256U, 16U).value();
        GraphicsResourceSamples(builder, kLongRangeId, kLongGroupId, 4, 4)
            .add(heights, GraphicsChannelRole::CoordinateC, rangeTemplate.z.samples);
        builder.addRange(kLongRangeId, rangeTemplate, "Contract range display name", kLongGroupId);

        metadata.frameIndex = index;
        builder.metadata() = metadata;
        return std::move(builder).publish().value();
    }
};

void steadyLocalBuildPublishReleaseAllocatesNothing()
{
    GraphicsLocalFrameContextSource source;
    SteadyProducer producer;
    constexpr int kWarmup = 4;
    constexpr int kMeasured = 64;
    const auto runOnce = [&](const std::uint64_t index) {
        GraphicsFrameContext context = GraphicsFrameContextAccess::beginFrame(source, 4096U).value();
        GraphicsFrame frame = producer.publish(context, index);
        assert(frame.isValid() && frame.images().size() == 1U && frame.ranges().size() == 1U);
        assert(frame.metadata().frameIndex == index && frame.metadata().sourceName == kLongSourceName);
        assert(frame.ranges()[0].payload.intensityField.id == kLongFieldId);
        assert(frame.images()[0].descriptor.groupId == kLongGroupId);
    };
    for (int index = 0; index < kWarmup; ++index) runOnce(static_cast<std::uint64_t>(index));
    {
        ScopedNewCounter counter;
        for (int index = 0; index < kMeasured; ++index) runOnce(static_cast<std::uint64_t>(kWarmup + index));
        assert(counter.count() == 0U);
    }
    const auto stats = source.contentPoolStats();
    assert(stats.fallbacks == 0U && stats.inUse == 0U && stats.createdSlots == 1U);
    assert(stats.acquisitions == static_cast<std::uint64_t>(kWarmup + kMeasured));

    // The default Local context carries its own pool, so a default builder is just as steady.
    for (int index = 0; index < kWarmup; ++index) (void)producer.publish(GraphicsFrameContext::local(), 0U);
    ScopedNewCounter counter;
    for (int index = 0; index < kMeasured; ++index) (void)producer.publish(GraphicsFrameContext::local(), 0U);
    assert(counter.count() == 0U);
}

/** Twelve distinct backings borrowed into one frame: more reserves than the builder's inline records hold. */
void manyReservesSteadyFrameAllocatesNothing()
{
    constexpr std::size_t kReserves = 12U;
    static_assert(kReserves > 4U, "the case must overflow the inline reserve records");
    std::vector<std::shared_ptr<AlignedSamples>> owners;
    std::vector<GraphicsExternalBacking> backings;
    std::vector<std::string> ids;
    for (std::size_t index = 0; index < kReserves; ++index)
    {
        owners.push_back(std::make_shared<AlignedSamples>());
        backings.push_back(
            makeGraphicsExternalBacking(owners.back(), owners.back()->bytes, sizeof(AlignedSamples), 64U).value());
        ids.push_back("contract.zero-alloc.many-reserves-image-" + std::to_string(index));
    }
    GraphicsLocalFrameContextSource source;
    const auto runOnce = [&] {
        GraphicsFrameContext context = GraphicsFrameContextAccess::beginFrame(source, 4096U).value();
        GraphicsFrameAssembler builder(context);
        for (std::size_t index = 0; index < kReserves; ++index)
        {
            GraphicsImage image;
            image.pixels = builder.borrow<std::uint8_t>(backings[index], 0U, 64U).value();
            image.width = 8;
            image.height = 8;
            image.stride = 8;
            image.pixelFormat = GraphicsImagePixelFormat::Mono8;
            builder.addImage(ids[index], std::move(image));
        }
        GraphicsFrame frame = std::move(builder).publish().value();
        assert(frame.isValid() && frame.images().size() == kReserves);
    };
    for (int index = 0; index < 4; ++index) runOnce();
    {
        ScopedNewCounter counter;
        for (int index = 0; index < 64; ++index) runOnce();
        assert(counter.count() == 0U);
    }
    // An aborted frame with many reserves releases every backing and leaves the slot reusable.
    {
        GraphicsFrameContext context = GraphicsFrameContextAccess::beginFrame(source, 4096U).value();
        GraphicsFrameAssembler builder(context);
        for (std::size_t index = 0; index < kReserves; ++index)
            assert(builder.borrow<std::uint8_t>(backings[index], 0U, 64U));
    }
    for (const auto& owner : owners) assert(owner.use_count() == 2L);
    ScopedNewCounter counter;
    runOnce();
    assert(counter.count() == 0U);
    const auto stats = source.contentPoolStats();
    assert(stats.fallbacks == 0U && stats.inUse == 0U && stats.createdSlots == 1U);
}

void contentReleasedOnAnotherThreadReturnsToPool()
{
    GraphicsLocalFrameContextSource source(1U);
    SteadyProducer producer;
    GraphicsFrameContext context = GraphicsFrameContextAccess::beginFrame(source, 4096U).value();
    GraphicsFrame frame = producer.publish(context, 1U);
    const GraphicsFrameMetadata* const slotContent = &frame.metadata();
    assert(source.contentPoolStats().inUse == 1U);

    std::thread releaser([moved = std::move(frame)]() mutable { moved = {}; });
    releaser.join();
    const auto released = source.contentPoolStats();
    assert(released.inUse == 0U && released.createdSlots == 1U && released.fallbacks == 0U);

    // The single slot serves the next frame again instead of a heap fallback.
    GraphicsFrame next = producer.publish(context, 2U);
    assert(&next.metadata() == slotContent);
    assert(source.contentPoolStats().fallbacks == 0U);
}

void poolExhaustionTakesCountedFallback()
{
    GraphicsLocalFrameContextSource source(2U);
    SteadyProducer producer;
    GraphicsFrameContext context = GraphicsFrameContextAccess::beginFrame(source, 4096U).value();
    const std::uint64_t unpooledBefore = GraphicsFrameContentPool::unpooledAllocations();

    GraphicsFrame first = producer.publish(context, 1U);
    GraphicsFrame second = producer.publish(context, 2U);
    assert(source.contentPoolStats().inUse == 2U && source.contentPoolStats().fallbacks == 0U);

    // Both slots are held, so the third frame comes from the counted heap fallback and still publishes.
    GraphicsFrame third = producer.publish(context, 3U);
    assert(third.isValid() && third.metadata().frameIndex == 3U);
    assert(third.ranges()[0].payload.intensityField.id == kLongFieldId);
    auto stats = source.contentPoolStats();
    assert(stats.fallbacks == 1U && stats.inUse == 2U && stats.createdSlots == 2U);
    assert(GraphicsFrameContentPool::unpooledAllocations() == unpooledBefore + 1U);

    // A fallback content is released normally and never enters the pool.
    third = {};
    first = {};
    second = {};
    stats = source.contentPoolStats();
    assert(stats.inUse == 0U && stats.createdSlots == 2U);
    GraphicsFrame fourth = producer.publish(context, 4U);
    assert(source.contentPoolStats().fallbacks == 1U);

    // A context without a pool always takes the counted fallback.
    GraphicsFrameContext unpooled = GraphicsFrameContext::local().withContentPool(nullptr);
    GraphicsFrame fifth = producer.publish(unpooled, 5U);
    assert(fifth.isValid());
    assert(GraphicsFrameContentPool::unpooledAllocations() == unpooledBefore + 2U);
}

void recycledContentCarriesNoStaleState()
{
    GraphicsLocalFrameContextSource source(1U);
    GraphicsFrameContext context = GraphicsFrameContextAccess::beginFrame(source, 4096U).value();
    auto samples = std::make_shared<AlignedSamples>();
    const std::weak_ptr<AlignedSamples> samplesAlive = samples;
    auto backing = makeGraphicsExternalBacking(samples, samples->bytes, sizeof(AlignedSamples), 64U).value();
    samples.reset();

    const GraphicsFrameMetadata* slotContent = nullptr;
    {
        GraphicsFrameAssembler builder(context);
        GraphicsImage image;
        image.pixels = builder.borrow<std::uint8_t>(backing, 0U, 64U).value();
        image.width = 8;
        image.height = 8;
        image.stride = 8;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("stale.image", std::move(image), "Stale image", "stale.group");
        RangeFrame range;
        range.width = 4;
        range.height = 4;
        GraphicsResourceSamples(builder, "stale.range", "stale.group", 4, 4)
            .add(builder.borrow<float>(backing, 256U, 16U).value(), GraphicsChannelRole::CoordinateC, range.z.samples);
        range.intensityField.id = kLongFieldId;
        range.sensorType = "stale.sensor";
        builder.addRange("stale.range", std::move(range), "Stale range", "stale.group");
        auto& registered = builder.content().images.front().descriptor;
        registered.registration = GraphicsImageRegistration::RegisteredToRange;
        registered.registeredResourceId = "stale.range";
        PointCloudData cloud;
        cloud.xyz = builder.borrow<float>(backing, 128U, 3U).value();
        cloud.scalarFields.push_back({"stale.scalar", builder.borrow<float>(backing, 140U, 1U).value(), {}});
        builder.addPointCloud("stale.cloud", std::move(cloud), "Stale cloud", "stale.group",
                              InitialView3D{{0.0, 0.0, -1.0}, {0.0, 1.0, 0.0}, 2.0, true});
        builder.content().pointClouds.front().descriptor.sourceGridResourceId = "stale.range";
        GraphicsFrameMetadata metadata;
        metadata.sourceName = kLongSourceName;
        metadata.cohortId = "stale.cohort";
        metadata.frameId = "stale.frame";
        metadata.frameIndex = 41U;
        builder.metadata() = metadata;
        builder.content().fileOrigin = {true, GraphicsFrameComponent::Range};
        GraphicsFrame stale = std::move(builder).publish().value();
        assert(stale.isValid() && stale.pointClouds().size() == 1U);
        slotContent = &stale.metadata();
    }
    // The recycled slot still holds its constructed elements, but no span of the released frame.
    backing = {};
    assert(samplesAlive.expired());

    auto freshSamples = std::make_shared<AlignedSamples>();
    auto freshBacking = makeGraphicsExternalBacking(freshSamples, freshSamples->bytes, sizeof(AlignedSamples), 64U).value();
    GraphicsFrameAssembler builder(context);
    assert(builder.content().images.empty() && builder.content().images.recycledCapacity() == 1U);
    assert(builder.content().pointClouds.empty() && builder.content().pointClouds.recycledCapacity() == 1U);
    GraphicsImage image;
    image.pixels = builder.borrow<std::uint8_t>(freshBacking, 0U, 16U).value();
    image.width = 4;
    image.height = 4;
    image.stride = 4;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    builder.addImage("fresh.image", std::move(image));
    const GraphicsFrame fresh = std::move(builder).publish().value();
    assert(&fresh.metadata() == slotContent);

    const auto& metadata = fresh.metadata();
    assert(metadata.sourceName.empty() && metadata.cohortId.empty() && metadata.frameId.empty());
    assert(!metadata.frameIndex && !GraphicsFrameAccess::fileOrigin(fresh).loaded);
    assert(GraphicsFrameAccess::fileOrigin(fresh).component == GraphicsFrameComponent::None);
    assert(fresh.ranges().empty() && fresh.pointClouds().empty() && fresh.surfaces().empty());
    assert(fresh.sourceComponents().empty());
    assert(fresh.images().size() == 1U);
    const auto& descriptor = fresh.images()[0].descriptor;
    assert(descriptor.id == "fresh.image" && descriptor.displayName.empty() && descriptor.groupId.empty());
    assert(descriptor.registration == GraphicsImageRegistration::Unspecified);
    assert(descriptor.registeredResourceId.empty() && descriptor.sourceGridResourceId.empty());
    assert(!fresh.images()[0].initialView.has_value());
    assert(fresh.images()[0].payload.data() == reinterpret_cast<const std::uint8_t*>(freshSamples->bytes));
}

void resourceListRecyclesByCount()
{
    GraphicsResourceList<RangeFrame> ranges;
    RangeFrame range;
    range.width = 1;
    range.intensityField.id = kLongFieldId;
    ranges.push_back({{kLongRangeId, {}, {}, {}, GraphicsImageRegistration::Unspecified, {}}, range, {}});
    ranges.push_back({{"second", {}, {}, {}, GraphicsImageRegistration::Unspecified, {}}, range, {}});
    const auto* const firstElement = ranges.data();
    ranges.clear();
    assert(ranges.empty() && ranges.recycledCapacity() == 2U && ranges.data() == firstElement);
    assert(firstElement->descriptor.id.empty() && firstElement->payload.intensityField.id == "intensity");

    // After one warm round, steady reuse assigns into the kept elements and never allocates.
    const auto round = [&] {
        ranges.clear();
        ranges.push_back({{}, {}, {}});
        auto& recycled = ranges.appendRecycled();
        recycled.descriptor.id = kLongRangeId;
        recycled.payload.intensityField.id = kLongFieldId;
        assert(ranges.size() == 2U && ranges.view().size() == 2U && ranges.data() == firstElement);
    };
    round();
    ScopedNewCounter counter;
    for (int index = 0; index < 8; ++index) round();
    assert(counter.count() == 0U);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--normal-recycle")
    {
        spanCopiesShareTheAllocation();
        publishedFrameOutlivesBuilder();
        resourceListRecyclesByCount();
        steadyLocalBuildPublishReleaseAllocatesNothing();
        manyReservesSteadyFrameAllocatesNothing();
        recycledContentCarriesNoStaleState();
        return 0;
    }
    reserveAndSeal();
    abandonedRegionClosesAndFrees();
    sealRejectsForeignRegion();
    copySharesNothingWithSource();
    adoptMovesWithoutCopy();
    borrowReferencesImmutableAndCopiesMutable();
    spanCopiesShareTheAllocation();
    spansOutliveTheirBuilder();
    invalidRequestsAreTyped();
    emptyHandleIsSafeToRead();
    frameCopySharesAllocations();
    reviseSharesUnchangedSpans();
    publishRefusesOpenRegionAndInvalidContent();
    abortedBuilderFreesEverything();
    accountingCountsSharedAllocationOnce();
    publishedFrameOutlivesBuilder();
    publishMarksCrossBuilderSealedSpanPublished();
    publishMarksSharedAllocationOnceAndStaysConsistent();
    abandonedReservedAllocationStaysWritableAndFrees();
    sharedBackingSlices();
    externalBackingTokenContractAndLocalBorrow();
    resourceListRecyclesByCount();
    steadyLocalBuildPublishReleaseAllocatesNothing();
    manyReservesSteadyFrameAllocatesNothing();
    contentReleasedOnAnotherThreadReturnsToPool();
    poolExhaustionTakesCountedFallback();
    recycledContentCarriesNoStaleState();
    return 0;
}
