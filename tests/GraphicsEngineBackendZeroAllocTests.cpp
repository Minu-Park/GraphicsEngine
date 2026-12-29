// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "backend/GraphicsEngine.h"
#include "backend/GraphicsEngineTestHooks.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/GraphicsSharedBroker.h"
#include "GraphicsResourceFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace {

std::atomic<bool> gCountNew{false};
std::atomic<std::size_t> gNewCount{0};
std::atomic<std::size_t> gFreeCount{0};

void noteFree() noexcept
{
    if (gCountNew.load(std::memory_order_relaxed)) gFreeCount.fetch_add(1U, std::memory_order_relaxed);
}

void* allocUnaligned(const std::size_t size) noexcept
{
    if (gCountNew.load(std::memory_order_relaxed))
    {
        gNewCount.fetch_add(1U, std::memory_order_relaxed);
    }
    return std::malloc(size == 0U ? 1U : size);
}

void* allocAligned(const std::size_t size, const std::align_val_t alignment) noexcept
{
    if (gCountNew.load(std::memory_order_relaxed))
    {
        gNewCount.fetch_add(1U, std::memory_order_relaxed);
    }
    const std::size_t alignVal = static_cast<std::size_t>(alignment);
#ifdef _WIN32
    return _aligned_malloc(size == 0U ? 1U : size, alignVal < sizeof(void*) ? sizeof(void*) : alignVal);
#else
    const std::size_t effectiveAlign = alignVal < sizeof(void*) ? sizeof(void*) : alignVal;
    const std::size_t requested = size == 0U ? 1U : size;
    const std::size_t padded = ((requested + effectiveAlign - 1U) / effectiveAlign) * effectiveAlign;
    void* ptr = nullptr;
    if (posix_memalign(&ptr, effectiveAlign, padded) != 0) return nullptr;
    return ptr;
#endif
}

void freeAligned(void* ptr) noexcept
{
#ifdef _WIN32
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

} // namespace

void* operator new(const std::size_t size)
{
    if (void* ptr = allocUnaligned(size)) return ptr;
    throw std::bad_alloc();
}

void* operator new[](const std::size_t size)
{
    return ::operator new(size);
}

void* operator new(const std::size_t size, const std::nothrow_t&) noexcept
{
    return allocUnaligned(size);
}

void* operator new[](const std::size_t size, const std::nothrow_t&) noexcept
{
    return allocUnaligned(size);
}

void* operator new(const std::size_t size, const std::align_val_t alignment)
{
    if (void* ptr = allocAligned(size, alignment)) return ptr;
    throw std::bad_alloc();
}

void* operator new[](const std::size_t size, const std::align_val_t alignment)
{
    return ::operator new(size, alignment);
}

void* operator new(const std::size_t size, const std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    return allocAligned(size, alignment);
}

void* operator new[](const std::size_t size, const std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    return allocAligned(size, alignment);
}

void operator delete(void* ptr) noexcept { noteFree(); std::free(ptr); }
void operator delete[](void* ptr) noexcept { noteFree(); std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { noteFree(); std::free(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { noteFree(); std::free(ptr); }
void operator delete(void* ptr, const std::nothrow_t&) noexcept { noteFree(); std::free(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { noteFree(); std::free(ptr); }
void operator delete(void* ptr, std::align_val_t) noexcept { noteFree(); freeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t) noexcept { noteFree(); freeAligned(ptr); }
void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept { noteFree(); freeAligned(ptr); }
void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept { noteFree(); freeAligned(ptr); }
void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { noteFree(); freeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { noteFree(); freeAligned(ptr); }

namespace {

class ScopedAllocationCounter final
{
public:
    ScopedAllocationCounter() noexcept
    {
        gNewCount.store(0U, std::memory_order_relaxed);
        gFreeCount.store(0U, std::memory_order_relaxed);
        gCountNew.store(true, std::memory_order_release);
    }
    ~ScopedAllocationCounter()
    {
        gCountNew.store(false, std::memory_order_release);
    }
    [[nodiscard]] std::size_t count() const noexcept
    {
        return gNewCount.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::size_t freeCount() const noexcept
    {
        return gFreeCount.load(std::memory_order_acquire);
    }
    void reset() noexcept
    {
        gNewCount.store(0U, std::memory_order_relaxed);
        gFreeCount.store(0U, std::memory_order_relaxed);
    }
};

void runHeapZeroAllocTests()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"steady", 0U, 4096U}).value();

    // Warm the pool with a 1024-byte 64-byte-aligned heap block.
    const GraphicsAllocation* warmedAlloc = nullptr;
    {
        GraphicsFrameAssembler builder(producer.context());
        auto region = builder.reserve<std::uint8_t>(1024U, 64U).value();
        std::fill(region.begin(), region.end(), 1U);
        GraphicsImage img;
        img.pixels = builder.seal(std::move(region));
        img.width = 1024;
        img.height = 1;
        img.stride = 1024;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        warmedAlloc = img.pixels.allocation().get();
        assert(dynamic_cast<const GraphicsSharedAllocation*>(warmedAlloc) == nullptr);
        builder.addImage("img", img);
        auto frame = std::move(builder).publish().value();
        assert(frame.isValid());
    }
    assert(engine.stats().idleBytes == 1024U);
    assert(engine.stats().mappedBytes == 0U);
    assert(engine.stats().mappedIdleBytes == 0U);
    assert(engine.stats().mappedRegions == 0U);

    // 1. Steady-state raw allocate -> release -> regrant cycle performs zero heap allocations.
    {
        ScopedAllocationCounter counter;
        for (int i = 0; i < 8; ++i)
        {
            auto ref = producer.context().allocate(1024U, 64U);
            assert(ref && ref.value().backing.get() == warmedAlloc);
            assert(ref.value().backing->generation() == static_cast<std::uint32_t>(2 + i));
            ref = GraphicsFrameError::None;
        }
        assert(counter.count() == 0U);
    }

    // 2. Steady-state reserve -> seal -> abort -> regrant cycle performs zero heap allocations.
    {
        ScopedAllocationCounter counter;
        for (int i = 0; i < 5; ++i)
        {
            GraphicsFrameAssembler builder(producer.context());
            auto region = builder.reserve<std::uint8_t>(1024U, 64U).value();
            std::fill(region.begin(), region.end(), static_cast<std::uint8_t>(i));
            auto span = builder.seal(std::move(region));
            assert(span.allocation().get() == warmedAlloc);
        }
        assert(counter.count() == 0U);
    }

    // 3. Steady-state reserve -> seal -> publish -> release -> regrant cycle:
    //    Managed backend performs zero allocations in reserve/regrant, markPublished, and release;
    //    publish() hands the builder's content to the frame without allocating. The content itself is
    //    acquired by the first content() call, outside the measured cycle.
    for (int i = 0; i < 5; ++i)
    {
        GraphicsFrameAssembler builder(producer.context());
        builder.content().images.reserve(1U); // Acquire the content and its descriptor storage outside the measured cycle.

        ScopedAllocationCounter counter;
        auto region = builder.reserve<std::uint8_t>(1024U, 64U).value();
        std::fill(region.begin(), region.end(), static_cast<std::uint8_t>(i));
        GraphicsImage img;
        img.pixels = builder.seal(std::move(region));
        img.width = 1024;
        img.height = 1;
        img.stride = 1024;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        assert(img.pixels.allocation().get() == warmedAlloc);
        assert(counter.count() == 0U);

        builder.addImage("img", std::move(img));
        assert(counter.count() == 0U);

        auto frame = std::move(builder).publish().value();
        // publish() hands over the already acquired content; ManagedArena::markPublished allocates 0.
        assert(counter.count() == 0U);

        counter.reset();
        frame = {};
        assert(counter.count() == 0U);

        // Next regrant from idle pool allocates 0.
        GraphicsFrameAssembler nextBuilder(producer.context());
        auto nextRegion = nextBuilder.reserve<std::uint8_t>(1024U, 64U).value();
        assert(nextRegion.isOpen());
        assert(counter.count() == 0U);
    }

    // 4. Warm already-admitted external backing borrow -> publish -> release performs zero
    //    backend allocations; publish() hands over the already acquired content.
    struct AlignedExternal
    {
        alignas(64) std::byte data[256]{};
    };
    auto externalOwner = std::make_shared<AlignedExternal>();
    auto externalBacking = makeGraphicsExternalBacking(
        externalOwner, externalOwner->data, sizeof(AlignedExternal), 64U).value();
    {
        GraphicsFrameAssembler warmup(producer.context());
        auto span = warmup.borrow<std::uint8_t>(externalBacking, 0U, 256U).value();
        GraphicsImage img;
        img.pixels = std::move(span);
        img.width = 256;
        img.height = 1;
        img.stride = 256;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        warmup.addImage("ext", std::move(img));
        auto warmFrame = std::move(warmup).publish().value();
        assert(warmFrame.isValid());
    }
    for (int i = 0; i < 4; ++i)
    {
        GraphicsFrameAssembler builder(producer.context());
        builder.content().images.reserve(1U);
        ScopedAllocationCounter counter;
        auto s1 = builder.borrow<std::uint8_t>(externalBacking, 0U, 128U).value();
        auto s2 = builder.borrow<std::uint8_t>(externalBacking, 128U, 128U).value();
        assert(s1.allocation() == s2.allocation());
        assert(counter.count() == 0U);

        GraphicsImage img;
        img.pixels = std::move(s1);
        img.width = 128;
        img.height = 1;
        img.stride = 128;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("ext", std::move(img));
        assert(counter.count() == 0U);

        auto frame = std::move(builder).publish().value();
        assert(counter.count() == 0U);

        // 5. Warm revise + Managed domain-validated publish over an already-admitted frame
        //    adds zero allocations once the reviser's content is acquired.
        {
            GraphicsFrameAssembler reviser(producer.context());
            reviser.content().images.reserve(1U);
            reviser.revise(frame);
            counter.reset();
            auto revised = std::move(reviser).publish().value();
            assert(counter.count() == 0U);
            counter.reset();
            revised = {};
            assert(counter.count() == 0U);
        }

        counter.reset();
        frame = {};
        assert(counter.count() == 0U);
    }
}

// 6. Steady Managed build -> publish -> release on GraphicsProducer::context(): the producer-owned content pool
//    and the Managed idle pool serve every frame, so image + range frames with names, field ids and metadata longer
//    than any small-string buffer allocate nothing after warmup, and the pool never falls back to the heap.
void runManagedSteadyFrameZeroAllocTests()
{
    GraphicsEngine engine({8192U});
    auto registered = engine.registerProducer({"managed.zero-alloc", 0U, 8192U}).value();

    // The pool moves with the context; a moved-from producer has none.
    auto pool = registered.context().contentPool();
    assert(pool && pool->stats().capacity == GraphicsFrameContext::kLocalContentPoolCapacity);
    GraphicsProducer producer(std::move(registered));
    assert(!registered.context().contentPool());
    assert(producer.context().contentPool() == pool);
    GraphicsProducer assigned;
    assigned = std::move(producer);
    assert(!producer.context().contentPool());
    assert(assigned.context().contentPool() == pool);
    producer = std::move(assigned);
    assert(producer.context().contentPool() == pool);

    static constexpr const char* kImageId = "managed.zero-alloc.intensity-image";
    static constexpr const char* kRangeId = "managed.zero-alloc.height-range";
    static constexpr const char* kGroupId = "managed.zero-alloc.sensor-group";
    GraphicsFrameMetadata metadata;
    metadata.sourceName = "managed.zero-alloc.producer-source-name";
    metadata.frameId = "managed.zero-alloc.frame-identifier";
    MeasurementFieldDescriptor intensityField = RangeFrame{}.intensityField;
    intensityField.id = "managed.zero-alloc.intensity-field";
    intensityField.displayName = "Managed intensity display name";

    std::uint64_t frameIndex = 0;
    const auto buildFrame = [&] {
        GraphicsFrameBuilder builder(producer.context());
        const auto image = builder.addImage(kImageId, 32, 32, GraphicsImagePixelFormat::Mono8,
                                            "Managed image display name", kGroupId);
        const auto range = builder.addRange(kRangeId, 8, 8, "Managed range display name", kGroupId);
        range->intensityField = intensityField;
        const auto z = range.addZ<float>();

        metadata.frameIndex = ++frameIndex;
        builder.metadata() = metadata;
        std::uint8_t* const bytes = image.data();
        float* const heights = z.data();
        assert(bytes != nullptr && heights != nullptr);
        std::fill_n(bytes, 1024U, static_cast<std::uint8_t>(frameIndex));
        std::fill_n(heights, 64U, 1.5F);
        GraphicsFrame frame = builder.publish().value();
        assert(frame.isValid() && frame.metadata().frameIndex == frameIndex);
        assert(frame.ranges()[0].payload.intensityField.id == intensityField.id);
        assert(frame.images()[0].descriptor.groupId == kGroupId);
        return frame;
    };
    const auto runOnce = [&] { (void)buildFrame(); };
    for (int i = 0; i < 4; ++i) runOnce();
    {
        ScopedAllocationCounter counter;
        for (int i = 0; i < 64; ++i) runOnce();
        assert(counter.count() == 0U);
    }
    const auto stats = pool->stats();
    assert(stats.fallbacks == 0U && stats.inUse == 0U && stats.createdSlots == 1U);
    assert(stats.acquisitions == 68U);

    // An outstanding frame keeps the pool alive after its producer is gone; releasing it frees the pool.
    const std::weak_ptr<GraphicsFrameContentPool> weakPool = pool;
    pool.reset();
    GraphicsFrame outstanding = buildFrame();
    producer = GraphicsProducer();
    assert(!producer.context().contentPool());
    {
        const auto alive = weakPool.lock();
        assert(alive && alive->stats().inUse == 1U);
    }
    assert(outstanding.isValid() && outstanding.ranges()[0].payload.intensityField.id == intensityField.id);
    outstanding = {};
    assert(weakPool.expired());
}

void runSharedMappedZeroAllocTests()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"steady-shared", 0U, 4096U}).value();
    GraphicsFrameContext sharedContext =
        graphics_backend_detail::SharedArenaAccess::createSharedContext(producer);

    // Warm the pool with a 1024-byte 64-byte-aligned mapping-backed block.
    const GraphicsAllocation* warmedAlloc = nullptr;
    const GraphicsSharedAllocation* warmedShared = nullptr;
    std::size_t warmedMappedBytes = 0U;
    {
        GraphicsFrameAssembler builder(sharedContext);
        auto region = builder.reserve<std::uint8_t>(1024U, 64U).value();
        std::fill(region.begin(), region.end(), 1U);
        GraphicsImage img;
        img.pixels = builder.seal(std::move(region));
        img.width = 1024;
        img.height = 1;
        img.stride = 1024;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        warmedAlloc = img.pixels.allocation().get();
        warmedShared = dynamic_cast<const GraphicsSharedAllocation*>(warmedAlloc);
        assert(warmedShared != nullptr);
        assert(warmedShared->readOnlyDescriptor().valid());
        warmedMappedBytes = warmedShared->mappedBytes();
        assert(warmedMappedBytes > 1024U);
        assert(warmedShared->loadPublishedGeneration() == 0U);
        builder.addImage("img", img);
        auto frame = std::move(builder).publish().value();
        assert(frame.isValid());
        assert(warmedShared->loadPublishedGeneration() == 1U);
    }
    assert(engine.stats().idleBytes == 1024U);
    assert(engine.stats().mappedBytes == warmedMappedBytes);
    assert(engine.stats().mappedIdleBytes == warmedMappedBytes);
    assert(engine.stats().mappedRegions == 1U);

    // 1. Steady-state allocateShared -> release -> regrant cycle performs zero heap allocations.
    {
        ScopedAllocationCounter counter;
        for (int i = 0; i < 8; ++i)
        {
            auto ref = graphics_backend_detail::SharedArenaAccess::allocateShared(producer, 1024U, 64U);
            assert(ref && ref.value().get() == warmedAlloc);
            assert(ref.value()->generation() == static_cast<std::uint32_t>(2 + i));
            assert(warmedShared->loadPublishedGeneration() == 0U);
            ref = GraphicsFrameError::None;
        }
        assert(counter.count() == 0U);
    }

    // 2. Steady-state reserve -> seal -> abort -> regrant cycle performs zero heap allocations.
    {
        ScopedAllocationCounter counter;
        for (int i = 0; i < 5; ++i)
        {
            GraphicsFrameAssembler builder(sharedContext);
            auto region = builder.reserve<std::uint8_t>(1024U, 64U).value();
            std::fill(region.begin(), region.end(), static_cast<std::uint8_t>(i));
            auto span = builder.seal(std::move(region));
            assert(span.allocation().get() == warmedAlloc);
            assert(warmedShared->loadPublishedGeneration() == 0U);
        }
        assert(counter.count() == 0U);
    }

    // 3. Steady-state reserve -> seal -> publish -> importReadOnlyBytes -> release -> regrant cycle:
    //    publish() hands over the already acquired content without allocating.
    for (int i = 0; i < 5; ++i)
    {
        GraphicsFrameAssembler builder(sharedContext);
        builder.content().images.reserve(1U);

        ScopedAllocationCounter counter;
        auto region = builder.reserve<std::uint8_t>(1024U, 64U).value();
        std::fill(region.begin(), region.end(), static_cast<std::uint8_t>(i));
        GraphicsImage img;
        img.pixels = builder.seal(std::move(region));
        img.width = 1024;
        img.height = 1;
        img.stride = 1024;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        assert(img.pixels.allocation().get() == warmedAlloc);
        assert(warmedShared->loadPublishedGeneration() == 0U);
        assert(counter.count() == 0U);

        builder.addImage("img", std::move(img));
        assert(counter.count() == 0U);

        auto frame = std::move(builder).publish().value();
        assert(counter.count() == 0U);
        assert(warmedShared->loadPublishedGeneration() == frame.images()[0].payload.pixels.allocation()->generation());

        counter.reset();
        auto imported = GraphicsSharedAllocation::importReadOnlyBytes(
            frame.images()[0].payload.pixels.allocation(), 0U, 1024U, 64U);
        assert(imported && imported.value().size() == 1024U);
        imported = GraphicsFrameError::None;
        assert(counter.count() == 0U);

        counter.reset();
        frame = {};
        assert(counter.count() == 0U);

        GraphicsFrameAssembler nextBuilder(sharedContext);
        auto nextRegion = nextBuilder.reserve<std::uint8_t>(1024U, 64U).value();
        assert(nextRegion.isOpen());
        assert(counter.count() == 0U);
    }
    assert(engine.stats().mappedBytes == warmedMappedBytes);
    assert(engine.stats().mappedIdleBytes == warmedMappedBytes);
    assert(engine.stats().mappedRegions == 1U);
}

void runSharedBrokerZeroAllocTests()
{
    auto enginePtr = std::make_unique<GraphicsEngine>(GraphicsEngine::Config{4096U});
    GraphicsEngine& engine = *enginePtr;
    auto p1 = engine.registerProducer({"broker-za-1", 0U, 2048U}).value();
    auto p2 = engine.registerProducer({"broker-za-2", 0U, 2048U}).value();
    GraphicsSharedBroker broker(engine);

    struct FreedRing
    {
        std::mutex mutex;
        std::array<GraphicsFreedBacking, 16> items{};
        std::size_t count = 0;

        static void notify(void* const ctx, const GraphicsFreedBacking freed) noexcept
        {
            auto* self = static_cast<FreedRing*>(ctx);
            std::lock_guard<std::mutex> lock(self->mutex);
            if (self->count < self->items.size())
            {
                self->items[self->count++] = freed;
            }
        }
    };
    auto ring = std::make_shared<FreedRing>();
    auto reg = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{ring, &FreedRing::notify}).value();

    const GraphicsConnectionEpoch w1Epoch = broker.allocateEpoch().value();
    const GraphicsConnectionEpoch w2Epoch = broker.allocateEpoch().value();
    assert(broker.registerPeer(101U, w1Epoch, p1, {{256U, 64U, 2U}}).hasValue());
    assert(broker.registerPeer(102U, w2Epoch, p2, {{256U, 64U, 2U}}).hasValue());

    // Warm one cycle so credit cell, idle backing, and arena state are established.
    const auto warmGrant = broker.grantWriter(101U, w1Epoch, 256U, 64U).value();
    {
        auto view = broker.writableView(warmGrant.leaseId, warmGrant.generation, 101U, w1Epoch).value();
        view.data[0] = std::byte{0x11};
    }
    assert(broker.publish(warmGrant.leaseId, warmGrant.generation, 101U, w1Epoch).hasValue());
    assert(broker.releaseLease(warmGrant.leaseId, warmGrant.generation, 101U, w1Epoch).hasValue());

    // 1. publish() + releaseLease() to Idle performs zero heap allocations.
    const auto g1 = broker.grantWriter(101U, w1Epoch, 256U, 64U).value();
    {
        ScopedAllocationCounter counter;
        assert(broker.publish(g1.leaseId, g1.generation, 101U, w1Epoch).hasValue());
        assert(broker.releaseLease(g1.leaseId, g1.generation, 101U, w1Epoch).hasValue());
        assert(counter.count() == 0U);
    }

    // 2. Local view pin release back to Idle performs zero heap allocations.
    const auto g2 = broker.grantWriter(101U, w1Epoch, 256U, 64U).value();
    assert(broker.publish(g2.leaseId, g2.generation, 101U, w1Epoch).hasValue());
    auto localView = broker.createLocalReaderView(g2.allocationId, g2.generation).value();
    assert(broker.releaseLease(g2.leaseId, g2.generation, 101U, w1Epoch).hasValue());
    {
        ScopedAllocationCounter counter;
        localView = {};
        assert(counter.count() == 0U);
    }
    assert(broker.backingState(g2.allocationId).value() == GraphicsBackingState::Idle);

    // 3. markEpochDisconnectedUncertain + declareEpochDead (inline PinSyncBatch + Freed notification) = 0 allocs.
    {
        ScopedAllocationCounter counter;
        assert(broker.markEpochDisconnectedUncertain(101U, w1Epoch).hasValue());
        const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 5100U, 0, true};
        assert(broker.declareEpochDead(101U, w1Epoch, proof).hasValue());
        assert(counter.count() == 0U);
    }
    assert(ring->count == 1U);
    assert(ring->items[0].allocationId == g2.allocationId);

    // 4. Unregistering producer evicts its Idle backing and fires Freed notification with 0 allocs.
    const auto g3 = broker.grantWriter(102U, w2Epoch, 256U, 64U).value();
    assert(broker.publish(g3.leaseId, g3.generation, 102U, w2Epoch).hasValue());
    assert(broker.releaseLease(g3.leaseId, g3.generation, 102U, w2Epoch).hasValue());
    {
        ScopedAllocationCounter counter;
        p2 = {};
        assert(counter.count() == 0U);
    }
    assert(ring->count == 2U);
    assert(ring->items[1].allocationId == g3.allocationId);
    assert(ring->items[1].peerId == 102U);
    assert(ring->items[1].epoch == w2Epoch);

    // 5. FinalReleaseAction execution on bindReadOnly/bindWritable destruction performs zero allocations.
    {
        auto writable = GraphicsSharedAllocation::createWritable(256U, 64U, 1U, 99U).value();
        const auto* rawShared = static_cast<const GraphicsSharedAllocation*>(writable.get());
        auto desc = rawShared->exportWritableDescriptor();
        const GraphicsSharedAllocation::SharedLayout layout{
            rawShared->mappedBytes(), rawShared->payloadOffset(), rawShared->capacity(), rawShared->payloadAlignment()};
        auto map = GraphicsSharedAllocation::mapBacking(std::move(desc), layout, true).value();
        auto owner = std::make_shared<std::atomic<int>>(0);
        auto thunk = +[](const std::weak_ptr<void>& w, std::uint64_t leaseId, std::uint32_t gen) noexcept {
            if (auto ptr = std::static_pointer_cast<std::atomic<int>>(w.lock()))
            {
                if (leaseId == 77U && gen == 1U) ptr->fetch_add(1, std::memory_order_relaxed);
            }
        };
        auto bound = GraphicsSharedAllocation::bindWritable(
            map, layout, 1U, 99U, GraphicsSharedAllocation::FinalReleaseAction{owner, 77U, 1U, thunk}).value();
        {
            ScopedAllocationCounter counter;
            bound = {};
            assert(counter.count() == 0U);
        }
        assert(owner->load(std::memory_order_relaxed) == 1);
    }

    // 6. GraphicsSharedCreditWallet reserve, abandon/reclaim, callback request, query, and shutdown = 0 allocs.
    {
        auto producerResult = engine.registerProducer({"wallet-za", 0U, 1024U});
        assert(producerResult.hasValue());
        auto pWallet = std::move(producerResult).value();
        auto epochResult = broker.allocateEpoch();
        assert(epochResult.hasValue());
        const GraphicsConnectionEpoch wEpoch = epochResult.value();
        assert(broker.registerPeer(103U, wEpoch, pWallet, {{256U, 64U, 2U}}).hasValue());

        std::atomic<std::size_t> reqCount{0};
        std::atomic<std::size_t>* reqPtr = &reqCount;
        GraphicsSharedCreditWallet wallet(
            103U, wEpoch, pWallet.context().domainId(), {{256U, 64U, 2U}},
            [reqPtr](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t, std::size_t) {
                reqPtr->fetch_add(1U, std::memory_order_relaxed);
            });

        auto wg1Result = broker.grantWriter(103U, wEpoch, 256U, 64U);
        assert(wg1Result.hasValue());
        const auto wg1 = wg1Result.value();
        auto wg2Result = broker.grantWriter(103U, wEpoch, 256U, 64U);
        assert(wg2Result.hasValue());
        const auto wg2 = wg2Result.value();
        auto wv1Result = broker.writableView(wg1.leaseId, wg1.generation, 103U, wEpoch);
        assert(wv1Result.hasValue());
        auto wv1 = std::move(wv1Result).value();
        auto wv2Result = broker.writableView(wg2.leaseId, wg2.generation, 103U, wEpoch);
        assert(wv2Result.hasValue());
        auto wv2 = std::move(wv2Result).value();
        assert(wallet.depositCredit(wg1, std::move(wv1.backing)));
        assert(wallet.depositCredit(wg2, std::move(wv2.backing)));

        {
            ScopedAllocationCounter counter;
            auto s1 = wallet.context().allocate(256U, 64U);
            auto s2 = wallet.context().allocate(256U, 64U);
            assert(s1.hasValue() && s2.hasValue());
            assert(wallet.availableCredits() == 0U);
            assert(wallet.availableCreditsFor(256U, 64U) == 0U);

            // Empty -> triggers immutable requestCallback without copying/allocating.
            assert(wallet.context().allocate(256U, 64U).error() == GraphicsFrameError::NoReadyCredit);
            assert(wallet.asyncRequestCount() == 1U);

            // Drop s1 (abandon), then reserve reclaims s1's node/slot without allocating.
            s1 = GraphicsFrameError::None;
            s1 = wallet.context().allocate(256U, 64U);
            assert(s1.hasValue());

            // Shut down while credits remain reserved, then repeat shutdown.
            wallet.shutdown();
            wallet.shutdown();
            assert(wallet.availableCredits() == 0U);
            s1 = GraphicsFrameError::None;
            s2 = GraphicsFrameError::None;
            assert(counter.count() == 0U);
        }
        assert(reqCount.load(std::memory_order_relaxed) == 1U);

        // Granted backings remain pinned until the peer explicitly releases the unused credits.
        assert(broker.releaseLease(wg1.leaseId, wg1.generation, 103U, wEpoch).hasValue());
        assert(broker.releaseLease(wg2.leaseId, wg2.generation, 103U, wEpoch).hasValue());

        // Also check broker closeEpoch & shutdown & registration unregister while live backings exist.
        auto wg3Result = broker.grantWriter(103U, wEpoch, 256U, 64U);
        assert(wg3Result.hasValue());
        const auto wg3 = wg3Result.value();
        assert(broker.publish(wg3.leaseId, wg3.generation, 103U, wEpoch).hasValue());
        assert(broker.releaseLease(wg3.leaseId, wg3.generation, 103U, wEpoch).hasValue());
        auto wg4Result = broker.grantWriter(103U, wEpoch, 256U, 64U);
        assert(wg4Result.hasValue());
        const auto wg4 = wg4Result.value();
        (void)wg4;

        {
            ScopedAllocationCounter counter;
            assert(broker.closeEpoch(103U, wEpoch).error() == GraphicsLeaseError::OutstandingHolders);
            reg.unregister();
            broker.shutdown();
            p1 = {};
            pWallet = {};
            enginePtr.reset();
            assert(counter.count() == 0U);
        }
    }
}

} // namespace

/** One block aliased by a range and an image, so a single backing serves two resources. */
GraphicsFrame buildImportInput(GraphicsFrameContext& context)
{
    GraphicsFrameAssembler builder(context);
    auto region = builder.reserve<std::uint8_t>(256U, 64U).value();
    std::fill(region.begin(), region.end(), std::uint8_t{3});
    const GraphicsSpan<std::uint8_t> block = builder.seal(std::move(region));
    RangeFrame range;
    range.width = 4;
    range.height = 4;
    GraphicsResourceSamples rangeSamples(builder, "range", {}, 4, 4);
    rangeSamples.add(GraphicsFrameAssembler::slice<float>(block, 0U, 16U).value(),
                     GraphicsChannelRole::CoordinateC, range.z.samples);
    GraphicsImage image;
    image.pixels = GraphicsFrameAssembler::slice<std::uint8_t>(block, 128U, 16U).value();
    image.width = 4;
    image.height = 4;
    image.stride = 4;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    builder.addRange("range", std::move(range));
    builder.addImage("image", std::move(image));
    return std::move(builder).publish().value();
}

// 7. Frame import: the already-admitted path allocates nothing, a re-bind allocates exactly one admission
//    record per newly bound block and nothing else, and a materializing import allocates only its storage
//    (none once the Managed idle pool and the producer's content pool are warm).
void runImportAllocTests()
{
    GraphicsEngine engine({1U << 20U});
    auto producer = engine.registerProducer({"import.zero-alloc", 0U, 1U << 20U}).value();
    GraphicsImportReport report;

    // Already admitted: a frame built on the producer's own context.
    {
        const GraphicsFrame admitted = buildImportInput(producer.context());
        for (int i = 0; i < 4; ++i) assert(producer.importFrame(admitted, {}, &report));
        ScopedAllocationCounter counter;
        for (int i = 0; i < 64; ++i)
        {
            auto result = producer.importFrame(admitted, {}, &report);
            assert(result && report.sameFrame && report.reboundBackings == 0U && report.materializedBackings == 0U);
        }
        assert(counter.count() == 0U);
    }

    // Re-bind: three distinct Local backings (heap block, adopted vector, external backing), one admission record each.
    {
        std::vector<float> samples(16U, 1.0F);
        struct alignas(64) ExternalBlock
        {
            std::byte data[64]{};
        };
        auto owner = std::make_shared<ExternalBlock>();
        const GraphicsExternalBacking backing = makeGraphicsExternalBacking(owner, owner->data, 64U, 64U).value();
        GraphicsFrame input;
        {
            GraphicsFrameAssembler builder;
            auto region = builder.reserve<std::uint8_t>(16U).value();
            std::fill(region.begin(), region.end(), std::uint8_t{1});
            GraphicsImage heapImage;
            heapImage.pixels = builder.seal(std::move(region));
            heapImage.width = 4;
            heapImage.height = 4;
            heapImage.stride = 4;
            heapImage.pixelFormat = GraphicsImagePixelFormat::Mono8;
            builder.addImage("heap", std::move(heapImage));
            RangeFrame range;
            range.width = 4;
            range.height = 4;
            GraphicsResourceSamples rangeSamples(builder, "adopted", {}, 4, 4);
            rangeSamples.add(builder.adopt(std::move(samples)).value(), GraphicsChannelRole::CoordinateC,
                             range.z.samples);
            builder.addRange("adopted", std::move(range));
            GraphicsImage ownerImage;
            ownerImage.pixels = builder.borrow<std::uint8_t>(backing, 0U, 16U).value();
            ownerImage.width = 4;
            ownerImage.height = 4;
            ownerImage.stride = 4;
            ownerImage.pixelFormat = GraphicsImagePixelFormat::Mono8;
            builder.addImage("owner", std::move(ownerImage));
            input = std::move(builder).publish().value();
        }
        GraphicsResult<GraphicsFrame> result(GraphicsFrameError::None);
        {
            ScopedAllocationCounter counter;
            result = producer.importFrame(input, {}, &report);
            assert(result && report.sameFrame && report.reboundBackings == 3U && report.materializedBackings == 0U);
            assert(counter.count() == 3U);
            std::printf("import rebind: backings=%zu allocations=%zu\n", report.reboundBackings, counter.count());
            counter.reset();
            result = producer.importFrame(input, {}, &report);
            assert(result && report.sameFrame && report.reboundBackings == 0U);
            assert(counter.count() == 0U);
        }
    }

    // Materialize: a frame of another engine is copied into this one. Cold, the import allocates its
    // storage and the first content; warm (idle block and content slot recycled) it allocates nothing.
    {
        GraphicsEngine foreignEngine({1U << 20U});
        auto foreignProducer = foreignEngine.registerProducer({"foreign", 0U, 1U << 20U}).value();
        const GraphicsFrame foreign = buildImportInput(foreignProducer.context());
        std::size_t coldAllocations = 0;
        {
            ScopedAllocationCounter counter;
            auto result = producer.importFrame(foreign, {}, &report);
            assert(result && !report.sameFrame && report.materializedBackings == 1U && report.copyBytes == 144U);
            coldAllocations = counter.count();
        }
        std::printf("import materialize cold: allocations=%zu\n", coldAllocations);
        assert(coldAllocations == 1U);
        for (int i = 0; i < 4; ++i) assert(producer.importFrame(foreign));
        {
            ScopedAllocationCounter counter;
            for (int i = 0; i < 32; ++i)
            {
                auto result = producer.importFrame(foreign, {}, &report);
                assert(result && report.materializedBackings == 1U && report.copyBytes == 144U);
            }
            assert(counter.count() == 0U);
        }
        assert(producer.context().contentPool()->stats().fallbacks == 0U);
    }
}

// 8. A grant refused with Capacity after the arena evicted idle blocks still destroys those blocks: the evicted
//    blocks are already out of the idle lists, so a refusal that skipped the release chain leaked them. The arena's
//    accounting prechecks keep this state from arising by sizing alone, so the refusal is forced after the evictions.
void runCapacityRefusalReleaseChainTests()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"refuse", 0U, 1024U}).value();

    // Two live 256-byte blocks released together leave 512 idle bytes in two blocks.
    const auto parkTwoIdleBlocks = [&] {
        GraphicsFrameAssembler first(producer.context());
        GraphicsFrameAssembler second(producer.context());
        auto a = first.reserve<std::uint8_t>(256U, 64U).value();
        auto b = second.reserve<std::uint8_t>(256U, 64U).value();
        static_cast<void>(a);
        static_cast<void>(b);
    };

    struct AlignedExternal
    {
        alignas(64) std::byte data[768]{};
    };
    auto external = std::make_shared<AlignedExternal>();
    const GraphicsExternalBacking backing =
        makeGraphicsExternalBacking(external, external->data, sizeof(AlignedExternal), 64U).value();
    external.reset();

    // reserve(): 512 idle + 768 > 1024 makes the arena evict one 256-byte block before the forced refusal.
    parkTwoIdleBlocks();
    assert(engine.stats().idleBytes == 512U);
    {
        GraphicsFrameAssembler builder(producer.context());
        ScopedAllocationCounter counter;
        {
            graphics_backend_testing::ScopedCapacityRefusalAfterEviction refuse;
            assert(builder.reserve<std::uint8_t>(768U, 64U).error() == GraphicsFrameError::Capacity);
        }
        assert(counter.freeCount() == 1U);
        std::printf("capacity refusal reserve: evicted blocks destroyed=%zu\n", counter.freeCount());
    }
    assert(engine.stats().idleBytes == 256U && engine.stats().managedBytes == 256U);

    // adopt(): the factory path refuses the same way and also destroys the evicted block.
    parkTwoIdleBlocks();
    assert(engine.stats().idleBytes == 512U);
    {
        std::vector<std::uint8_t> values(768U);
        GraphicsFrameAssembler builder(producer.context());
        ScopedAllocationCounter counter;
        {
            graphics_backend_testing::ScopedCapacityRefusalAfterEviction refuse;
            assert(builder.adopt(std::move(values)).error() == GraphicsFrameError::Capacity);
        }
        // Metadata preflight may allocate a record. Its rollback and the evicted
        // allocation must both be destroyed.
        assert(counter.freeCount() == counter.count() + 1U);
    }
    assert(engine.stats().idleBytes == 256U && engine.stats().adoptedBytes == 0U);

    // borrow(backing): the already-published external path.
    parkTwoIdleBlocks();
    assert(engine.stats().idleBytes == 512U);
    {
        GraphicsFrameAssembler builder(producer.context());
        ScopedAllocationCounter counter;
        {
            graphics_backend_testing::ScopedCapacityRefusalAfterEviction refuse;
            assert(builder.borrow<std::uint8_t>(backing, 0U, 16U).error() == GraphicsFrameError::Capacity);
        }
        // Metadata preflight may allocate a record. Its rollback and the evicted
        // allocation must both be destroyed.
        assert(counter.freeCount() == counter.count() + 1U);
    }
    assert(engine.stats().idleBytes == 256U && engine.stats().borrowedBytes == 0U);

    // Without the forced refusal the same sizes succeed, so the hook is the only difference.
    parkTwoIdleBlocks();
    {
        GraphicsFrameAssembler builder(producer.context());
        auto region = builder.reserve<std::uint8_t>(768U, 64U);
        assert(region);
    }

    // brokerAllocateShared(): a shared grant refused after it evicted an idle shared backing destroys the block and
    // tells the broker, which drops its record, exactly once.
    {
        GraphicsEngine brokerEngine({1U << 20U});
        auto brokerProducer = brokerEngine.registerProducer({"broker-refuse", 0U, 1024U}).value();
        GraphicsSharedBroker broker(brokerEngine);
        struct FreedLog
        {
            std::mutex mutex;
            std::array<GraphicsFreedBacking, 8> items{};
            std::size_t count = 0;

            static void notify(void* const context, const GraphicsFreedBacking freed) noexcept
            {
                auto* self = static_cast<FreedLog*>(context);
                std::lock_guard<std::mutex> lock(self->mutex);
                if (self->count < self->items.size()) self->items[self->count++] = freed;
            }
        };
        auto log = std::make_shared<FreedLog>();
        auto registration = broker.setBackingFreedCallback(
            GraphicsSharedBroker::BackingFreedCallback{log, &FreedLog::notify}).value();
        const GraphicsConnectionEpoch epoch = broker.allocateEpoch().value();
        assert(broker.registerPeer(301U, epoch, brokerProducer, {{256U, 64U, 2U}, {768U, 64U, 1U}}).hasValue());

        const auto first = broker.grantWriter(301U, epoch, 256U, 64U).value();
        const auto second = broker.grantWriter(301U, epoch, 256U, 64U).value();
        for (const auto& grant : {first, second})
        {
            assert(broker.publish(grant.leaseId, grant.generation, 301U, epoch).hasValue());
            assert(broker.releaseLease(grant.leaseId, grant.generation, 301U, epoch).hasValue());
        }
        assert(broker.backingState(first.allocationId).value() == GraphicsBackingState::Idle);
        assert(broker.backingState(second.allocationId).value() == GraphicsBackingState::Idle);
        assert(brokerEngine.stats().idleBytes == 512U);
        assert(log->count == 0U);

        {
            graphics_backend_testing::ScopedCapacityRefusalAfterEviction refuse;
            assert(broker.grantWriter(301U, epoch, 768U, 64U).error() == GraphicsLeaseError::Capacity);
        }
        // One 256-byte idle shared block was evicted and destroyed: the arena accounts one block, and the broker was
        // told once, which erased its record.
        assert(brokerEngine.stats().idleBytes == 256U && brokerEngine.stats().mappedRegions == 1U);
        assert(log->count == 1U);
        const std::uint64_t evicted = log->items[0].allocationId;
        assert(evicted == first.allocationId || evicted == second.allocationId);
        const std::uint64_t kept = evicted == first.allocationId ? second.allocationId : first.allocationId;
        assert(!broker.backingState(evicted).hasValue());
        assert(broker.backingState(kept).value() == GraphicsBackingState::Idle);

        // The same grant without the hook succeeds again at these sizes.
        const auto granted = broker.grantWriter(301U, epoch, 768U, 64U);
        assert(granted.hasValue());
    }
}

int main()
{
    runHeapZeroAllocTests();
    runManagedSteadyFrameZeroAllocTests();
    runSharedMappedZeroAllocTests();
    runSharedBrokerZeroAllocTests();
    runImportAllocTests();
    runCapacityRefusalReleaseChainTests();
    return 0;
}
