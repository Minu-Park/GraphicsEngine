// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "engine/GraphicsFrameAccounting.h"
#include "engine/GraphicsFrameBuilder.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <memory>
#include <numeric>
#include <type_traits>
#include <vector>

// Published samples are read-only: no mutable accessor and no vector bridge.
static_assert(std::is_same_v<decltype(std::declval<GraphicsSpan<float>&>().data()), const float*>);
static_assert(std::is_same_v<decltype(std::declval<GraphicsSpan<float>&>()[0]), const float&>);
static_assert(!std::is_convertible_v<GraphicsSpan<float>, std::vector<float>>);
static_assert(!std::is_constructible_v<GraphicsSpan<float>, const float*, std::size_t>);
// Write authority is unique: regions move but never copy, and the builder never moves.
static_assert(!std::is_copy_constructible_v<GraphicsWriteRegion<float>>);
static_assert(std::is_nothrow_move_constructible_v<GraphicsWriteRegion<float>>);
static_assert(!std::is_move_constructible_v<GraphicsFrameBuilder>);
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
            const std::size_t header = graphics_allocation_detail::roundUp(sizeof(TrackedAllocation), effectiveAlign);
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
    GraphicsFrameBuilder builder;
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
    GraphicsFrameBuilder builder;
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
    GraphicsFrameBuilder first;
    GraphicsFrameBuilder second;
    auto region = first.reserve<int>(4);
    assert(region);
    auto span = second.seal(std::move(region).value());
    assert(span.empty());
    assert(first.openWriteRegions() == 1);
}

void copySharesNothingWithSource()
{
    GraphicsFrameBuilder builder;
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
    GraphicsFrameBuilder builder;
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
    GraphicsFrameBuilder builder;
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
    GraphicsFrameBuilder builder;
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
        GraphicsFrameBuilder builder;
        auto region = builder.reserve<int>(3).value();
        region[0] = 4; region[1] = 5; region[2] = 6;
        kept = builder.seal(std::move(region));
    }
    assert(kept.size() == 3 && kept[2] == 6);
}

void invalidRequestsAreTyped()
{
    GraphicsFrameBuilder builder;
    assert(builder.reserve<float>(1, 2).error() == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<float>((std::numeric_limits<std::size_t>::max)()).error()
           == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<std::uint8_t>(1, 3).error() == GraphicsFrameError::InvalidInput);
}

GraphicsImage makeMonoImage(GraphicsFrameBuilder& builder, const int width, const int height, const std::uint8_t fill)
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

RangeFrame makeRange(GraphicsFrameBuilder& builder, const int width, const int height, const float zValue)
{
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    auto region = builder.reserve<float>(count).value();
    std::fill(region.begin(), region.end(), zValue);
    RangeFrame range;
    range.width = width;
    range.height = height;
    range.zValues = builder.seal(std::move(region));
    return range;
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
    GraphicsFrameBuilder builder;
    builder.addImage("img", makeMonoImage(builder, 4, 4, 42U), "Img", "grp")
           .addRange("rng", makeRange(builder, 2, 2, 3.5F), "Rng", "grp");
    auto published = std::move(builder).publish();
    assert(published);
    const GraphicsFrame frame = std::move(published).value();
    const GraphicsFrame copy = frame;

    assert(copy.isValid());
    assert(copy.firstImage() == frame.firstImage());
    assert(copy.images()[0].payload.pixels.allocation() == frame.images()[0].payload.pixels.allocation());
    assert(copy.ranges()[0].payload.zValues.allocation() == frame.ranges()[0].payload.zValues.allocation());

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
        GraphicsFrameBuilder builder;
        builder.addImage("img", makeMonoImage(builder, 3, 2, 9U), "Image")
               .addRange("rng", makeRange(builder, 2, 2, 1.0F), "Range");
        original = std::move(builder).publish().value();
    }

    GraphicsFrameBuilder reviser;
    reviser.revise(original);
    reviser.content().ranges.front().payload = makeRange(reviser, 2, 2, 2.0F);
    const GraphicsFrame revised = std::move(reviser).publish().value();

    assert(revised.images()[0].payload.pixels.allocation() == original.images()[0].payload.pixels.allocation());
    assert(revised.images()[0].payload.data() == original.images()[0].payload.data());
    assert(revised.ranges()[0].payload.zValues.allocation() != original.ranges()[0].payload.zValues.allocation());
    assert(original.ranges()[0].payload.zValues[0] == 1.0F);
    assert(revised.ranges()[0].payload.zValues[0] == 2.0F);

    const auto report = GraphicsFrameAccounting::measure({&original, &revised});
    assert(report.valid);
    assert(report.allocations == 3U);
    assert(report.backingBytes == 6U + 2U * 4U * sizeof(float));

    GraphicsFrameBuilder remover;
    remover.revise(revised);
    remover.content().ranges.clear();
    const GraphicsFrame imageOnly = std::move(remover).publish().value();
    assert(imageOnly.hasImage() && !imageOnly.hasRangeFrame());
    assert(imageOnly.images()[0].payload.pixels.allocation() == original.images()[0].payload.pixels.allocation());
}

void publishRefusesOpenRegionAndInvalidContent()
{
    {
        GraphicsFrameBuilder builder;
        builder.addImage("img", makeMonoImage(builder, 2, 2, 1U));
        auto open = builder.reserve<float>(4).value();
        auto result = std::move(builder).publish();
        assert(!result);
        assert(result.error() == GraphicsFrameError::UnsealedWrite);
    }

    {
        GraphicsFrameBuilder builder;
        auto result = std::move(builder).publish();
        assert(!result);
        assert(result.error() == GraphicsFrameError::InvalidInput);
    }

    {
        GraphicsFrameBuilder builder;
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
        GraphicsFrameBuilder builder(context);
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
        range.zValues = span;
        builder.addRange("r", range);
    }

    assert(allocator->live.load() == 0U);
    assert(watch.expired());
}

void accountingCountsSharedAllocationOnce()
{
    GraphicsFrameBuilder builder;
    auto block = builder.reserve<std::uint8_t>(64, 16).value();
    auto sealed = builder.seal(std::move(block));
    auto firstHalf = GraphicsFrameBuilder::slice<float>(sealed, 0U, 4U).value();
    auto secondHalf = GraphicsFrameBuilder::slice<float>(sealed, 32U, 4U).value();
    RangeFrame range;
    range.width = 2;
    range.height = 2;
    range.zValues = firstHalf;
    range.xValues = secondHalf;
    range.yValues = secondHalf;
    builder.addRange("r", range);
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
    GraphicsFrameBuilder manyBuilder;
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
        GraphicsFrameBuilder builder;
        GraphicsFrameMetadata meta;
        meta.sourceName = "sensor";
        meta.frameIndex = 99U;
        builder.setMetadata(meta)
               .addImage("img", makeMonoImage(builder, 2, 2, 55U));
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
        GraphicsFrameBuilder publisher;
        {
            GraphicsFrameBuilder writerA(context);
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
    GraphicsFrameBuilder builder(context);
    auto block = builder.reserve<std::uint8_t>(32, 16).value();
    auto sealed = builder.seal(std::move(block));
    auto first = GraphicsFrameBuilder::slice<float>(sealed, 0U, 4U).value();
    auto second = GraphicsFrameBuilder::slice<float>(sealed, 16U, 4U).value();
    RangeFrame range;
    range.width = 2;
    range.height = 2;
    range.zValues = first;
    range.xValues = second;
    range.yValues = second;
    builder.addRange("r", range);
    const GraphicsFrame frame = std::move(builder).publish().value();
    assert(frame.isValid());
    assert(allocator->live.load() == 1U);
    assert(frame.ranges()[0].payload.zValues.allocation()->state() == GraphicsAllocationState::Published);
    assert(frame.ranges()[0].payload.xValues.allocation() == frame.ranges()[0].payload.zValues.allocation());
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
    GraphicsFrameBuilder builder(context);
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
        GraphicsFrameBuilder builder(context);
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
        GraphicsFrameBuilder localBuilder;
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
        rng.zValues = first.value();
        rng.intensity = second.value();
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

} // namespace

int main()
{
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
    return 0;
}
