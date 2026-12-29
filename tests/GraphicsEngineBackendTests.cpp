// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "TestHangLimit.h"
#include "GraphicsResourceFixture.h"
#include "backend/GraphicsEngine.h"
#include "backend/GraphicsEngineTestHooks.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/GraphicsSharedBroker.h"
#include "engine/GraphicsFrameAccounting.h"
#include "engine/GraphicsFrameInternals.h"
#include "TestMemoryPageSize.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static_assert(!std::is_copy_constructible_v<GraphicsEngine>);
static_assert(!std::is_move_constructible_v<GraphicsEngine>);
static_assert(!std::is_copy_constructible_v<GraphicsProducer>);
static_assert(std::is_nothrow_move_constructible_v<GraphicsProducer>);
static_assert(!std::is_copy_constructible_v<GraphicsViewerRegistration>);
static_assert(std::is_nothrow_move_constructible_v<GraphicsViewerRegistration>);

namespace {

struct BorrowedOwner
{
    std::vector<float> samples;
};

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

void addRangeWithZ(GraphicsFrameAssembler& builder, const std::string_view id, const int width, const int height,
                   const float zValue)
{
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    auto region = builder.reserve<float>(count).value();
    std::fill(region.begin(), region.end(), zValue);
    const GraphicsSpan<float> z = builder.seal(std::move(region));
    RangeFrame range;
    range.width = width;
    range.height = height;
    GraphicsResourceSamples samples(builder, id, {}, width, height);
    samples.add(z, GraphicsChannelRole::CoordinateC, range.z.samples);
    builder.addRange(id, std::move(range));
}

void headlessConstruction()
{
    GraphicsEngine engine({4096U});
    const GraphicsEngineStats stats = engine.stats();
    assert(stats.globalBudgetBytes == 4096U);
    assert(stats.writableBytes == 0U);
    assert(stats.publishedBytes == 0U);
    assert(stats.idleBytes == 0U);
    assert(stats.adoptedBytes == 0U);
    assert(stats.borrowedBytes == 0U);
    assert(stats.managedBytes == 0U);
    assert(stats.activeProducers == 0U);
    assert(stats.attachedViewers == 0U);
    assert(stats.producers.empty());
}

using graphics_backend_detail::BudgetClock;
using graphics_backend_detail::MemoryBudgetSample;
using graphics_backend_detail::MemoryPressure;
using graphics_backend_detail::SharedArenaAccess;

constexpr std::size_t kMiB = 1024U * 1024U;

MemoryBudgetSample smallBudget(const std::size_t room, const MemoryPressure pressure = MemoryPressure::Normal)
{
    MemoryBudgetSample sample;
    sample.constraints[0] = {64U * kMiB, 32U * kMiB, false};
    sample.constraints[1] = {16U * kMiB, 4U * kMiB + room, false};
    sample.count = 2U;
    sample.pressure = pressure;
    return sample;
}

void reservationChecksLiveChargeAndTrimsIdle()
{
    const auto verify = [](GraphicsEngine& engine, const bool adaptive) {
        constexpr std::size_t quantum = 1024U;
        auto producer = engine.registerProducer({"uncapped"}).value();
        assert(!engine.stats().producers.front().maxBytes);

        {
            auto live = producer.context().allocate(768U * quantum, 64U);
            assert(live);
            assert(engine.registerProducer({"reserved", 512U * quantum}).error() == GraphicsFrameError::Capacity);
            assert(engine.stats().managedBytes == 768U * quantum);
            assert(engine.stats().activeProducers == 1U);
        }

        assert(engine.stats().idleBytes == 768U * quantum);
        auto reserved = engine.registerProducer({"reserved", 512U * quantum}).value();
        assert(engine.stats().idleBytes == 0U);
        if (adaptive)
            SharedArenaAccess::sampleForTesting(engine, smallBudget(1152U * quantum), BudgetClock::now());
        assert(producer.context().allocate(641U * quantum, 64U).error() == GraphicsFrameError::Capacity);
        assert(reserved.context().allocate(1024U * quantum, 64U));
    };

    GraphicsEngine fixed({1152U * 1024U});
    verify(fixed, false);

    auto adaptive = SharedArenaAccess::createSampledTestEngine();
    SharedArenaAccess::sampleForTesting(*adaptive, smallBudget(1152U * 1024U), BudgetClock::now());
    verify(*adaptive, true);
}

void reservationTrimFreesBrokerBacking()
{
    using namespace graphics_backend_detail;

    struct Observer final : BrokerArenaObserver
    {
        Observer(const std::shared_ptr<ManagedArena>& arena, std::uint64_t brokerId)
            : arena(arena), brokerId(brokerId) {}

        void onArenaBackingEvent(const std::uint64_t allocationId, const BrokerArenaEventKind kind,
                                 const std::uint64_t arenaSeq) noexcept override
        {
            assert(kind == BrokerArenaEventKind::Freed);
            freed = {allocationId, kind, arenaSeq};
            ++notifications;

            // The block still exists during notification. A missing sequence proves the lookup cannot find it.
            const auto lookup = SharedArenaAccess::brokerPinAndRetain(arena, brokerId, allocationId, 1U, 3U);
            assert(!lookup.retained && lookup.arenaSeq == 0U);
        }

        const std::shared_ptr<ManagedArena>& arena;
        const std::uint64_t brokerId;
        BrokerArenaEvent freed;
        unsigned int notifications = 0U;
    };

    const auto verify = [](GraphicsEngine& engine) {
        constexpr std::size_t payload = 768U * 1024U;
        constexpr std::uint64_t allocationId = 1U;
        auto producer = engine.registerProducer({"shared idle"}).value();
        const auto arena = SharedArenaAccess::arenaOf(engine).lock();
        const auto brokerId = SharedArenaAccess::registerBroker(arena);
        const auto observer = std::make_shared<Observer>(arena, brokerId);
        auto grant = SharedArenaAccess::brokerAllocateShared(
            arena, brokerId, producer.id(), payload, 64U, allocationId, 1U, observer).value();
        const auto idle = SharedArenaAccess::brokerUpdatePin(
            arena, brokerId, allocationId, 2U, false, false, false, std::move(grant.allocationRef));
        assert(idle.outcome == BrokerPinOutcome::Idle);
        assert(engine.stats().idleBytes == payload && observer->notifications == 0U);

        auto reserved = engine.registerProducer({"reserved", 512U * 1024U}).value();
        assert(engine.stats().idleBytes == 0U && engine.stats().mappedRegions == 0U);
        assert(observer->notifications == 1U && observer->freed.allocationId == allocationId);
        assert(observer->freed.arenaSeq > idle.arenaSeq);
        producer = {};
        assert(observer->notifications == 1U);
    };

    constexpr std::size_t budget = 1152U * 1024U;
    GraphicsEngine fixed({budget});
    verify(fixed);

#if defined(_WIN32) || defined(__linux__)
    auto adaptive = SharedArenaAccess::createSampledTestEngine();
    SharedArenaAccess::sampleForTesting(*adaptive, smallBudget(budget), BudgetClock::now());
    verify(*adaptive);
#endif
}

void brokerAllocationFailureAfterEvictionReportsFreed()
{
    using namespace graphics_backend_detail;

    struct Observer final : BrokerArenaObserver
    {
        void onArenaBackingEvent(const std::uint64_t allocationId, const BrokerArenaEventKind kind,
                                 const std::uint64_t arenaSeq) noexcept override
        {
            assert(kind == BrokerArenaEventKind::Freed);
            freed = {allocationId, kind, arenaSeq};
            ++notifications;
        }
        BrokerArenaEvent freed;
        unsigned int notifications = 0U;
    };

    constexpr std::size_t budget = 1152U * 1024U;
    constexpr std::size_t idlePayload = 768U * 1024U;
    constexpr std::size_t failedPayload = 512U * 1024U;
    GraphicsEngine engine({budget});
    auto producer = engine.registerProducer({"shared idle"}).value();
    const auto arena = SharedArenaAccess::arenaOf(engine).lock();
    const auto brokerId = SharedArenaAccess::registerBroker(arena);
    const auto observer = std::make_shared<Observer>();
    auto grant = SharedArenaAccess::brokerAllocateShared(
        arena, brokerId, producer.id(), idlePayload, 64U, 1U, 1U, observer).value();
    const auto idle = SharedArenaAccess::brokerUpdatePin(
        arena, brokerId, 1U, 2U, false, false, false, std::move(grant.allocationRef));
    assert(idle.outcome == BrokerPinOutcome::Idle);
    assert(engine.stats().idleBytes == idlePayload && observer->notifications == 0U);

    {
        graphics_backend_testing::ScopedAllocationFailure fault;
        const auto failed = SharedArenaAccess::brokerAllocateShared(
            arena, brokerId, producer.id(), failedPayload, 64U, 2U, 1U, observer);
        assert(failed.error() == GraphicsFrameError::Allocation);
    }
    assert(observer->notifications == 1U && observer->freed.allocationId == 1U);
    assert(engine.stats().managedBytes == 0U && engine.stats().idleBytes == 0U);
}

void adaptiveBudgetConstraintsAndLifecycle()
{
    using graphics_backend_detail::constraintAllowance;
    constexpr auto max = (std::numeric_limits<std::size_t>::max)();
    static_assert(constraintAllowance(max, max, max, max).ceiling == 0U);
    static_assert(constraintAllowance(max, max, max / 2U, max / 2U).ceiling == max);
    static_assert(constraintAllowance(3U, 0U, 4U, max).ceiling == 0U);
    static_assert(constraintAllowance(max, 0U, max - 1U, 0U).ceiling == 1U);
    static_assert(graphics_backend_detail::memoryHeadroom(16U * kMiB) == 4U * kMiB);

    // A 4096-byte floor: allocations to the floor need no sample, growth above
    // it does (the rest of this test exercises the sampled path above the floor).
    auto engine = SharedArenaAccess::createSampledTestEngine(4096U);
    auto producer = engine->registerProducer({"startup"}).value();
    auto allocate = [&](std::size_t bytes) { return producer.context().allocate(bytes, 64U); };
    assert(engine->stats().globalBudgetBytes == 4096U);
    assert(allocate(64U));
    assert(engine->registerProducer({"nonzero reserve", 8192U}).error() == GraphicsFrameError::Capacity);

    const auto good = smallBudget(2U * kMiB);
    SharedArenaAccess::sampleForTesting(*engine, good, BudgetClock::now() - std::chrono::seconds(4));
    assert(engine->stats().globalBudgetBytes == 4096U);
    assert(allocate(64U));
    SharedArenaAccess::sampleForTesting(*engine, good, BudgetClock::now());
    assert(engine->stats().globalBudgetBytes <= 2U * kMiB
           && engine->stats().globalBudgetBytes > 2U * kMiB - 128U * 1024U);

    // A payload equal to the ceiling still needs backing overhead above the floor.
    assert(allocate(2U * kMiB).error() == GraphicsFrameError::Capacity);
    auto held = allocate(1400U * 1024U);
    assert(held);
    assert(allocate(700U * 1024U).error() == GraphicsFrameError::Capacity);
    assert(engine->stats().managedBytes == 1400U * 1024U + 64U);

    SharedArenaAccess::sampleForTesting(*engine, smallBudget(4U * kMiB, MemoryPressure::Warning),
                                       BudgetClock::now());
    assert(engine->stats().globalBudgetBytes <= 2U * kMiB);
    assert(allocate(700U * 1024U).error() == GraphicsFrameError::Capacity);

    SharedArenaAccess::sampleForTesting(*engine, smallBudget(4U * kMiB, MemoryPressure::Critical),
                                       BudgetClock::now());
    // Critical pressure reports the floor, not a zero budget.
    assert(engine->stats().globalBudgetBytes == 4096U);
    assert(held && engine->stats().writableBytes == 1400U * 1024U);
    assert(allocate(64U).error() == GraphicsFrameError::Capacity);
    SharedArenaAccess::sampleForTesting(*engine, good, BudgetClock::now());
    assert(allocate(256U * 1024U));

    // A backing that returns idle remains charged once when issued again.
    const auto before = engine->stats().managedBytes;
    assert(allocate(256U * 1024U));
    assert(engine->stats().managedBytes == before);
    // Blocking pressure trims idle backing while an issued writable backing stays valid.
    SharedArenaAccess::sampleForTesting(*engine, {}, BudgetClock::now());
    assert(engine->stats().idleBytes == 0U);
    assert(engine->stats().writableBytes == 1400U * 1024U);
}

void adaptiveLocalReusePreservesReservations()
{
    constexpr std::size_t reserve = 4U * kMiB;
    constexpr std::size_t payload = 2U * kMiB;
    constexpr std::size_t request = 1664U * 1024U;
    const auto high = smallBudget(7U * kMiB);
    auto engine = SharedArenaAccess::createSampledTestEngine();
    SharedArenaAccess::sampleForTesting(*engine, high, BudgetClock::now());
    auto reserved = engine->registerProducer({"reservation owner", reserve}).value();
    auto producer = engine->registerProducer({"idle owner"}).value();
    auto context = producer.context();

    auto initial = context.allocate(payload, 64U).value();
    const auto generation = initial.backing->generation();
    initial = {};
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(5888U * 1024U), BudgetClock::now());
    const auto shrunk = engine->stats();
    // A fresh allocation of the request fits the floor, but reusing the entire backing does not.
    assert(shrunk.globalBudgetBytes >= reserve + request && shrunk.globalBudgetBytes < reserve + payload);
    assert(shrunk.idleBytes == payload);
    assert(context.allocate(request, 64U).error() == GraphicsFrameError::Capacity);
    assert(engine->stats().idleBytes == payload && engine->stats().writableBytes == 0U);

    SharedArenaAccess::sampleForTesting(*engine, high, BudgetClock::now());
    auto recovered = context.allocate(request, 64U).value();
    assert(recovered.backing->capacity() == payload && recovered.backing->generation() == generation + 1U);
    assert(engine->stats().managedBytes == payload);
}

void adaptiveFloorDoesNotClampSampledBudget()
{
    // The constructor argument is now the floor, not a ceiling: the sampled
    // budget may grow above it, and a sample below it still reports the floor.
    auto engine = SharedArenaAccess::createSampledTestEngine(kMiB);
    auto producer = engine->registerProducer({"floored adaptive"}).value();
    GraphicsSharedBroker broker(*engine);
    const auto wakes = std::make_shared<unsigned int>(0U);
    auto registration = broker.setCapacityAvailableCallback({wakes, [](void* context) noexcept {
        ++*static_cast<unsigned int*>(context);
    }}).value();

    SharedArenaAccess::sampleForTesting(*engine, smallBudget(kMiB), BudgetClock::now());
    assert(engine->stats().globalBudgetBytes == kMiB && *wakes == 1U);
    // Exactly the floor is admitted exactly as in Fixed mode, sampled room aside.
    auto live = producer.context().allocate(kMiB, 64U);
    assert(live);
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(4U * kMiB), BudgetClock::now());
    assert(engine->stats().globalBudgetBytes > kMiB && engine->stats().globalBudgetBytes <= 4U * kMiB);
    assert(*wakes == 2U);
    assert(!engine->stats().producers.front().maxBytes);
    // Above the floor, growth follows the sampled budget instead of a ceiling.
    assert(producer.context().allocate(768U * 1024U, 64U));
    assert(producer.context().allocate(257U * 1024U, 64U));
    assert(engine->stats().managedBytes == kMiB + 768U * 1024U + 257U * 1024U);

    // A sample that no longer covers the charge above the floor closes
    // above-floor growth and reclaims idle down to the floor, never below it.
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(0U), BudgetClock::now());
    assert(engine->stats().globalBudgetBytes == kMiB);
    assert(engine->stats().idleBytes == 0U && engine->stats().managedBytes == kMiB);
    assert(producer.context().allocate(64U, 64U).error() == GraphicsFrameError::Capacity);

    auto lowerBudget = SharedArenaAccess::createSampledTestEngine(kMiB);
    SharedArenaAccess::sampleForTesting(*lowerBudget, smallBudget(256U * 1024U), BudgetClock::now());
    assert(lowerBudget->stats().globalBudgetBytes == kMiB);
}

void adaptiveExternalAttributionAndRollback()
{
    // A floor below the 4096-byte rebind keeps this test on the sampled path.
    auto engine = SharedArenaAccess::createSampledTestEngine(1024U);
    auto producer = engine->registerProducer({"external"}).value();
    auto localBacking = [] {
        GraphicsFrameAssembler builder;
        builder.addImage("external", makeMonoImage(builder, 64, 64, 17U));
        auto frame = std::move(builder).publish().value();
        return frame.images()[0].payload.pixels.allocation();
    };
    const auto first = localBacking();
    const auto second = localBacking();
    const std::array<const GraphicsAllocationRef*, 2> duplicate{&first, &first};
    assert(producer.context().rebindExternal(duplicate.data(), duplicate.size()).error() == GraphicsFrameError::Capacity);

    SharedArenaAccess::sampleForTesting(*engine, smallBudget(kMiB), BudgetClock::now());
    assert(producer.context().rebindExternal(duplicate.data(), duplicate.size()).value() == 4096U);
    SharedArenaAccess::sampleForTesting(*engine, {}, BudgetClock::now());
    assert(producer.context().rebindExternal(duplicate.data(), duplicate.size()).value() == 0U);
    const std::array<const GraphicsAllocationRef*, 2> mixed{&first, &second};
    assert(producer.context().rebindExternal(mixed.data(), mixed.size()).error() == GraphicsFrameError::Capacity);
    assert(second->domainId() == 0U && engine->stats().managedBytes == 4096U);

    SharedArenaAccess::sampleForTesting(*engine, smallBudget(kMiB), BudgetClock::now());
    {
        graphics_backend_testing::ScopedAllocationFailure fault;
        assert(producer.context().allocate(4096U, 64U).error() == GraphicsFrameError::Allocation);
        assert(engine->stats().writableBytes == 0U && engine->stats().managedBytes == 4096U);
    }
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(kMiB), BudgetClock::now());
    assert(producer.context().rebindExternal(mixed.data(), mixed.size()).value() == 4096U);
}

void adaptiveSamplerObservesInFlightFactory()
{
    auto engine = SharedArenaAccess::createSampledTestEngine();
    auto producer = engine->registerProducer({"factory"}).value();
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(2U * kMiB), BudgetClock::now());
    struct State
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool entered = false;
        bool resume = false;
    } state;
    auto factory = [](void* opaque) noexcept -> GraphicsAllocation* {
        auto& state = *static_cast<State*>(opaque);
        std::unique_lock<std::mutex> lock(state.mutex);
        state.entered = true;
        state.cv.notify_one();
        state.cv.wait(lock, [&] { return state.resume; });
        return nullptr;
    };
    std::thread worker([&] {
        assert(producer.context().admitExternal(GraphicsAllocationOrigin::Adopted, kMiB, factory, &state).error()
               == GraphicsFrameError::Allocation);
    });
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        assert(state.cv.wait_for(lock, graphics_test::hangLimit, [&] { return state.entered; }));
    }
    assert(engine->stats().writableBytes == kMiB);
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(2U * kMiB), BudgetClock::now());
    assert(producer.context().allocate(kMiB, 64U).error() == GraphicsFrameError::Capacity);
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.resume = true;
    }
    state.cv.notify_one();
    worker.join();
    assert(engine->stats().managedBytes == 0U);
    assert(producer.context().allocate(kMiB, 64U).error() == GraphicsFrameError::Capacity);
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(2U * kMiB), BudgetClock::now());
    assert(producer.context().allocate(kMiB, 64U));
}

void adaptiveSampleCannotReopenSpentRoom()
{
    auto engine = SharedArenaAccess::createSampledTestEngine();
    auto producer = engine->registerProducer({"sample revision"}).value();
    const auto initial = smallBudget(2U * kMiB);
    SharedArenaAccess::sampleForTesting(*engine, initial, BudgetClock::now());
    struct State
    {
        GraphicsFrameContext* context;
        GraphicsResult<GraphicsAllocationSlice> allocation{GraphicsFrameError::Allocation};
    } state{&producer.context()};
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(4U * kMiB), BudgetClock::now(),
        [](void* opaque) noexcept {
            auto& state = *static_cast<State*>(opaque);
            state.allocation = state.context->allocate(1536U * 1024U, 64U);
        }, &state);
    assert(state.allocation && engine->stats().globalBudgetBytes == 2U * kMiB);
    assert(producer.context().allocate(kMiB, 64U).error() == GraphicsFrameError::Capacity);
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(4U * kMiB), BudgetClock::now());
    assert(producer.context().allocate(kMiB, 64U));
}

void adaptiveBrokerBudgetEventsWithoutBackings()
{
    auto engine = SharedArenaAccess::createSampledTestEngine(4096U);
    GraphicsSharedBroker broker(*engine);
    struct State
    {
        GraphicsEngine* engine = nullptr;
        unsigned int recoveries = 0;
        unsigned int reclaim = 0;
        std::uint64_t revision = 0;
    };
    const auto state = std::make_shared<State>();
    state->engine = engine.get();
    auto recovery = broker.setCapacityAvailableCallback({state, [](void* opaque) noexcept {
        auto& state = *static_cast<State*>(opaque);
        assert(state.engine->stats().globalBudgetBytes != 0U);
        ++state.recoveries;
    }}).value();
    auto pressure = broker.setBudgetReclaimCallback({state, [](void* opaque, const auto& event) noexcept {
        auto& state = *static_cast<State*>(opaque);
        assert(event.revision > state.revision);
        state.revision = event.revision;
        if (event.reclaimNeeded) ++state.reclaim;
    }}).value();
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(kMiB), BudgetClock::now());
    assert(state->recoveries == 1U);
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(kMiB), BudgetClock::now());
    assert(state->recoveries == 1U && state->reclaim == 0U);
    const auto ceiling = engine->stats().globalBudgetBytes;
    std::this_thread::sleep_for(graphics_backend_detail::kBudgetSampleLifetime);
    // Expiry falls back to the floor; the reported budget is never zero.
    assert(engine->stats().globalBudgetBytes == 4096U);
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(kMiB), BudgetClock::now());
    assert(engine->stats().globalBudgetBytes == ceiling && state->recoveries == 2U);

    // With no charge above the floor, Critical pressure raises no reclaim.
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(kMiB, MemoryPressure::Critical), BudgetClock::now());
    assert(state->recoveries == 2U && state->reclaim == 0U);
    assert(engine->stats().globalBudgetBytes == 4096U);
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(kMiB), BudgetClock::now());
    assert(state->recoveries == 3U);
    broker.shutdown();
    SharedArenaAccess::sampleForTesting(*engine, {}, BudgetClock::now());
    assert(state->reclaim == 0U);
}

void adaptiveFloorLowerCoveringSampleDoesNotReclaim()
{
    // The constructor argument is the Adaptive floor: the sampled ceiling may
    // fall while it still covers the current charge without raising reclaim.
    auto engine = SharedArenaAccess::createSampledTestEngine(kMiB);
    GraphicsSharedBroker broker(*engine);
    struct Counts
    {
        unsigned int recoveries = 0;
        unsigned int reclaim = 0;
    };
    const auto counts = std::make_shared<Counts>();
    auto recovery = broker.setCapacityAvailableCallback({counts, [](void* context) noexcept {
        ++static_cast<Counts*>(context)->recoveries;
    }}).value();
    auto pressure = broker.setBudgetReclaimCallback({counts, [](void* context, const auto& event) noexcept {
        if (event.reclaimNeeded) ++static_cast<Counts*>(context)->reclaim;
    }}).value();

    auto producer = engine->registerProducer({"floor churn"}).value();
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(6U * kMiB), BudgetClock::now());
    const auto recovered = counts->recoveries;
    assert(recovered == 1U && counts->reclaim == 0U);
    const auto previousBudget = engine->stats().globalBudgetBytes;
    assert(previousBudget > 5U * kMiB);

    auto held = producer.context().allocate(768U * 1024U, 64U).value();
    {
        auto idle = producer.context().allocate(512U * 1024U, 64U).value();
        idle = {};
    }
    assert(engine->stats().managedBytes == 1280U * 1024U);
    assert(engine->stats().idleBytes == 512U * 1024U);

    // A slightly lower sampled ceiling that still covers the charge above the
    // 1 MiB floor must not raise reclaim, free idle backings, or lose grants.
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(3U * kMiB), BudgetClock::now());
    const auto covering = engine->stats();
    assert(covering.globalBudgetBytes < previousBudget);
    assert(covering.globalBudgetBytes > covering.managedBytes);
    assert(counts->reclaim == 0U);
    assert(covering.idleBytes == 512U * 1024U && covering.managedBytes == 1280U * 1024U);

    // A sample whose ceiling falls below the current charge above the floor
    // reclaims idle charge above the floor only; the writable held backing and
    // the floor itself survive, and the effective budget reports the floor.
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(512U * 1024U), BudgetClock::now());
    const auto belowCharge = engine->stats();
    assert(counts->reclaim == 1U);
    assert(belowCharge.globalBudgetBytes == kMiB);
    assert(belowCharge.idleBytes == 0U);
    assert(belowCharge.writableBytes == 768U * 1024U && belowCharge.managedBytes == 768U * 1024U);
    assert(held.backing);

    SharedArenaAccess::sampleForTesting(*engine, smallBudget(6U * kMiB), BudgetClock::now());
    assert(counts->recoveries > recovered && counts->reclaim == 1U);

    // Reclaim trimming stops at the floor: with 768 KiB of idle charge above a
    // 768 KiB held backing, only the largest idle block is trimmed to reach
    // the 1 MiB floor and the remaining idle block below it survives.
    {
        auto idle256 = producer.context().allocate(256U * 1024U, 64U).value();
        idle256 = {};
    }
    {
        auto idle512 = producer.context().allocate(512U * 1024U, 64U).value();
        idle512 = {};
    }
    assert(engine->stats().managedBytes == 1536U * 1024U);
    assert(engine->stats().idleBytes == 768U * 1024U);
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(0U), BudgetClock::now());
    const auto atFloor = engine->stats();
    assert(counts->reclaim == 2U);
    assert(atFloor.globalBudgetBytes == kMiB);
    assert(atFloor.idleBytes == 256U * 1024U);
    assert(atFloor.writableBytes == 768U * 1024U && atFloor.managedBytes == kMiB);
}

void adaptiveFloorAdmissionWithoutSampleOrCriticalPressure()
{
    auto engine = SharedArenaAccess::createSampledTestEngine(kMiB);
    GraphicsSharedBroker broker(*engine);
    const auto reclaims = std::make_shared<unsigned int>(0U);
    auto pressure = broker.setBudgetReclaimCallback({reclaims, [](void* context, const auto& event) noexcept {
        if (event.reclaimNeeded) ++*static_cast<unsigned int*>(context);
    }}).value();

    auto producer = engine->registerProducer({"floor admission"}).value();
    // No sample has ever been reconciled: the floor alone admits up to 1 MiB.
    assert(engine->stats().globalBudgetBytes == kMiB);
    auto heldA = producer.context().allocate(512U * 1024U, 64U).value();

    // A stale sample does not close floor admission.
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(2U * kMiB),
                                        BudgetClock::now() - std::chrono::seconds(4));
    assert(engine->stats().globalBudgetBytes == kMiB && *reclaims == 0U);
    auto heldB = producer.context().allocate(256U * 1024U, 64U).value();

    // Critical pressure does not close floor admission or reclaim at/below it.
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(2U * kMiB, MemoryPressure::Critical),
                                        BudgetClock::now());
    assert(engine->stats().globalBudgetBytes == kMiB && *reclaims == 0U);
    auto heldC = producer.context().allocate(128U * 1024U, 64U).value();
    // Growth above the floor still needs an admissible sample above the floor.
    assert(producer.context().allocate(512U * 1024U, 64U).error() == GraphicsFrameError::Capacity);

    // Idle backings at/below the floor survive Critical pressure and can be
    // regranted below the floor while it lasts.
    heldB = {};
    heldC = {};
    assert(engine->stats().idleBytes == 384U * 1024U);
    auto heldD = producer.context().allocate(128U * 1024U, 64U).value();

    // An unavailable sample behaves the same below the floor.
    SharedArenaAccess::sampleForTesting(*engine, {}, BudgetClock::now());
    assert(engine->stats().globalBudgetBytes == kMiB && *reclaims == 0U);
    assert(engine->stats().idleBytes == 256U * 1024U);
    auto heldE = producer.context().allocate(64U, 64U).value();
    // Reusing the idle backing keeps the total charge below the floor.
    auto heldF = producer.context().allocate(256U * 1024U, 64U).value();
    assert(engine->stats().managedBytes == 896U * 1024U + 64U);
    // A fresh commitment above the floor is refused without an admissible sample.
    assert(producer.context().allocate(512U * 1024U, 64U).error() == GraphicsFrameError::Capacity);
    assert(heldA.backing && heldD.backing && heldE.backing && heldF.backing);

    // Producer reservations up to the floor need no sample; reservations whose
    // irreducible sum crosses the floor do.
    {
        auto reservedEngine = SharedArenaAccess::createSampledTestEngine(kMiB);
        auto firstReserved = reservedEngine->registerProducer({"floor reserve", 512U * 1024U}).value();
        assert(firstReserved.isActive());
        assert(reservedEngine->registerProducer({"floor reserve over", 768U * 1024U}).error()
               == GraphicsFrameError::Capacity);
    }

    // A forced platform allocation failure at/below the floor is never
    // attributed to system headroom pressure.
    {
        auto diagnosticEngine = SharedArenaAccess::createSampledTestEngine(kMiB);
        auto diagnosticProducer = diagnosticEngine->registerProducer({"floor diagnostic"}).value();
        const auto arena = SharedArenaAccess::arenaOf(*diagnosticEngine).lock();
        const auto brokerId = SharedArenaAccess::registerBroker(arena);
        GraphicsResourceEvidence evidence;
        const auto call = [&] {
            graphics_backend_testing::ScopedAllocationFailure fault;
            return SharedArenaAccess::brokerAllocateShared(
                arena, brokerId, diagnosticProducer.id(), 64U * 1024U, 64U, 1U, 1U, {}, nullptr, &evidence);
        };
        assert(call().error() == GraphicsFrameError::Allocation);
        assert(evidence.cause == GraphicsResourceCause::InternalFailure);
        assert(diagnosticEngine->stats().managedBytes == 0U);
    }
}

void adaptiveReclaimTargetBoundsArenaTrim()
{
    // Warning keeps above-floor admission admissible (it only freezes sampled ceiling and
    // room growth), so a covering Warning sample whose frozen budget still covers the charge
    // raises no reclaim and trims nothing, however often the frozen ceiling drops toward the
    // charge. The reclaim target stays the effective budget B, not the floor.
    {
        auto engine = SharedArenaAccess::createSampledTestEngine(kMiB);
        GraphicsSharedBroker broker(*engine);
        const auto reclaims = std::make_shared<unsigned int>(0U);
        auto registration = broker.setBudgetReclaimCallback({reclaims, [](void* context, const auto& event) noexcept {
            if (event.reclaimNeeded) ++*static_cast<unsigned int*>(context);
        }}).value();
        auto producer = engine->registerProducer({"floor trim warning"}).value();
        const auto arena = SharedArenaAccess::arenaOf(*engine).lock();
        SharedArenaAccess::sampleForTesting(*engine, smallBudget(8U * kMiB), BudgetClock::now());
        auto held = producer.context().allocate(768U * 1024U, 64U).value();
        {
            auto idle256 = producer.context().allocate(256U * 1024U, 64U).value();
            idle256 = {};
        }
        {
            auto idle512 = producer.context().allocate(512U * 1024U, 64U).value();
            idle512 = {};
        }
        assert(engine->stats().managedBytes == 1536U * 1024U);
        assert(engine->stats().idleBytes == 768U * 1024U);
        // Normal, covering, open: the target is the effective budget and there is no excess.
        assert(SharedArenaAccess::reclaimTargetBytes(arena) == engine->stats().globalBudgetBytes);
        assert(SharedArenaAccess::reclaimExcessBytes(arena) == std::optional<std::size_t>{0U});

        const auto footprint = engine->stats().commitmentBytes;
        auto previousBudget = engine->stats().globalBudgetBytes;
        for (const std::size_t room : {4U * kMiB, 2U * kMiB, footprint})
        {
            SharedArenaAccess::sampleForTesting(*engine, smallBudget(room, MemoryPressure::Warning),
                                                BudgetClock::now());
            const auto stats = engine->stats();
            assert(*reclaims == 0U);
            assert(stats.managedBytes == 1536U * 1024U && stats.idleBytes == 768U * 1024U);
            assert(stats.writableBytes == 768U * 1024U && held.backing);
            // The frozen ceiling drops each sample but stays at or above the charge, and the
            // target follows it: no reclaim event and no trim at any step.
            assert(stats.globalBudgetBytes < previousBudget);
            assert(stats.globalBudgetBytes >= stats.managedBytes);
            assert(SharedArenaAccess::reclaimTargetBytes(arena)
                   == std::optional<std::size_t>{stats.globalBudgetBytes});
            assert(SharedArenaAccess::reclaimExcessBytes(arena) == std::optional<std::size_t>{0U});
            previousBudget = stats.globalBudgetBytes;
        }
        assert(previousBudget == 1536U * 1024U);
    }

    // A budget drop that leaves the charge above the new effective budget B and no longer
    // covers the footprint closes above-floor admission: the target is the floor and the
    // trim lands at (hence at or below) B, never below the floor.
    {
        auto engine = SharedArenaAccess::createSampledTestEngine(kMiB);
        auto producer = engine->registerProducer({"floor trim budget drop"}).value();
        const auto arena = SharedArenaAccess::arenaOf(*engine).lock();
        SharedArenaAccess::sampleForTesting(*engine, smallBudget(8U * kMiB), BudgetClock::now());
        auto held = producer.context().allocate(512U * 1024U, 64U).value();
        auto idleA = producer.context().allocate(256U * 1024U, 64U).value();
        auto idleB = producer.context().allocate(256U * 1024U, 64U).value();
        auto idleC = producer.context().allocate(256U * 1024U, 64U).value();
        auto idleD = producer.context().allocate(256U * 1024U, 64U).value();
        idleA = {};
        idleB = {};
        idleC = {};
        idleD = {};
        assert(engine->stats().managedBytes == 1536U * 1024U);
        assert(engine->stats().idleBytes == 1024U * 1024U);

        SharedArenaAccess::sampleForTesting(*engine, smallBudget(1400U * 1024U), BudgetClock::now());
        const auto stats = engine->stats();
        const auto budget = stats.globalBudgetBytes;
        assert(budget > kMiB && budget < 1536U * 1024U);
        assert(SharedArenaAccess::reclaimTargetBytes(arena) == std::optional<std::size_t>{kMiB});
        assert(stats.managedBytes == kMiB && stats.managedBytes <= budget);
        assert(stats.writableBytes == 512U * 1024U);
        assert(stats.idleBytes == stats.managedBytes - 512U * 1024U);
        assert(SharedArenaAccess::reclaimExcessBytes(arena) == std::optional<std::size_t>{0U});
        assert(held.backing);
    }
}

#if defined(_WIN32) || defined(__linux__)
void adaptiveBrokerRetireBoundedByLiveExcess()
{
    // Eight granted 256-byte backings charge 2048 above a 1024 floor. A Normal sample whose
    // room falls 512 bytes short of the footprint sets the raw ceiling to 1536 (the sample no
    // longer covers, so the target is the floor) while every backing is still granted, so
    // nothing trims. A covering Warning sample then freezes the ceiling at 1536: admission
    // stays open and covering but the charge exceeds B, so reclaim is raised only down to B.
    // Releasing every lease then retiring with allIdle frees only the 512 excess above B,
    // leaving the at-budget backings idle.
    auto engine = SharedArenaAccess::createSampledTestEngine(1024U);
    auto producer = engine->registerProducer({"floor broker retire"}).value();
    GraphicsSharedBroker broker(*engine);
    const std::size_t room8 = 8U * GraphicsEngineTest::memoryPageSize();
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(room8), BudgetClock::now());
    assert(broker.registerPeer(42U, 1U, producer, {{256U, 64U, 8U}}));
    std::vector<GraphicsWriterGrant> grants;
    for (unsigned int i = 0U; i < 8U; ++i)
        grants.push_back(broker.grantWriter(42U, 1U, 256U, 64U).value());
    assert(engine->stats().managedBytes == 2048U);
    const auto footprint = engine->stats().commitmentBytes;
    assert(footprint > 512U);

    SharedArenaAccess::sampleForTesting(*engine, smallBudget(footprint - 512U), BudgetClock::now());
    assert(engine->stats().globalBudgetBytes == 1536U);
    assert(broker.reclaimTargetBytes() == std::optional<std::size_t>{1024U});

    SharedArenaAccess::sampleForTesting(*engine, smallBudget(footprint, MemoryPressure::Warning),
                                        BudgetClock::now());
    assert(engine->stats().globalBudgetBytes == 1536U);
    assert(broker.reclaimTargetBytes() == std::optional<std::size_t>{1536U});
    assert(broker.reclaimExcessBytes() == 512U);
    // Granted backings are in use, so an allIdle retire frees nothing yet but stays pending.
    const auto inUse = broker.retireExcessBackings(42U, 1U, true).value();
    assert(inUse.retiredBackings == 0U && inUse.pendingExcess == 8U);

    for (const auto& grant : grants)
        assert(broker.releaseLease(grant.leaseId, grant.generation, 42U, 1U));
    assert(engine->stats().managedBytes == 2048U && engine->stats().idleBytes == 2048U);

    const auto retired = broker.retireExcessBackings(42U, 1U, true).value();
    assert(retired.retiredBackings == 2U && retired.retiredBytes == 512U && retired.pendingExcess == 0U);
    assert(engine->stats().managedBytes == 1536U && engine->stats().idleBytes == 1536U);
    assert(broker.classBackingCount(42U, 1U, 256U, 64U) == 6U);
    assert(broker.reclaimTargetBytes() == std::optional<std::size_t>{1536U});
    assert(broker.reclaimExcessBytes() == 0U);

    const auto again = broker.retireExcessBackings(42U, 1U, true).value();
    assert(again.retiredBackings == 0U && engine->stats().managedBytes == 1536U);

    // Settled at B: a further covering Warning sample reclaims nothing more.
    SharedArenaAccess::sampleForTesting(
        *engine, smallBudget(engine->stats().commitmentBytes, MemoryPressure::Warning), BudgetClock::now());
    assert(broker.reclaimTargetBytes() == std::optional<std::size_t>{1536U});
    assert(broker.reclaimExcessBytes() == 0U);
    assert(broker.classBackingCount(42U, 1U, 256U, 64U) == 6U);
    assert(engine->stats().managedBytes == 1536U);
}
#endif

void adaptiveSupportMatchesSharedProvisioning()
{
    using Support = GraphicsEngine::AdaptiveSupport;
    const auto support = GraphicsEngine::adaptiveSupport();
    assert(support == GraphicsEngine::adaptiveSupport());
#if defined(_WIN32)
    assert(support == Support::Supported);
#elif defined(__APPLE__)
    assert(support == Support::Unsupported);
#else
    assert(support == Support::Unvalidated);
#endif

    // The query must agree with what the adaptive shared path actually does: the platform that reports
    // Unsupported fails closed, and one that reports Supported provisions.
    auto engine = SharedArenaAccess::createSampledTestEngine();
    auto producer = engine->registerProducer({"adaptive support"}).value();
    auto arena = SharedArenaAccess::arenaOf(*engine).lock();
    const auto broker = SharedArenaAccess::registerBroker(arena);
    SharedArenaAccess::sampleForTesting(*engine, smallBudget(2U * kMiB), BudgetClock::now());
    auto grant = SharedArenaAccess::brokerAllocateShared(arena, broker, producer.id(), kMiB, 64U, 1U, 1U, {});
    if (support == Support::Unsupported)
    {
        assert(grant.error() == GraphicsFrameError::Allocation);
    }
    else if (support == Support::Supported)
    {
        assert(grant);
    }
    // Unvalidated promises nothing about the platform, so the grant is not asserted either way.
}

void adaptiveSharedBackingCommitment()
{
    auto engine = SharedArenaAccess::createSampledTestEngine();
    auto producer = engine->registerProducer({"adaptive shared"}).value();
    auto arena = SharedArenaAccess::arenaOf(*engine).lock();
    const auto broker = SharedArenaAccess::registerBroker(arena);
    const auto producerId = producer.id();
    const auto good = smallBudget(2U * kMiB);
    SharedArenaAccess::sampleForTesting(*engine, good, BudgetClock::now());
    auto grant = SharedArenaAccess::brokerAllocateShared(arena, broker, producerId, kMiB, 64U, 1U, 1U, {});
#if defined(__APPLE__)
    // The adaptive path may not hand off a sparse macOS shared-memory object.
    assert(grant.error() == GraphicsFrameError::Allocation);
    assert(engine->stats().managedBytes == 0U && engine->stats().mappedRegions == 0U);
#else
    assert(grant);
    auto idle = SharedArenaAccess::brokerUpdatePin(
        arena, broker, 1U, 2U, false, false, false, std::move(grant.value().allocationRef));
    assert(idle.outcome == graphics_backend_detail::BrokerPinOutcome::Idle);
    assert(engine->stats().idleBytes == kMiB);

    // Retire into a deferred batch. Logical charge disappears before the mapping closes.
    auto retired = SharedArenaAccess::brokerUpdatePin(arena, broker, 1U, 3U, false, false, true, {});
    assert(retired.outcome == graphics_backend_detail::BrokerPinOutcome::Freed && !retired.events.empty());
    assert(engine->stats().managedBytes == 0U);
    assert(engine->stats().destructionPendingBytes > kMiB);
    auto batch = std::move(retired.events);
    const auto tight = smallBudget(1536U * 1024U);
    SharedArenaAccess::sampleForTesting(*engine, tight, BudgetClock::now());
    assert(producer.context().allocate(kMiB, 64U).error() == GraphicsFrameError::Capacity);
    batch.clear();
    batch.clear();
    assert(engine->stats().destructionPendingBytes == 0U);
    assert(producer.context().allocate(kMiB, 64U).error() == GraphicsFrameError::Capacity);
    SharedArenaAccess::sampleForTesting(*engine, tight, BudgetClock::now());
    assert(producer.context().allocate(kMiB, 64U));
#endif
}

#if defined(_WIN32) || defined(__linux__)
void adaptiveDeniedRegrantStopsAtTheIdleCandidate()
{
    constexpr std::size_t reserve = kMiB;
    constexpr std::size_t payload = 384U * 1024U;
    auto engine = SharedArenaAccess::createSampledTestEngine();
    auto producer = engine->registerProducer({"lazy idle"}).value();
    GraphicsSharedBroker broker(*engine);
    const auto reclamations = std::make_shared<unsigned int>(0U);
    auto reclaim = broker.setReclaimNeededCallback({reclamations, [](void* context, GraphicsReclaimRequest) noexcept {
        ++*static_cast<unsigned int*>(context);
    }}).value();

    const auto sample = smallBudget(2U * kMiB);
    SharedArenaAccess::sampleForTesting(*engine, sample, BudgetClock::now());
    auto reserved = engine->registerProducer({"reservation owner", reserve}).value();
    assert(broker.registerPeer(42U, 1U, producer, {{payload, 64U, 1U}}));
    const auto initial = broker.grantWriter(42U, 1U, payload, 64U).value();
    assert(broker.releaseLease(initial.leaseId, initial.generation, 42U, 1U));
    assert(engine->stats().idleBytes == payload);

    // Use the real monotonic freshness boundary. Idle still exists before the next sampler turn.
    std::this_thread::sleep_for(graphics_backend_detail::kBudgetSampleLifetime);
    assert(broker.grantWriter(42U, 1U, payload, 64U).error() == GraphicsLeaseError::Capacity);
    assert(*reclamations == 0U && engine->stats().idleBytes == payload);

    SharedArenaAccess::sampleForTesting(*engine, smallBudget(1280U * 1024U), BudgetClock::now());
    const auto shrunk = engine->stats();
    assert(shrunk.globalBudgetBytes >= reserve && shrunk.globalBudgetBytes < reserve + payload);
    assert(broker.grantWriter(42U, 1U, payload, 64U).error() == GraphicsLeaseError::Capacity);
    assert(*reclamations == 0U && engine->stats().idleBytes == payload);

    SharedArenaAccess::sampleForTesting(*engine, sample, BudgetClock::now());
    const auto recovered = broker.grantWriter(42U, 1U, payload, 64U).value();
    assert(recovered.allocationId == initial.allocationId && recovered.generation == initial.generation + 1U);
    assert(broker.releaseLease(recovered.leaseId, recovered.generation, 42U, 1U));
}
#endif

#if defined(__linux__)
void adaptiveBackingStoreExhaustion()
{
    // Run only in a disposable mount namespace with a small tmpfs at /dev/shm.
    if (!std::getenv("GRAPHICSENGINE_TEST_ISOLATED_SHM")) return;
    struct statvfs filesystem {};
    assert(statvfs("/dev/shm", &filesystem) == 0);
    const auto extent = filesystem.f_bavail * static_cast<std::uint64_t>(filesystem.f_frsize);
    assert(extent >= 4U * kMiB && extent <= 64U * kMiB);
    Ipc::SharedRegion::CreateFailure failure;
    auto filler = Ipc::SharedRegion::createCommitted(static_cast<std::ptrdiff_t>(extent - kMiB), failure);
    assert(filler);
    auto engine = SharedArenaAccess::createSampledTestEngine();
    auto producer = engine->registerProducer({"isolated backing store"}).value();
    GraphicsSharedBroker broker(*engine);
    constexpr std::size_t payloadBytes = 2U * kMiB;
    constexpr GraphicsPeerId peerId = 42U;
    const auto epoch = broker.allocateEpoch().value();
    assert(broker.registerPeer(peerId, epoch, producer, {{payloadBytes, 64U, 1U}}));
    const auto reclamations = std::make_shared<unsigned int>(0U);
    auto reclaim = broker.setReclaimNeededCallback({reclamations, [](void* context, GraphicsReclaimRequest) noexcept {
        ++*static_cast<unsigned int*>(context);
    }}).value();

    const auto good = smallBudget(8U * kMiB);
    SharedArenaAccess::sampleForTesting(*engine, good, BudgetClock::now());
    assert(broker.grantWriter(peerId, epoch, payloadBytes, 64U).error() == GraphicsLeaseError::BackingStoreCapacity);
    assert(*reclamations == 0U);
    assert(engine->stats().managedBytes == 0U && engine->stats().mappedRegions == 0U);

    filler.reset();
    SharedArenaAccess::sampleForTesting(*engine, good, BudgetClock::now());
    const auto grant = broker.grantWriter(peerId, epoch, payloadBytes, 64U).value();
    auto descriptor = broker.exportWritableDescriptor(grant.leaseId, grant.generation, peerId, epoch).value();
    assert(descriptor.valid());
    const auto child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        alarm(5);
        auto peer = Ipc::SharedRegion::open(std::move(descriptor), static_cast<std::ptrdiff_t>(grant.mappedBytes), true);
        if (!peer) _exit(2);
        auto* payload = static_cast<volatile std::uint8_t*>(peer->data()) + grant.payloadOffset;
        for (std::size_t offset = 0; offset < payloadBytes; ++offset) payload[offset] = 37U;
        _exit(payload[payloadBytes - 1U] == 37U ? 0 : 3);
    }
    int status = 0;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    descriptor = {};

    // Retiring the issued writer must leave neither payload nor region charges.
    assert(broker.releaseLease(grant.leaseId, grant.generation, peerId, epoch));
    producer = {};
    assert(engine->stats().managedBytes == 0U && engine->stats().mappedRegions == 0U);
}
#endif

void adaptiveNativeSamplerSmoke()
{
    if (!std::getenv("GRAPHICSENGINE_TEST_NATIVE_BUDGET")) return;
    GraphicsEngine engine(GraphicsEngine::Config::adaptive(4096U));
    auto producer = engine.registerProducer({"native sampler"}).value();
    const auto deadline = BudgetClock::now() + graphics_test::hangLimit;
    auto ceiling = SharedArenaAccess::nativeBudgetForTesting(engine);
    while (!ceiling && BudgetClock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        ceiling = SharedArenaAccess::nativeBudgetForTesting(engine);
    }
    assert(ceiling.has_value());

    auto grant = producer.context().allocate(kMiB, 64U);
    const auto after = SharedArenaAccess::nativeBudgetForTesting(engine);
    std::printf("Native adaptive ceiling: %zu bytes. Heap grant: %s.\n",
                *ceiling, grant ? "accepted" : "refused");
    std::fflush(stdout);
    if (grant)
    {
        assert(engine.stats().commitmentBytes > kMiB);
    }
    else
    {
        assert(grant.error() == GraphicsFrameError::Capacity);
        // A live commit/physical sample can legitimately block or shrink. Require
        // a positive grant only when neither observation constrained the request.
        assert(*ceiling < 2U * kMiB || !after || *after < 2U * kMiB);
        assert(engine.stats().managedBytes == 0U && engine.stats().commitmentBytes == 0U);
    }
    grant = GraphicsFrameError::None;
    engine.beginShutdown();
    assert(producer.context().allocate(64U, 64U).error() == GraphicsFrameError::Disconnected);
}

void localWorksWithNoEngine()
{
    GraphicsFrameAssembler builder;
    builder.addImage("local-img", makeMonoImage(builder, 4, 4, 19U));
    auto frameResult = std::move(builder).publish();
    assert(frameResult);
    const GraphicsFrame frame = std::move(frameResult).value();
    assert(frame.isValid());
    assert(frame.images()[0].payload.pixels.allocation()->origin() == GraphicsAllocationOrigin::LocalHeap);
    assert(frame.images()[0].payload.pixels[0] == 19U);
    const auto accounting = GraphicsFrameAccounting::measure(frame);
    assert(accounting.valid && accounting.allocations == 1U && accounting.backingBytes == 16U);
}

void managedConstructionWithNoFallback()
{
    GraphicsEngine engine({1024U});
    auto producerRes = engine.registerProducer({"cam", 128U, 512U});
    assert(producerRes);
    GraphicsProducer producer = std::move(producerRes).value();
    assert(producer.isActive() && producer.id() != 0U && producer.name() == "cam");

    auto owner = std::make_shared<BorrowedOwner>();
    owner->samples.assign(16U, 2.5F);
    std::vector<std::uint16_t> vec(32U, 7U);
    vec.reserve(64U);

    {
        GraphicsFrameAssembler builder(producer.context());
        auto reserved = builder.reserve<std::uint8_t>(128U);
        assert(reserved);
        std::fill(reserved.value().begin(), reserved.value().end(), 33U);
        auto reservedSpan = builder.seal(std::move(reserved).value());
        assert(reservedSpan.allocation()->origin() == GraphicsAllocationOrigin::Managed);
        assert(dynamic_cast<const GraphicsSharedAllocation*>(reservedSpan.allocation().get()) == nullptr);
        assert(engine.stats().mappedBytes == 0U);
        assert(engine.stats().mappedIdleBytes == 0U);
        assert(engine.stats().mappedRegions == 0U);

        const std::uint8_t srcCopy[32] = {9U};
        auto copied = builder.copy(srcCopy, 32U);
        assert(copied);
        assert(copied.value().allocation()->origin() == GraphicsAllocationOrigin::Managed);

        auto adopted = builder.adopt(std::move(vec));
        assert(adopted);
        assert(adopted.value().allocation()->origin() == GraphicsAllocationOrigin::Adopted);

        auto borrowedBacking = makeGraphicsExternalBacking(
            owner, reinterpret_cast<const std::byte*>(owner->samples.data()),
            owner->samples.size() * sizeof(float), alignof(float)).value();
        auto borrowed = builder.borrow<float>(borrowedBacking, 0U, owner->samples.size());
        assert(borrowed);
        assert(borrowed.value().allocation()->origin() == GraphicsAllocationOrigin::Borrowed);

        // Managed contexts reject span-only Immutable claims, while Mutable borrow still copies.
        assert(builder.borrow(owner, owner->samples.data(), owner->samples.size(), GraphicsBorrow::Immutable).error()
               == GraphicsFrameError::InvalidInput);
        auto mutableCopy = builder.borrow(owner, owner->samples.data(), 4U, GraphicsBorrow::Mutable);
        assert(mutableCopy);
        assert(mutableCopy.value().allocation()->origin() == GraphicsAllocationOrigin::Managed);
        assert(mutableCopy.value().data() != owner->samples.data());

        // No fallback to LocalHeap when producer maxBytes (512) would be exceeded.
        // Currently used: 128 + 32 + 128 (vec capacity 64*2) + 64 (16*4) + 16 (4*4 mutableCopy) = 368.
        auto overBudget = builder.reserve<std::uint8_t>(200U);
        assert(!overBudget);
        assert(overBudget.error() == GraphicsFrameError::Capacity);
        auto adoptOver = builder.adopt(std::vector<std::uint8_t>(200U, 1U));
        assert(!adoptOver);
        assert(adoptOver.error() == GraphicsFrameError::Capacity);

        GraphicsImage img;
        img.pixels = reservedSpan;
        img.width = 16;
        img.height = 8;
        img.stride = 16;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        RangeFrame rng;
        rng.width = 4;
        rng.height = 4;
        GraphicsResourceSamples rangeSamples(builder, "rng", {}, 4, 4);
        rangeSamples.add(borrowed.value(), GraphicsChannelRole::CoordinateC, rng.z.samples);
        builder.addImage("img", img).addRange("rng", std::move(rng));
        auto frame = std::move(builder).publish();
        assert(frame && frame.value().isValid());
    }

    // Disconnected context does not fall back to LocalHeap.
    engine.beginShutdown();
    GraphicsFrameAssembler afterShutdown(producer.context());
    auto refused = afterShutdown.reserve<std::uint8_t>(16U);
    assert(!refused && refused.error() == GraphicsFrameError::Disconnected);
}

void eachTypedError()
{
    GraphicsEngine engine({1000U});

    // InvalidInput on producer registration
    assert(engine.registerProducer({"", 0U, 100U}).error() == GraphicsFrameError::InvalidInput);
    assert(engine.registerProducer({"bad", 200U, 100U}).error() == GraphicsFrameError::InvalidInput);
    assert(engine.registerProducer({"zero", 0U, 0U}).error() == GraphicsFrameError::InvalidInput);

    // Capacity on reserved sum exceeding globalBudgetBytes
    auto p1 = engine.registerProducer({"p1", 600U, 800U});
    assert(p1);
    assert(engine.registerProducer({"p2", 500U, 800U}).error() == GraphicsFrameError::Capacity);

    GraphicsProducer producer = std::move(p1).value();
    GraphicsFrameAssembler builder(producer.context());

    // InvalidInput on allocation requests
    assert(producer.context().allocate(0U, 8U).error() == GraphicsFrameError::InvalidInput);
    assert(producer.context().allocate(64U, 3U).error() == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<std::uint8_t>(0U).error() == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<float>(1U, 2U).error() == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<float>((std::numeric_limits<std::size_t>::max)()).error() == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<std::uint8_t>((std::numeric_limits<std::size_t>::max)() - 8U).error()
           == GraphicsFrameError::InvalidInput);

    // Capacity on producer maxBytes and globalBudgetBytes
    assert(builder.reserve<std::uint8_t>(900U).error() == GraphicsFrameError::Capacity);
    std::vector<std::uint8_t> untouched(900U, 42U);
    auto adoptFailed = builder.adopt(std::move(untouched));
    assert(adoptFailed.error() == GraphicsFrameError::Capacity);
    assert(untouched.size() == 900U); // Failed admission does not consume the caller's vector.

    auto owner = std::make_shared<BorrowedOwner>();
    owner->samples.assign(250U, 1.0F); // 1000 bytes > maxBytes 800
    assert(builder.borrow(owner, owner->samples.data(), owner->samples.size(), GraphicsBorrow::Immutable).error()
           == GraphicsFrameError::InvalidInput);
    auto overBacking = makeGraphicsExternalBacking(
        owner, reinterpret_cast<const std::byte*>(owner->samples.data()),
        owner->samples.size() * sizeof(float), alignof(float)).value();
    assert(builder.borrow<float>(overBacking, 0U, owner->samples.size()).error()
           == GraphicsFrameError::Capacity);

    auto smallBacking = makeGraphicsExternalBacking(
        owner, reinterpret_cast<const std::byte*>(owner->samples.data()),
        16U * sizeof(float), alignof(float)).value();

    // Allocation error (simulated OS refusal) leaves accounting clean
    {
        graphics_backend_testing::ScopedAllocationFailure failAlloc;
        assert(builder.reserve<std::uint8_t>(128U).error() == GraphicsFrameError::Allocation);
        assert(builder.copy(untouched.data(), 128U).error() == GraphicsFrameError::Allocation);
        assert(builder.adopt(std::vector<std::uint8_t>(64U, 1U)).error() == GraphicsFrameError::Allocation);
        assert(builder.borrow<float>(smallBacking, 0U, 16U).error() == GraphicsFrameError::Allocation);
    }
    assert(engine.stats().managedBytes == 0U);

    // Disconnected error after beginShutdown
    engine.beginShutdown();
    assert(engine.registerProducer({"late", 0U, 100U}).error() == GraphicsFrameError::Disconnected);
    assert(builder.reserve<std::uint8_t>(64U).error() == GraphicsFrameError::Disconnected);
    assert(builder.adopt(std::vector<std::uint8_t>(16U, 1U)).error() == GraphicsFrameError::Disconnected);
    assert(builder.borrow<float>(smallBacking, 0U, 16U).error() == GraphicsFrameError::Disconnected);
    assert(producer.context().allocate(64U, 8U).error() == GraphicsFrameError::Disconnected);
}

void producerBudgetIsolationAndTrimming()
{
    GraphicsEngine engine({1000U});
    auto pA = engine.registerProducer({"A", 400U, 800U}).value();
    auto pB = engine.registerProducer({"B", 400U, 800U}).value();

    // B cannot consume A's unfulfilled 400-byte reservation.
    {
        GraphicsFrameAssembler bB(pB.context());
        assert(bB.reserve<std::uint8_t>(700U).error() == GraphicsFrameError::Capacity);
    }

    // A allocates two 300-byte blocks (600 > reserved 400), publishes, and releases to idle.
    {
        GraphicsFrameAssembler bA(pA.context());
        auto r1 = bA.reserve<std::uint8_t>(300U).value();
        auto r2 = bA.reserve<std::uint8_t>(300U).value();
        GraphicsImage i1;
        i1.pixels = bA.seal(std::move(r1));
        i1.width = 300; i1.height = 1; i1.stride = 300; i1.pixelFormat = GraphicsImagePixelFormat::Mono8;
        GraphicsImage i2;
        i2.pixels = bA.seal(std::move(r2));
        i2.width = 300; i2.height = 1; i2.stride = 300; i2.pixelFormat = GraphicsImagePixelFormat::Mono8;
        bA.addImage("i1", i1).addImage("i2", i2);
        auto frame = std::move(bA).publish().value();
        assert(engine.stats().publishedBytes == 600U);
    }
    assert(engine.stats().idleBytes == 600U);

    // B requests 600 bytes: trims one of A's 300-byte blocks above A's 400 reservation,
    // leaving A with its reserved 300-byte idle block untouched.
    GraphicsFrame bFrame;
    {
        GraphicsFrameAssembler bB(pB.context());
        bB.addImage("b", makeMonoImage(bB, 600, 1, 5U));
        bFrame = std::move(bB).publish().value();
    }
    {
        const auto s = engine.stats();
        assert(s.publishedBytes == 600U);
        assert(s.idleBytes == 300U);
        assert(s.managedBytes == 900U);
        assert(s.producers.size() == 2U);
        assert(s.producers[0].idleBytes == 300U);
        assert(s.producers[1].publishedBytes == 600U);
    }

    // B cannot steal A's remaining 300-byte idle block (within A's 400 reservedBytes).
    {
        GraphicsFrameAssembler bB(pB.context());
        assert(bB.reserve<std::uint8_t>(200U).error() == GraphicsFrameError::Capacity);
    }
    assert(engine.stats().idleBytes == 300U);

    // Dropping B's frame puts 600 into B's idle pool; B can trim its own 600-byte block to allocate 700
    // (exceeding B's maxBytes=800 without trimming) while A keeps its 300-byte reserved block.
    bFrame = {};
    assert(engine.stats().idleBytes == 900U);
    {
        GraphicsFrameAssembler bB(pB.context());
        assert(bB.reserve<std::uint8_t>(700U).error() == GraphicsFrameError::Capacity); // 300 (A's floor=400) + 700 > 1000
        assert(bB.reserve<std::uint8_t>(600U)); // Reuses or trims own 600
    }

    // Releasing producer A frees its idle blocks and reserved headroom so B can grow up to 800.
    pA = GraphicsProducer{};
    assert(engine.stats().activeProducers == 1U);
    assert(engine.stats().idleBytes == 600U);
    {
        GraphicsFrameAssembler bB(pB.context());
        bB.addImage("b800", makeMonoImage(bB, 800, 1, 9U));
        auto f = std::move(bB).publish();
        assert(f);
        assert(engine.stats().publishedBytes == 800U);
        assert(engine.stats().idleBytes == 0U);
    }
}

void disjointAndOverlappingSpansCountedOnce()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"span-share", 0U, 1024U}).value();

    GraphicsFrameAssembler builder(producer.context());
    auto region = builder.reserve<std::uint8_t>(128U, 16U).value();
    std::iota(region.begin(), region.end(), std::uint8_t{0});
    auto block = builder.seal(std::move(region));

    auto s1 = GraphicsFrameAssembler::slice<float>(block, 0U, 16U).value();  // [0, 64)
    auto s2 = GraphicsFrameAssembler::slice<float>(block, 64U, 16U).value(); // [64, 128) disjoint
    auto s3 = GraphicsFrameAssembler::slice<float>(block, 32U, 16U).value(); // [32, 96) overlapping

    RangeFrame range;
    range.width = 4;
    range.height = 4;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    GraphicsResourceSamples samples(builder, "rng", {}, 4, 4);
    samples.add(s1, GraphicsChannelRole::CoordinateC, range.z.samples);
    samples.add(s2, GraphicsChannelRole::CoordinateA, range.x.samples);
    samples.add(s3, GraphicsChannelRole::CoordinateB, range.y.samples);
    builder.addRange("rng", std::move(range));
    const GraphicsFrame frame = std::move(builder).publish().value();

    const GraphicsEngineStats stats = engine.stats();
    assert(stats.publishedBytes == 128U);
    assert(stats.managedBytes == 128U);

    const auto report = GraphicsFrameAccounting::measure(frame);
    assert(report.valid);
    assert(report.allocations == 1U);
    assert(report.backingBytes == 128U);
    assert(report.logicalBytes == 3U * 64U);
}

void multipleAllocationsInOneFrame()
{
    GraphicsEngine engine({2048U});
    auto producer = engine.registerProducer({"multi", 0U, 2048U}).value();

    auto owner = std::make_shared<BorrowedOwner>();
    owner->samples.assign(16U, 3.0F); // 64 bytes backing, 48 bytes borrowed
    auto borrowedBacking = makeGraphicsExternalBacking(
        owner, reinterpret_cast<const std::byte*>(owner->samples.data()),
        owner->samples.size() * sizeof(float), alignof(float)).value();
    std::vector<std::uint16_t> adoptedVec(12U, 4U);
    adoptedVec.reserve(20U); // 40 bytes capacity
    const std::uint8_t src[32] = {1U};

    GraphicsFrame frame;
    {
        GraphicsFrameAssembler builder(producer.context());
        auto r1 = builder.reserve<std::uint8_t>(64U).value();
        std::fill(r1.begin(), r1.end(), 11U);
        GraphicsImage img;
        img.pixels = builder.seal(std::move(r1));
        img.width = 8; img.height = 8; img.stride = 8; img.pixelFormat = GraphicsImagePixelFormat::Mono8;

        auto copiedSpan = builder.copy(src, 32U).value();
        GraphicsImage img2;
        img2.pixels = copiedSpan;
        img2.width = 32; img2.height = 1; img2.stride = 32; img2.pixelFormat = GraphicsImagePixelFormat::Mono8;

        auto adoptedSpan = builder.adopt(std::move(adoptedVec)).value();
        auto borrowedSpan = builder.borrow<float>(borrowedBacking, 0U, 12U).value();
        auto borrowedSlice = builder.borrow<float>(borrowedBacking, 16U, 12U).value();
        assert(borrowedSpan.allocation() == borrowedSlice.allocation());

        RangeFrame range;
        range.width = 4; range.height = 3;
        GraphicsResourceSamples rangeSamples(builder, "r1", {}, 4, 3);
        rangeSamples.add(borrowedSpan, GraphicsChannelRole::CoordinateC, range.z.samples);
        rangeSamples.add(borrowedSlice, GraphicsChannelRole::Intensity, range.intensity.samples);
        rangeSamples.add(adoptedSpan.subspan(0U, 12U), GraphicsChannelRole::Confidence, range.confidence.samples);

        builder.addImage("i1", img).addImage("i2", img2).addRange("r1", std::move(range));

        const auto prePublish = engine.stats();
        assert(prePublish.writableBytes == 64U + 32U);
        assert(prePublish.publishedBytes == 0U);
        assert(prePublish.adoptedBytes == 40U);
        assert(prePublish.borrowedBytes == 64U);
        assert(prePublish.managedBytes == 200U);

        frame = std::move(builder).publish().value();
    }

    const auto postPublish = engine.stats();
    assert(postPublish.writableBytes == 0U);
    assert(postPublish.publishedBytes == 96U);
    assert(postPublish.adoptedBytes == 40U);
    assert(postPublish.borrowedBytes == 64U);
    assert(postPublish.managedBytes == 200U);

    const auto accounting = GraphicsFrameAccounting::measure(frame);
    assert(accounting.valid && accounting.allocations == 4U && accounting.backingBytes == 200U);

    borrowedBacking = {};
    frame = {};
    const auto afterDrop = engine.stats();
    assert(afterDrop.publishedBytes == 0U);
    assert(afterDrop.idleBytes == 96U);
    assert(afterDrop.adoptedBytes == 0U);
    assert(afterDrop.borrowedBytes == 0U);
    assert(afterDrop.managedBytes == 96U);
}

void poolReuseWithGenerationChange()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"pool", 0U, 4096U}).value();

    const std::byte* firstBase = nullptr;
    const GraphicsAllocation* firstAllocAddr = nullptr;

    {
        GraphicsFrameAssembler builder(producer.context());
        auto region = builder.reserve<std::uint8_t>(100U, 16U).value();
        auto span = builder.seal(std::move(region));
        firstAllocAddr = span.allocation().get();
        firstBase = span.allocation()->base();
        assert(span.allocation()->generation() == 1U);
        assert(span.allocation()->capacity() == 100U);
        GraphicsImage img;
        img.pixels = span; img.width = 100; img.height = 1; img.stride = 100;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("img", img);
        auto f = std::move(builder).publish().value();
        assert(engine.stats().publishedBytes == 100U);
    }
    assert(engine.stats().idleBytes == 100U);

    // Exact size regrant increments generation.
    {
        GraphicsFrameAssembler builder(producer.context());
        auto region = builder.reserve<std::uint8_t>(100U, 16U).value();
        auto span = builder.seal(std::move(region));
        assert(span.allocation().get() == firstAllocAddr);
        assert(span.allocation()->base() == firstBase);
        assert(span.allocation()->generation() == 2U);
        assert(engine.stats().idleBytes == 0U);
        assert(engine.stats().writableBytes == 100U);
        GraphicsImage img;
        img.pixels = span; img.width = 100; img.height = 1; img.stride = 100;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("img", img);
        auto f = std::move(builder).publish().value();
    }

    // 80 <= 100 <= 1.25 * 80 (= 100): reuses the 100-byte block.
    {
        GraphicsFrameAssembler builder(producer.context());
        auto region = builder.reserve<std::uint8_t>(80U, 16U).value();
        auto span = builder.seal(std::move(region));
        assert(span.allocation().get() == firstAllocAddr);
        assert(span.allocation()->base() == firstBase);
        assert(span.allocation()->generation() == 3U);
        assert(span.allocation()->capacity() == 100U);
        assert(span.sizeBytes() == 80U);
        GraphicsImage img;
        img.pixels = span; img.width = 80; img.height = 1; img.stride = 80;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("img", img);
        auto f = std::move(builder).publish().value();
    }

    // 100 > 1.25 * 79 (= 98.75): allocates a fresh 79-byte block; 100-byte block stays idle.
    {
        GraphicsFrameAssembler builder(producer.context());
        auto region = builder.reserve<std::uint8_t>(79U, 16U).value();
        auto span = builder.seal(std::move(region));
        assert(span.allocation()->generation() == 1U);
        assert(span.allocation()->capacity() == 79U);
        assert(engine.stats().idleBytes == 100U);
        assert(engine.stats().writableBytes == 79U);
        GraphicsImage img;
        img.pixels = span; img.width = 79; img.height = 1; img.stride = 79;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("img", img);
        auto f = std::move(builder).publish().value();
    }
    assert(engine.stats().idleBytes == 179U);

    // Higher alignment requirement never reuses an insufficiently aligned idle block.
    {
        GraphicsFrameAssembler builder(producer.context());
        auto region = builder.reserve<std::uint8_t>(80U, 256U).value();
        assert(reinterpret_cast<std::uintptr_t>(region.data()) % 256U == 0U);
    }
}

void retiredIdleBlocksCounted()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"retire", 0U, 1024U}).value();

    {
        GraphicsFrameAssembler builder(producer.context());
        builder.addImage("i", makeMonoImage(builder, 16, 16, 3U));
        auto f = std::move(builder).publish().value();
        assert(engine.stats().publishedBytes == 256U);
        assert(engine.stats().idleBytes == 0U);
    }

    const auto s = engine.stats();
    assert(s.publishedBytes == 0U);
    assert(s.idleBytes == 256U);
    assert(s.managedBytes == 256U);
    assert(s.producers.size() == 1U);
    assert(s.producers[0].idleBytes == 256U);
    assert(s.producers[0].managedBytes == 256U);
}

void sharedFramesAcrossTwoViewers()
{
    GraphicsEngine engine({2048U});
    auto producerA = engine.registerProducer({"camA", 0U, 1024U}).value();
    auto producerB = engine.registerProducer({"camB", 0U, 1024U}).value();

    auto viewer1 = engine.attachViewer({"Primary"});
    auto viewer2 = engine.attachViewer({"Secondary"});
    assert(viewer1 && viewer2);
    assert(viewer1.id() != 0U && viewer2.id() != 0U && viewer1.id() != viewer2.id());
    assert(viewer1.name() == "Primary" && viewer2.name() == "Secondary");
    assert(engine.stats().attachedViewers == 2U);

    GraphicsFrame frameA;
    {
        GraphicsFrameAssembler bA(producerA.context());
        bA.addImage("img", makeMonoImage(bA, 16, 16, 7U));
        frameA = std::move(bA).publish().value();
    }

    // Two viewers retain handles to frameA, plus producerB revises it sharing A's image span.
    GraphicsFrame viewer1Handle = frameA;
    GraphicsFrame viewer2Handle = frameA;
    GraphicsFrame revisedByB;
    {
        GraphicsFrameAssembler bB(producerB.context());
        bB.revise(frameA);
        addRangeWithZ(bB, "rng", 4, 4, 1.5F); // +64 bytes on producerB
        revisedByB = std::move(bB).publish().value();
    }

    const auto s = engine.stats();
    assert(s.publishedBytes == 256U + 64U);
    assert(s.managedBytes == 320U);
    assert(s.producers.size() == 2U);
    assert(s.producers[0].publishedBytes == 256U); // Attribution stays on A.
    assert(s.producers[1].publishedBytes == 64U);

    const auto report = GraphicsFrameAccounting::measure({&viewer1Handle, &viewer2Handle, &revisedByB});
    assert(report.valid && report.allocations == 2U && report.backingBytes == 320U);

    viewer1.detach();
    assert(!viewer1.isAttached());
    assert(viewer2.isAttached());
    assert(engine.stats().attachedViewers == 1U);
}

void abortedBuilderReturnsBlocks()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"abort", 0U, 1024U}).value();

    auto owner = std::make_shared<BorrowedOwner>();
    owner->samples.assign(8U, 4.0F);
    std::weak_ptr<BorrowedOwner> ownerWatch = owner;
    auto borrowedBacking = makeGraphicsExternalBacking(
        owner, reinterpret_cast<const std::byte*>(owner->samples.data()),
        owner->samples.size() * sizeof(float), alignof(float)).value();

    {
        GraphicsFrameAssembler builder(producer.context());
        auto r1 = builder.reserve<std::uint8_t>(128U).value();
        auto s1 = builder.seal(std::move(r1));
        auto openRegion = builder.reserve<std::uint8_t>(64U).value();
        auto adopted = builder.adopt(std::vector<std::uint8_t>(32U, 1U)).value();
        auto borrowed = builder.borrow<float>(borrowedBacking, 0U, owner->samples.size()).value();
        owner.reset();
        borrowedBacking = {};
        assert(!ownerWatch.expired());

        RangeFrame rng;
        rng.width = 4; rng.height = 2;
        GraphicsResourceSamples rangeSamples(builder, "r", {}, 4, 2);
        rangeSamples.add(borrowed, GraphicsChannelRole::CoordinateC, rng.z.samples);
        builder.addRange("r", std::move(rng));

        const auto mid = engine.stats();
        assert(mid.writableBytes == 192U);
        assert(mid.adoptedBytes == 32U);
        assert(mid.borrowedBytes == 32U);
        assert(mid.idleBytes == 0U);
    }

    assert(ownerWatch.expired());
    const auto afterAbort = engine.stats();
    assert(afterAbort.writableBytes == 0U);
    assert(afterAbort.publishedBytes == 0U);
    assert(afterAbort.adoptedBytes == 0U);
    assert(afterAbort.borrowedBytes == 0U);
    assert(afterAbort.idleBytes == 192U);
    assert(afterAbort.managedBytes == 192U);
}

void shutdownWithRetainedFrameAndLateRelease()
{
    GraphicsFrame retained;
    GraphicsProducer lingeringProducer;
    GraphicsViewerRegistration lingeringViewer;

    auto owner = std::make_shared<BorrowedOwner>();
    owner->samples.assign(16U, 6.25F);
    std::weak_ptr<BorrowedOwner> ownerWatch = owner;
    auto borrowedBacking = makeGraphicsExternalBacking(
        owner, reinterpret_cast<const std::byte*>(owner->samples.data()),
        owner->samples.size() * sizeof(float), alignof(float)).value();

    {
        GraphicsEngine engine({2048U});
        lingeringProducer = engine.registerProducer({"retained", 0U, 2048U}).value();
        lingeringViewer = engine.attachViewer({"Lingering"});
        assert(lingeringViewer.isAttached());

        // Start a second builder before shutdown, call beginShutdown(), and finish publishing it.
        GraphicsFrameAssembler inFlight(lingeringProducer.context());
        auto inFlightRegion = inFlight.reserve<std::uint8_t>(64U).value();
        std::fill(inFlightRegion.begin(), inFlightRegion.end(), 77U);

        GraphicsFrameAssembler builder(lingeringProducer.context());
        builder.addImage("img", makeMonoImage(builder, 8, 8, 55U));
        RangeFrame rng;
        rng.width = 4; rng.height = 4;
        GraphicsResourceSamples rangeSamples(builder, "rng", {}, 4, 4);
        rangeSamples.add(builder.borrow<float>(borrowedBacking, 0U, owner->samples.size()).value(),
                         GraphicsChannelRole::CoordinateC, rng.z.samples);
        rangeSamples.add(builder.adopt(std::vector<std::uint8_t>(16U, 1U)).value(),
                         GraphicsChannelRole::Validity, rng.z.validity);
        builder.addRange("rng", std::move(rng));
        retained = std::move(builder).publish().value();
        owner.reset();
        borrowedBacking = {};

        engine.beginShutdown();
        assert(!lingeringProducer.isActive());
        assert(!lingeringViewer.isAttached());
        assert(!engine.attachViewer({"Blocked"}).isAttached());
        assert(engine.registerProducer({"Blocked", 0U, 64U}).error() == GraphicsFrameError::Disconnected);
        assert(lingeringProducer.context().allocate(32U, 8U).error() == GraphicsFrameError::Disconnected);

        // In-flight transaction can still seal and publish after beginShutdown().
        GraphicsImage inFlightImg;
        inFlightImg.pixels = inFlight.seal(std::move(inFlightRegion));
        inFlightImg.width = 8; inFlightImg.height = 8; inFlightImg.stride = 8;
        inFlightImg.pixelFormat = GraphicsImagePixelFormat::Mono8;
        inFlight.addImage("flight", inFlightImg);
        auto flightFrame = std::move(inFlight).publish();
        assert(flightFrame && flightFrame.value().images()[0].payload.pixels[0] == 77U);
    }

    // Engine is destroyed; retained frame stays readable and borrowed storage stays alive.
    assert(!ownerWatch.expired());
    assert(!lingeringViewer.isAttached());
    assert(!lingeringProducer.isActive());
    assert(lingeringProducer.context().allocate(32U, 8U).error() == GraphicsFrameError::Disconnected);

    assert(retained.isValid());
    assert(retained.images()[0].payload.pixels[0] == 55U);
    assert(retained.images()[0].payload.pixels[63] == 55U);
    {
        const GraphicsSpan<std::uint8_t> retainedZ =
            samplesOf(retained, retained.ranges()[0].payload.z.samples);
        const GraphicsSpan<std::uint8_t> retainedMask =
            samplesOf(retained, retained.ranges()[0].payload.z.validity);
        assert(reinterpret_cast<const float*>(retainedZ.data())[0] == 6.25F);
        assert(reinterpret_cast<const float*>(retainedZ.data())[15] == 6.25F);
        assert(retainedMask.data()[0] == 1U);
    }

    // Late release after engine destruction frees everything cleanly without backend access.
    retained = {};
    assert(ownerWatch.expired());
    lingeringProducer = {};
    lingeringViewer = {};
}

void concurrentProducersAndShutdownQuiescence()
{
    // 1. Concurrent multi-producer stress under tight budget + viewer readers + stats polling.
    {
        GraphicsEngine engine({4096U});
        constexpr int kProducers = 4;
        constexpr int kIterations = 60;

        std::vector<GraphicsProducer> producers;
        producers.reserve(kProducers);
        for (int i = 0; i < kProducers; ++i)
        {
            producers.push_back(engine.registerProducer({"p" + std::to_string(i), 256U, 1536U}).value());
        }

        std::mutex queueMutex;
        std::vector<GraphicsFrame> sharedFrames;
        std::atomic<bool> producersDone{false};

        std::vector<std::thread> producerThreads;
        producerThreads.reserve(kProducers);
        for (int p = 0; p < kProducers; ++p)
        {
            producerThreads.emplace_back([&, p]() {
                for (int iter = 0; iter < kIterations; ++iter)
                {
                    GraphicsFrameAssembler builder(producers[p].context());
                    const std::size_t bytes = 128U + static_cast<std::size_t>((iter % 3) * 64U);
                    auto reg = builder.reserve<std::uint8_t>(bytes, 16U);
                    if (reg)
                    {
                        std::fill(reg.value().begin(), reg.value().end(), static_cast<std::uint8_t>(p + iter));
                        GraphicsImage img;
                        img.pixels = builder.seal(std::move(reg).value());
                        img.width = static_cast<int>(bytes);
                        img.height = 1;
                        img.stride = static_cast<int>(bytes);
                        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
                        builder.addImage("img", img);
                    }
                    else
                    {
                        assert(reg.error() == GraphicsFrameError::Capacity);
                        continue;
                    }

                    if (iter % 5 == 0)
                    {
                        // Periodic abort to exercise writable -> idle return under contention.
                        continue;
                    }

                    if (iter % 4 == 1)
                    {
                        std::vector<float> extra(16U, 2.0F);
                        auto adopted = builder.adopt(std::move(extra));
                        if (adopted)
                        {
                            RangeFrame r;
                            r.width = 4; r.height = 4;
                            GraphicsResourceSamples rangeSamples(builder, "r", {}, 4, 4);
                            rangeSamples.add(std::move(adopted).value(), GraphicsChannelRole::CoordinateC,
                                             r.z.samples);
                            builder.addRange("r", std::move(r));
                        }
                        else
                        {
                            assert(adopted.error() == GraphicsFrameError::Capacity);
                        }
                    }

                    auto published = std::move(builder).publish();
                    if (published)
                    {
                        std::lock_guard<std::mutex> lock(queueMutex);
                        sharedFrames.push_back(std::move(published).value());
                        if (sharedFrames.size() > 8U)
                        {
                            sharedFrames.erase(sharedFrames.begin());
                        }
                    }
                }
            });
        }

        std::vector<std::thread> viewerThreads;
        for (int v = 0; v < 2; ++v)
        {
            viewerThreads.emplace_back([&, v]() {
                auto reg = engine.attachViewer({"v" + std::to_string(v)});
                while (!producersDone.load(std::memory_order_acquire))
                {
                    GraphicsFrame localCopy;
                    {
                        std::lock_guard<std::mutex> lock(queueMutex);
                        if (!sharedFrames.empty())
                        {
                            localCopy = sharedFrames.back();
                        }
                    }
                    if (localCopy.isValid())
                    {
                        const auto report = GraphicsFrameAccounting::measure(localCopy);
                        assert(report.valid);
                        assert(localCopy.images()[0].payload.pixels[0] == localCopy.images()[0].payload.pixels[1]);
                    }
                    std::this_thread::yield();
                }
            });
        }

        std::thread statsThread([&]() {
            while (!producersDone.load(std::memory_order_acquire))
            {
                const auto s = engine.stats();
                assert(s.managedBytes <= s.globalBudgetBytes);
                assert(s.managedBytes
                       == s.writableBytes + s.publishedBytes + s.idleBytes + s.adoptedBytes + s.borrowedBytes);
                std::this_thread::yield();
            }
        });

        for (auto& t : producerThreads) t.join();
        producersDone.store(true, std::memory_order_release);
        for (auto& t : viewerThreads) t.join();
        statsThread.join();
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            sharedFrames.clear();
        }
        const auto finalStats = engine.stats();
        assert(finalStats.writableBytes == 0U);
        assert(finalStats.publishedBytes == 0U);
        assert(finalStats.adoptedBytes == 0U);
        assert(finalStats.borrowedBytes == 0U);
        assert(finalStats.attachedViewers == 0U);
    }

    // 2. Shutdown quiescence: ~GraphicsEngine() waits for an in-flight producer transaction on another thread.
    {
        GraphicsFrame publishedAfterShutdownStart;
        std::atomic<bool> filled{false};
        std::atomic<bool> finishedWrite{false};
        {
            std::optional<GraphicsEngine> engine;
            engine.emplace(GraphicsEngine::Config{1024U});
            auto producer = engine->registerProducer({"quiesce", 0U, 1024U}).value();

            std::mutex m;
            std::condition_variable cv;
            bool reserved = false;

            std::thread worker([&]() {
                GraphicsFrameAssembler builder(producer.context());
                auto region = builder.reserve<std::uint8_t>(128U).value();
                {
                    std::lock_guard<std::mutex> lk(m);
                    reserved = true;
                }
                cv.notify_one();

                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                std::fill(region.begin(), region.end(), 88U);
                filled.store(true, std::memory_order_release);
                GraphicsImage img;
                img.pixels = builder.seal(std::move(region));
                img.width = 16; img.height = 8; img.stride = 16;
                img.pixelFormat = GraphicsImagePixelFormat::Mono8;
                builder.addImage("q", img);
                publishedAfterShutdownStart = std::move(builder).publish().value();
                finishedWrite.store(true, std::memory_order_release);
            });

            {
                std::unique_lock<std::mutex> lk(m);
                cv.wait(lk, [&]() { return reserved; });
            }
            // Teardown waits until in-flight writable blocks are published, not until the publishing call returns.
            engine.reset();
            assert(filled.load(std::memory_order_acquire));
            worker.join();
            assert(finishedWrite.load(std::memory_order_acquire));
        }
        assert(publishedAfterShutdownStart.isValid());
        assert(publishedAfterShutdownStart.images()[0].payload.pixels[127] == 88U);
    }
}

void concurrentAllocationWithForcedFailureRollback()
{
    GraphicsEngine engine({4096U});
    auto producerA = engine.registerProducer({"failer", 0U, 2048U}).value();
    auto producerB = engine.registerProducer({"succeeder", 0U, 2048U}).value();

    // Seed baseline state: 128 bytes published on B so prior counters are non-zero.
    GraphicsFrame baselineFrame;
    {
        GraphicsFrameAssembler builder(producerB.context());
        builder.addImage("base", makeMonoImage(builder, 16, 8, 5U));
        baselineFrame = std::move(builder).publish().value();
    }
    const auto priorStats = engine.stats();
    assert(priorStats.publishedBytes == 128U);
    assert(priorStats.writableBytes == 0U);
    assert(priorStats.idleBytes == 0U);
    assert(priorStats.managedBytes == 128U);

    constexpr int kIterations = 40;
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};

    std::thread failingThread([&]() {
        ready.fetch_add(1, std::memory_order_release);
        while (!go.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
        graphics_backend_testing::ScopedAllocationFailure forceFail(true);
        for (int i = 0; i < kIterations; ++i)
        {
            GraphicsFrameAssembler builder(producerA.context());
            auto res = builder.reserve<std::uint8_t>(256U);
            assert(!res);
            assert(res.error() == GraphicsFrameError::Allocation);
        }
    });

    std::thread succeedingThread([&]() {
        ready.fetch_add(1, std::memory_order_release);
        while (!go.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
        for (int i = 0; i < kIterations; ++i)
        {
            GraphicsFrameAssembler builder(producerB.context());
            builder.addImage("ok", makeMonoImage(builder, 16, 16, static_cast<std::uint8_t>(i)));
            auto frame = std::move(builder).publish();
            assert(frame && frame.value().isValid());
        }
    });

    while (ready.load(std::memory_order_acquire) < 2)
    {
        std::this_thread::yield();
    }
    go.store(true, std::memory_order_release);
    failingThread.join();
    succeedingThread.join();

    // Drop baselineFrame too, then verify counters match exact B idle block and 0 on A.
    const auto midStats = engine.stats();
    assert(midStats.writableBytes == 0U);
    assert(midStats.publishedBytes == 128U);
    assert(midStats.idleBytes == 256U);
    assert(midStats.managedBytes == 384U);
    assert(midStats.producers.size() == 2U);
    assert(midStats.producers[0].managedBytes == 0U);
    assert(midStats.producers[1].publishedBytes == 128U);
    assert(midStats.producers[1].idleBytes == 256U);

    baselineFrame = {};
    const auto endStats = engine.stats();
    assert(endStats.writableBytes == 0U);
    assert(endStats.publishedBytes == 0U);
    assert(endStats.idleBytes == 384U);
    assert(endStats.managedBytes == 384U);
    assert(endStats.producers[0].managedBytes == 0U);
    assert(endStats.producers[1].managedBytes == 384U);
}

void externalBackingTokenOncePerBlockAccountingAndRefusals()
{
    struct AlignedStorage
    {
        alignas(64) std::byte data[192]{};
    };

    auto storage = std::make_shared<AlignedStorage>();
    std::weak_ptr<AlignedStorage> watch = storage;
    auto* floats = reinterpret_cast<float*>(storage->data);
    std::fill(floats, floats + 48U, 3.5F);
    auto* bytes = reinterpret_cast<std::uint8_t*>(storage->data + 128U);
    std::fill(bytes, bytes + 64U, std::uint8_t{9});

    GraphicsExternalBacking backing = makeGraphicsExternalBacking(
        storage, storage->data, sizeof(AlignedStorage), 64U).value();
    storage.reset();

    {
        GraphicsEngine engine({256U});
        auto producer = engine.registerProducer({"ext", 0U, 256U}).value();

        // Two spans of one backing share one allocation, and capacity (192) is counted once across two frames.
        GraphicsFrame frame1;
        GraphicsFrame frame2;
        {
            GraphicsFrameAssembler b1(producer.context());
            auto z1 = b1.borrow<float>(backing, 0U, 16U).value();      // 64 bytes at offset 0
            auto mask1 = b1.borrow<std::uint8_t>(backing, 128U, 16U).value(); // 16 bytes at offset 128
            assert(z1.allocation() == mask1.allocation());
            assert(z1.allocation()->capacity() == 192U);
            assert(engine.stats().borrowedBytes == 192U);

            RangeFrame r1;
            r1.width = 4;
            r1.height = 4;
            GraphicsResourceSamples rangeSamples(b1, "r1", {}, 4, 4);
            rangeSamples.add(z1, GraphicsChannelRole::CoordinateC, r1.z.samples);
            rangeSamples.add(mask1, GraphicsChannelRole::Validity, r1.z.validity);
            b1.addRange("r1", std::move(r1));
            frame1 = std::move(b1).publish().value();
            assert(engine.stats().borrowedBytes == 192U);
        }

        {
            GraphicsFrameAssembler b2(producer.context());
            auto imgSpan = b2.borrow<std::uint8_t>(backing, 64U, 64U).value();
            assert(imgSpan.allocation()
                   == samplesOf(frame1, frame1.ranges()[0].payload.z.samples).allocation());
            assert(engine.stats().borrowedBytes == 192U);
            assert(engine.stats().managedBytes == 192U);

            GraphicsImage img;
            img.pixels = imgSpan;
            img.width = 8;
            img.height = 8;
            img.stride = 8;
            img.pixelFormat = GraphicsImagePixelFormat::Mono8;
            b2.addImage("img", img);
            frame2 = std::move(b2).publish().value();
        }

        const auto report = GraphicsFrameAccounting::measure({&frame1, &frame2});
        assert(report.valid && report.allocations == 1U && report.backingBytes == 192U);
        assert(engine.stats().borrowedBytes == 192U);

        // Managed returns Capacity when another backing exceeds remaining budget (256 - 192 = 64 < 128).
        auto largeStorage = std::make_shared<AlignedStorage>();
        GraphicsExternalBacking largeBacking = makeGraphicsExternalBacking(
            largeStorage, largeStorage->data, 128U, 64U).value();
        {
            GraphicsFrameAssembler overBuilder(producer.context());
            assert(overBuilder.borrow<std::uint8_t>(largeBacking, 0U, 32U).error()
                   == GraphicsFrameError::Capacity);
            assert(engine.stats().borrowedBytes == 192U);
        }

        // Direct claim on a backing already bound to another live domain is rejected with InvalidInput.
        {
            GraphicsEngine otherEngine({512U});
            auto otherProducer = otherEngine.registerProducer({"other", 0U, 512U}).value();
            GraphicsFrameAssembler otherBuilder(otherProducer.context());
            assert(otherBuilder.borrow<float>(backing, 0U, 4U).error() == GraphicsFrameError::InvalidInput);
        }

        // Dropping one frame keeps the 192-byte charge; dropping all frames and the token releases it.
        frame1 = {};
        assert(engine.stats().borrowedBytes == 192U);
        frame2 = {};
        backing = {};
        assert(engine.stats().borrowedBytes == 0U);
        assert(engine.stats().managedBytes == 0U);
        assert(watch.expired());
    }

    // Allocation failure and Disconnected paths on Managed backing borrow leave accounting clean.
    auto storage2 = std::make_shared<AlignedStorage>();
    GraphicsExternalBacking backing2 = makeGraphicsExternalBacking(
        storage2, storage2->data, 192U, 64U).value();
    {
        GraphicsEngine engine({512U});
        auto producer = engine.registerProducer({"err", 0U, 512U}).value();
        GraphicsFrameAssembler builder(producer.context());
        {
            graphics_backend_testing::ScopedAllocationFailure failAlloc;
            assert(builder.borrow<float>(backing2, 0U, 4U).error() == GraphicsFrameError::Allocation);
        }
        assert(engine.stats().borrowedBytes == 0U);
        engine.beginShutdown();
        assert(builder.borrow<float>(backing2, 0U, 4U).error() == GraphicsFrameError::Disconnected);
    }
}

void managedPublishDomainCheck()
{
    // 1. Local frame spans revised or injected via content() into a Managed builder are refused.
    GraphicsFrame localFrame;
    {
        GraphicsFrameAssembler localBuilder;
        localBuilder.addImage("local-img", makeMonoImage(localBuilder, 4, 4, 12U));
        addRangeWithZ(localBuilder, "local-rng", 2, 2, 1.25F);
        localFrame = std::move(localBuilder).publish().value();
    }

    GraphicsEngine engineA({2048U});
    GraphicsEngine engineB({2048U});
    auto prodA1 = engineA.registerProducer({"a1", 0U, 1024U}).value();
    auto prodA2 = engineA.registerProducer({"a2", 0U, 1024U}).value();
    auto prodB = engineB.registerProducer({"b1", 0U, 1024U}).value();

    {
        GraphicsFrameAssembler managedRevise(prodA1.context());
        managedRevise.revise(localFrame);
        assert(std::move(managedRevise).publish().error() == GraphicsFrameError::InvalidInput);
    }

    {
        // Mixing a valid Managed image with a Local range via content() is refused without
        // prematurely publishing the Managed allocation; dropping the builder returns it to idle.
        GraphicsFrameAssembler mixed(prodA1.context());
        GraphicsImage ownImg = makeMonoImage(mixed, 4, 4, 21U);
        const GraphicsAllocationRef ownAlloc = ownImg.pixels.allocation();
        mixed.addImage("own", std::move(ownImg));
        mixed.content().ranges = localFrame.ranges();
        assert(std::move(mixed).publish().error() == GraphicsFrameError::InvalidInput);
        assert(ownAlloc->state() == GraphicsAllocationState::Writable);
    }
    assert(engineA.stats().publishedBytes == 0U);
    assert(engineA.stats().idleBytes == 16U);

    // 2. Spans from another engine or an un-published Writable span from another builder are refused.
    GraphicsFrame engineBFrame;
    {
        GraphicsFrameAssembler bBuilder(prodB.context());
        bBuilder.addImage("b-img", makeMonoImage(bBuilder, 4, 4, 33U));
        engineBFrame = std::move(bBuilder).publish().value();
    }
    {
        GraphicsFrameAssembler foreignRevise(prodA1.context());
        foreignRevise.revise(engineBFrame);
        assert(std::move(foreignRevise).publish().error() == GraphicsFrameError::InvalidInput);
    }
    {
        GraphicsFrameAssembler otherBuilder(prodA2.context());
        GraphicsImage unsealedBuilderImg = makeMonoImage(otherBuilder, 4, 4, 44U);
        GraphicsFrameAssembler thief(prodA1.context());
        thief.addImage("stolen", std::move(unsealedBuilderImg));
        assert(std::move(thief).publish().error() == GraphicsFrameError::InvalidInput);
    }

    // 3. Spans from the same engine (including across producers and with admitted external backing) succeed.
    auto extOwner = std::make_shared<std::vector<float>>(4U, 9.5F);
    auto extBacking = makeGraphicsExternalBacking(
        extOwner, reinterpret_cast<const std::byte*>(extOwner->data()),
        extOwner->size() * sizeof(float), alignof(float)).value();

    GraphicsFrame sameEngineSeed;
    {
        GraphicsFrameAssembler seedBuilder(prodA1.context());
        seedBuilder.addImage("a1-img", makeMonoImage(seedBuilder, 4, 4, 55U));
        sameEngineSeed = std::move(seedBuilder).publish().value();
    }
    {
        GraphicsFrameAssembler sameEngineRevise(prodA2.context());
        sameEngineRevise.revise(sameEngineSeed);
        RangeFrame rng;
        rng.width = 2;
        rng.height = 2;
        GraphicsResourceSamples rangeSamples(sameEngineRevise, "a2-rng", {}, 2, 2);
        rangeSamples.add(sameEngineRevise.borrow<float>(extBacking, 0U, 4U).value(),
                         GraphicsChannelRole::CoordinateC, rng.z.samples);
        sameEngineRevise.addRange("a2-rng", std::move(rng));
        auto ok = std::move(sameEngineRevise).publish();
        assert(ok && ok.value().isValid());
        assert(ok.value().images()[0].payload.pixels.allocation()
               == sameEngineSeed.images()[0].payload.pixels.allocation());
    }

    // 4. Local builder revising a Managed frame continues to work.
    {
        GraphicsFrameAssembler localFromManaged;
        localFromManaged.revise(sameEngineSeed);
        auto ok = std::move(localFromManaged).publish();
        assert(ok && ok.value().isValid());
    }
}

void sharedAllocationLifecycleAndReadOnlyViews()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"shared", 0U, 4096U}).value();
    auto sharedContext = graphics_backend_detail::SharedArenaAccess::createSharedContext(producer);

    GraphicsAllocationRef writableRef;
    const GraphicsSharedAllocation* shared = nullptr;
    std::size_t expectedMappedBytes = 0U;

    {
        GraphicsFrameAssembler builder(sharedContext);
        auto region = builder.reserve<std::uint32_t>(64U, 64U).value();
        for (std::size_t i = 0; i < 64U; ++i)
        {
            region[i] = static_cast<std::uint32_t>(100U + i);
        }
        auto sealed = builder.seal(std::move(region));
        writableRef = sealed.allocation();
        shared = dynamic_cast<const GraphicsSharedAllocation*>(writableRef.get());
        assert(shared != nullptr);
        assert(!shared->isReadOnlyView());
        assert(shared->sharedRegion() && shared->sharedRegion()->isWritable());
        assert(shared->sharedRegion()->data() != nullptr);
        assert(shared->readOnlyDescriptor().valid());
        assert(shared->payloadOffset() >= GraphicsSharedAllocation::kHeaderAlignment);
        assert(shared->capacity() == 256U);
        expectedMappedBytes = shared->mappedBytes();
        assert(expectedMappedBytes == shared->payloadOffset() + 256U);
        assert(shared->generation() == 1U);
        assert(shared->loadPublishedGeneration() == 0U);

        // Read-only views and published byte imports refuse un-published Writable allocations.
        assert(GraphicsSharedAllocation::createReadOnlyView(writableRef).error()
               == GraphicsFrameError::InvalidInput);
        assert(GraphicsSharedAllocation::importReadOnlyBytes(writableRef).error()
               == GraphicsFrameError::InvalidInput);

        GraphicsImage img;
        img.pixels = GraphicsFrameAssembler::asBytes(sealed);
        img.width = 256;
        img.height = 1;
        img.stride = 256;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("shared-img", img);
        GraphicsFrame frame1 = std::move(builder).publish().value();
        assert(shared->loadPublishedGeneration() == 1U);

        // In-process read-only view uses a distinct PROT_READ/FILE_MAP_READ mapping and retains source.
        auto roViewRes = GraphicsSharedAllocation::createReadOnlyView(writableRef);
        assert(roViewRes);
        GraphicsAllocationRef roView = std::move(roViewRes).value();
        const auto* roShared = dynamic_cast<const GraphicsSharedAllocation*>(roView.get());
        assert(roShared != nullptr && roShared->isReadOnlyView());
        assert(roShared->sharedRegion() && !roShared->sharedRegion()->isWritable());
        assert(roShared->sharedRegion()->data() == nullptr);
        assert(roShared->sharedRegion()->constData() != nullptr);
        assert(roShared->base() != shared->base());
        assert(roShared->generation() == 1U);
        assert(roShared->loadPublishedGeneration() == 1U);
        assert(std::memcmp(roShared->base(), shared->base(), 256U) == 0);

        // Narrow trusted import builds a frame over the read-only view without copying samples.
        assert(GraphicsSharedAllocation::importReadOnlyBytes(roView, 0U, 257U, 1U).error()
               == GraphicsFrameError::InvalidInput);
        assert(GraphicsSharedAllocation::importReadOnlyBytes(roView, 1U, 4U, 4U).error()
               == GraphicsFrameError::InvalidInput);
        auto importedBytes = GraphicsSharedAllocation::importReadOnlyBytes(roView, 0U, 256U, 4U);
        assert(importedBytes);
        GraphicsFrame roFrame;
        {
            GraphicsFrameAssembler readerBuilder(producer.context());
            RangeFrame rng;
            rng.width = 8;
            rng.height = 8;
            GraphicsResourceSamples rangeSamples(readerBuilder, "ro-rng", {}, 8, 8);
            rangeSamples.add(GraphicsFrameAssembler::slice<float>(importedBytes.value(), 0U, 64U).value(),
                             GraphicsChannelRole::CoordinateC, rng.z.samples);
            readerBuilder.addRange("ro-rng", std::move(rng));
            roFrame = std::move(readerBuilder).publish().value();
            assert(samplesOf(roFrame, roFrame.ranges()[0].payload.z.samples).allocation() == roView);
        }

        // Exported read-only descriptor validates bounds, access, and expected generation.
        auto exported = shared->exportReadOnlyDescriptor();
        assert(exported.valid());
        assert(GraphicsSharedAllocation::openReadOnly(
                   Ipc::RegionDescriptor{}, expectedMappedBytes, shared->payloadOffset(), 256U, 64U, 1U)
                   .error()
               == GraphicsFrameError::InvalidInput);
        assert(GraphicsSharedAllocation::openReadOnly(
                   shared->exportReadOnlyDescriptor(), expectedMappedBytes, shared->payloadOffset(), 256U, 64U, 0U)
                   .error()
               == GraphicsFrameError::InvalidInput);
        assert(GraphicsSharedAllocation::openReadOnly(
                   shared->exportReadOnlyDescriptor(), expectedMappedBytes, shared->payloadOffset() - 1U, 256U, 64U, 1U)
                   .error()
               == GraphicsFrameError::InvalidInput);
        assert(GraphicsSharedAllocation::openReadOnly(
                   shared->exportReadOnlyDescriptor(), expectedMappedBytes, shared->payloadOffset(), 257U, 64U, 1U)
                   .error()
               == GraphicsFrameError::InvalidInput);
        assert(GraphicsSharedAllocation::openReadOnly(
                   shared->exportReadOnlyDescriptor(), expectedMappedBytes, shared->payloadOffset(), 256U, 64U, 99U)
                   .error()
               == GraphicsFrameError::StaleGeneration);

        auto openedRes = GraphicsSharedAllocation::openReadOnly(
            std::move(exported), expectedMappedBytes, shared->payloadOffset(), 256U, 64U, 1U);
        assert(openedRes);
        GraphicsAllocationRef openedRef = std::move(openedRes).value();
        const auto* openedShared = dynamic_cast<const GraphicsSharedAllocation*>(openedRef.get());
        assert(openedShared != nullptr && openedShared->isReadOnlyView());
        assert(openedShared->origin() == GraphicsAllocationOrigin::Borrowed);
        assert(openedShared->domainId() == 0U);
        assert(openedShared->sharedRegion()->data() == nullptr);
        assert(std::memcmp(openedShared->base(), shared->base(), 256U) == 0);

        // A second Managed engine can admit the read-only opened allocation as Borrowed and publish it.
        {
            GraphicsEngine readerEngine({1024U});
            auto readerProd = readerEngine.registerProducer({"reader", 0U, 1024U}).value();
            auto admitted = readerProd.context().admitExternal(openedRef);
            assert(admitted);
            const auto rs = readerEngine.stats();
            assert(rs.borrowedBytes == 256U);
            assert(rs.mappedBytes == expectedMappedBytes);
            assert(rs.mappedRegions == 1U);

            auto extBytes = GraphicsSharedAllocation::importReadOnlyBytes(admitted.value()).value();
            GraphicsFrameAssembler rb(readerProd.context());
            GraphicsImage rImg;
            rImg.pixels = extBytes;
            rImg.width = 256; rImg.height = 1; rImg.stride = 256;
            rImg.pixelFormat = GraphicsImagePixelFormat::Mono8;
            rb.addImage("r-img", rImg);
            auto rf = std::move(rb).publish();
            assert(rf && rf.value().isValid());
        }

        // Dropping frame1 and writableRef while roFrame/roView stay alive keeps the source Published.
        frame1 = {};
        writableRef = {};
        const auto retainedStats = engine.stats();
        assert(retainedStats.publishedBytes == 256U);
        assert(retainedStats.idleBytes == 0U);
        assert(retainedStats.mappedBytes == expectedMappedBytes);
        assert(retainedStats.mappedIdleBytes == 0U);
        assert(retainedStats.mappedRegions == 1U);

        roFrame = {};
        assert(engine.stats().publishedBytes == 256U);
        roView = {};
    }

    // Once the last reader view drops, the source retires into the idle pool.
    const auto idleStats = engine.stats();
    assert(idleStats.publishedBytes == 0U);
    assert(idleStats.idleBytes == 256U);
    assert(idleStats.mappedBytes == expectedMappedBytes);
    assert(idleStats.mappedIdleBytes == expectedMappedBytes);
    assert(idleStats.mappedRegions == 1U);

    // Regrant resets header generation to 0 while Writable, then publish seals generation 2.
    {
        GraphicsFrameAssembler builder2(sharedContext);
        auto region2 = builder2.reserve<std::uint32_t>(64U, 64U).value();
        auto sealed2 = builder2.seal(std::move(region2));
        const auto* shared2 = dynamic_cast<const GraphicsSharedAllocation*>(sealed2.allocation().get());
        assert(shared2 == shared);
        assert(shared2->generation() == 2U);
        assert(shared2->loadPublishedGeneration() == 0U);
        assert(engine.stats().mappedIdleBytes == 0U);
        assert(engine.stats().mappedRegions == 1U);

        assert(GraphicsSharedAllocation::openReadOnly(
                   shared2->exportReadOnlyDescriptor(), expectedMappedBytes,
                   shared2->payloadOffset(), 256U, 64U, 1U)
                   .error()
               == GraphicsFrameError::StaleGeneration);
        assert(GraphicsSharedAllocation::openReadOnly(
                   shared2->exportReadOnlyDescriptor(), expectedMappedBytes,
                   shared2->payloadOffset(), 256U, 64U, 2U)
                   .error()
               == GraphicsFrameError::StaleGeneration);

        GraphicsImage img2;
        img2.pixels = GraphicsFrameAssembler::asBytes(sealed2);
        img2.width = 256; img2.height = 1; img2.stride = 256;
        img2.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder2.addImage("img2", img2);
        auto frame2 = std::move(builder2).publish().value();
        assert(shared2->loadPublishedGeneration() == 2U);

        assert(GraphicsSharedAllocation::openReadOnly(
                   shared2->exportReadOnlyDescriptor(), expectedMappedBytes,
                   shared2->payloadOffset(), 256U, 64U, 1U)
                   .error()
               == GraphicsFrameError::StaleGeneration);
        assert(GraphicsSharedAllocation::openReadOnly(
                   shared2->exportReadOnlyDescriptor(), expectedMappedBytes,
                   shared2->payloadOffset(), 256U, 64U, 2U));
    }
}

void mappedBudgetAccountingAndTrimming()
{
    GraphicsEngine engine({640U});
    auto pA = engine.registerProducer({"A", 0U, 512U}).value();
    auto pB = engine.registerProducer({"B", 0U, 512U}).value();
    auto sharedA = graphics_backend_detail::SharedArenaAccess::createSharedContext(pA);
    auto sharedB = graphics_backend_detail::SharedArenaAccess::createSharedContext(pB);

    std::size_t aMapped = 0U;
    {
        GraphicsFrameAssembler bA(sharedA);
        bA.addImage("a", makeMonoImage(bA, 256, 1, 4U));
        auto f = std::move(bA).publish().value();
        const auto s = engine.stats();
        aMapped = s.mappedBytes;
        assert(aMapped > 256U);
        assert(s.mappedIdleBytes == 0U);
        assert(s.mappedRegions == 1U);
        assert(s.producers[0].mappedBytes == aMapped);
        assert(s.producers[0].mappedRegions == 1U);
    }
    {
        const auto s = engine.stats();
        assert(s.idleBytes == 256U);
        assert(s.mappedBytes == aMapped);
        assert(s.mappedIdleBytes == aMapped);
        assert(s.mappedRegions == 1U);
    }

    // B allocating 512 trims A's 256-byte idle SharedRegion completely.
    GraphicsFrame bFrame;
    {
        GraphicsFrameAssembler bB(sharedB);
        bB.addImage("b", makeMonoImage(bB, 512, 1, 8U));
        bFrame = std::move(bB).publish().value();
    }
    {
        const auto s = engine.stats();
        assert(s.producers[0].mappedBytes == 0U);
        assert(s.producers[0].mappedIdleBytes == 0U);
        assert(s.producers[0].mappedRegions == 0U);
        assert(s.producers[1].mappedBytes > 512U);
        assert(s.producers[1].mappedIdleBytes == 0U);
        assert(s.producers[1].mappedRegions == 1U);
        assert(s.mappedBytes == s.producers[1].mappedBytes);
        assert(s.mappedIdleBytes == 0U);
        assert(s.mappedRegions == 1U);
    }

    // Unregistering B while bFrame is retained keeps mappedBytes/mappedRegions until bFrame drops.
    pB = GraphicsProducer{};
    assert(engine.stats().mappedRegions == 1U);
    bFrame = {};
    const auto end = engine.stats();
    assert(end.managedBytes == 0U);
    assert(end.mappedBytes == 0U);
    assert(end.mappedIdleBytes == 0U);
    assert(end.mappedRegions == 0U);
    assert(end.producers.size() == 1U); // Only active A remains.
}

void shutdownWithRetainedSharedAndReadOnlyViews()
{
    GraphicsFrame retained;
    GraphicsAllocationRef roView;
    GraphicsAllocationRef openedView;
    std::size_t expectedOffset = 0U;
    std::size_t expectedMapped = 0U;

    {
        GraphicsEngine engine({2048U});
        auto producer = engine.registerProducer({"shutdown-ro", 0U, 2048U}).value();
        auto sharedContext = graphics_backend_detail::SharedArenaAccess::createSharedContext(producer);

        // Seed one idle mapping-backed block that shutdown must unmap and free.
        {
            GraphicsFrameAssembler idleSeed(sharedContext);
            idleSeed.addImage("idle", makeMonoImage(idleSeed, 16, 8, 3U));
            auto idleFrame = std::move(idleSeed).publish().value();
        }
        assert(engine.stats().idleBytes == 128U);
        assert(engine.stats().mappedRegions == 1U);

        GraphicsFrameAssembler builder(sharedContext);
        builder.addImage("retained", makeMonoImage(builder, 16, 16, 42U));
        retained = std::move(builder).publish().value();

        const GraphicsAllocationRef& alloc = retained.images()[0].payload.pixels.allocation();
        const auto* shared = dynamic_cast<const GraphicsSharedAllocation*>(alloc.get());
        assert(shared != nullptr);
        expectedOffset = shared->payloadOffset();
        expectedMapped = shared->mappedBytes();

        roView = GraphicsSharedAllocation::createReadOnlyView(alloc).value();
        openedView = GraphicsSharedAllocation::openReadOnly(
            shared->exportReadOnlyDescriptor(), expectedMapped, expectedOffset, 256U, 64U, 1U)
                         .value();
        assert(engine.stats().mappedRegions == 2U);
    }

    // Engine destroyed; idle block was freed, while retained frame and both read-only views stay readable.
    assert(retained.isValid());
    assert(retained.images()[0].payload.pixels[0] == 42U);
    assert(retained.images()[0].payload.pixels[255] == 42U);
    const auto* roShared = dynamic_cast<const GraphicsSharedAllocation*>(roView.get());
    const auto* openedShared = dynamic_cast<const GraphicsSharedAllocation*>(openedView.get());
    assert(roShared->loadPublishedGeneration() == 1U);
    assert(openedShared->loadPublishedGeneration() == 1U);
    assert(roShared->base()[0] == std::byte{42} && roShared->base()[255] == std::byte{42});
    assert(openedShared->base()[0] == std::byte{42} && openedShared->base()[255] == std::byte{42});

    // Dropping retained frame before roView keeps roView valid and readable.
    retained = {};
    assert(roShared->base()[0] == std::byte{42} && roShared->base()[255] == std::byte{42});
    roView = {};
    openedView = {};
}

void mixedHeapAndSharedRealizationsInSameArena()
{
    GraphicsEngine engine({1280U});
    auto pA = engine.registerProducer({"mixA", 0U, 1024U}).value();
    auto pB = engine.registerProducer({"mixB", 0U, 1280U}).value();

    // 1. Heap allocation on ordinary context leaves mapped counters at 0.
    const GraphicsAllocation* heapPtr = nullptr;
    {
        GraphicsFrameAssembler bHeap(pA.context());
        auto reg = bHeap.reserve<std::uint8_t>(256U, 64U).value();
        auto span = bHeap.seal(std::move(reg));
        heapPtr = span.allocation().get();
        assert(dynamic_cast<const GraphicsSharedAllocation*>(heapPtr) == nullptr);
        GraphicsImage img;
        img.pixels = span;
        img.width = 256; img.height = 1; img.stride = 256;
        img.pixelFormat = GraphicsImagePixelFormat::Mono8;
        bHeap.addImage("heap", img);
        auto f = std::move(bHeap).publish().value();
    }
    assert(engine.stats().idleBytes == 256U);
    assert(engine.stats().mappedBytes == 0U);
    assert(engine.stats().mappedIdleBytes == 0U);
    assert(engine.stats().mappedRegions == 0U);

    // 2. Shared allocation of matching size/alignment never reuses the Heap idle block.
    const GraphicsAllocation* sharedPtr = nullptr;
    std::size_t sharedMapped = 0U;
    {
        auto sharedRes = graphics_backend_detail::SharedArenaAccess::allocateShared(pA, 256U, 64U);
        assert(sharedRes);
        const auto* sharedAlloc = dynamic_cast<const GraphicsSharedAllocation*>(sharedRes.value().get());
        assert(sharedAlloc != nullptr);
        sharedPtr = sharedAlloc;
        assert(sharedPtr != heapPtr);
        sharedMapped = sharedAlloc->mappedBytes();

        const auto s = engine.stats();
        assert(s.writableBytes == 256U);
        assert(s.idleBytes == 256U);
        assert(s.mappedBytes == sharedMapped);
        assert(s.mappedIdleBytes == 0U);
        assert(s.mappedRegions == 1U);
    }
    // Both 256-byte Heap and 256-byte Shared blocks are now idle.
    {
        const auto s = engine.stats();
        assert(s.idleBytes == 512U);
        assert(s.mappedBytes == sharedMapped);
        assert(s.mappedIdleBytes == sharedMapped);
        assert(s.mappedRegions == 1U);
    }

    // 3. Regranting Heap reuses Heap (gen 2), leaving Shared idle; regranting Shared reuses Shared (gen 2).
    {
        auto heapSlice = pA.context().allocate(256U, 64U).value();
        assert(heapSlice.backing.get() == heapPtr);
        assert(heapSlice.backing->generation() == 2U);
        assert(dynamic_cast<const GraphicsSharedAllocation*>(heapSlice.backing.get()) == nullptr);
        assert(engine.stats().mappedIdleBytes == sharedMapped);
        assert(engine.stats().mappedRegions == 1U);

        auto sharedRef = graphics_backend_detail::SharedArenaAccess::allocateShared(pA, 256U, 64U).value();
        assert(sharedRef.get() == sharedPtr);
        assert(sharedRef->generation() == 2U);
        assert(engine.stats().writableBytes == 512U);
        assert(engine.stats().idleBytes == 0U);
        assert(engine.stats().mappedIdleBytes == 0U);
        assert(engine.stats().mappedRegions == 1U);
    }
    assert(engine.stats().idleBytes == 512U);
    assert(engine.stats().mappedIdleBytes == sharedMapped);

    // 4. Forced allocation failure on shared path leaves counters clean.
    {
        graphics_backend_testing::ScopedAllocationFailure failAlloc(true);
        assert(graphics_backend_detail::SharedArenaAccess::allocateShared(pA, 128U, 64U).error()
               == GraphicsFrameError::Allocation);
    }
    assert(engine.stats().writableBytes == 0U);
    assert(engine.stats().idleBytes == 512U);
    assert(engine.stats().mappedRegions == 1U);

    // 5. Heap allocation on producer B trims both A's Heap and Shared idle blocks under the shared global budget.
    {
        GraphicsFrameAssembler bB(pB.context());
        bB.addImage("b1280", makeMonoImage(bB, 1280, 1, 7U));
        auto f = std::move(bB).publish().value();
        const auto s = engine.stats();
        assert(s.publishedBytes == 1280U);
        assert(s.idleBytes == 0U);
        assert(s.mappedBytes == 0U);
        assert(s.mappedIdleBytes == 0U);
        assert(s.mappedRegions == 0U);
    }

    // 6. Disconnected checks for allocateShared on inactive/shutdown producers.
    engine.beginShutdown();
    assert(graphics_backend_detail::SharedArenaAccess::allocateShared(pA, 64U, 64U).error()
           == GraphicsFrameError::Disconnected);
    GraphicsProducer movedFrom;
    assert(graphics_backend_detail::SharedArenaAccess::allocateShared(movedFrom, 64U, 64U).error()
           == GraphicsFrameError::Disconnected);
}


// ---- Frame-level import (GraphicsProducer::importFrame) -------------------------------------------------

struct ImportExternalStorage
{
    alignas(64) std::byte data[192]{};
};

/** One 256-byte block aliased by a range (zValues at 0, validMask at 128) and an image (pixels at 128). */
GraphicsFrame buildAliasedFrame(GraphicsFrameContext& context, const std::uint8_t seed)
{
    GraphicsFrameAssembler builder(context);
    auto region = builder.reserve<std::uint8_t>(256U, 64U).value();
    for (std::size_t index = 0; index < 256U; ++index) region[index] = static_cast<std::uint8_t>(seed + index);
    for (std::size_t index = 0; index < 16U; ++index)
    {
        const float value = 1.5F + static_cast<float>(index);
        std::memcpy(region.data() + index * sizeof(float), &value, sizeof(float));
    }
    const GraphicsSpan<std::uint8_t> block = builder.seal(std::move(region));
    RangeFrame range;
    range.width = 4;
    range.height = 4;
    GraphicsResourceSamples rangeSamples(builder, "range", {}, 4, 4);
    rangeSamples.add(GraphicsFrameAssembler::slice<float>(block, 0U, 16U).value(),
                     GraphicsChannelRole::CoordinateC, range.z.samples);
    rangeSamples.add(GraphicsFrameAssembler::slice<std::uint8_t>(block, 128U, 16U).value(),
                     GraphicsChannelRole::Validity, range.z.validity);
    GraphicsImage image;
    image.pixels = GraphicsFrameAssembler::slice<std::uint8_t>(block, 128U, 16U).value();
    image.width = 4;
    image.height = 4;
    image.stride = 4;
    image.bitsPerPixel = 8;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    builder.addRange("range", std::move(range));
    builder.addImage("image", std::move(image));
    return std::move(builder).publish().value();
}

struct DomainCheck
{
    std::uint64_t domain;
    bool ok = true;
    template <typename T>
    void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
    {
        if (!span.empty() && span.allocation()->domainId() != domain) ok = false;
    }
};

struct DomainPresence
{
    std::uint64_t domain;
    bool found = false;
    template <typename T>
    void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
    {
        if (!span.empty() && span.allocation()->domainId() == domain) found = true;
    }
};

[[nodiscard]] bool anyBackingInDomain(const GraphicsFrame& frame, const std::uint64_t domainId)
{
    DomainPresence presence{domainId};
    graphics_frame_detail::forEachSpan(frame, presence);
    return presence.found;
}

[[nodiscard]] bool allBackingsInDomain(const GraphicsFrame& frame, const std::uint64_t domainId)
{
    DomainCheck check{domainId};
    graphics_frame_detail::forEachSpan(frame, check);
    return check.ok;
}

void importFrameRebindsWithoutCopyAndChargesOnce()
{
    GraphicsEngine engine({8192U});
    auto producer = engine.registerProducer({"import", 0U, 8192U}).value();
    const std::uint64_t domain = producer.context().domainId();

    // 1. Aliased Local heap block: re-bound in place, same handle, no copy, 256 bytes charged once.
    const GraphicsFrame heapFrame = buildAliasedFrame(GraphicsFrameContext::local(), 3U);
    const GraphicsAllocation* const heapAllocation = heapFrame.images()[0].payload.pixels.allocation().get();
    assert(heapAllocation->origin() == GraphicsAllocationOrigin::LocalHeap && heapAllocation->domainId() == 0U);
    assert(samplesOf(heapFrame, heapFrame.ranges()[0].payload.z.samples).allocation()
           == heapFrame.images()[0].payload.pixels.allocation());

    GraphicsImportReport report;
    auto imported = producer.importFrame(heapFrame, {}, &report);
    assert(imported);
    const GraphicsFrame heapImported = std::move(imported).value();
    assert(report.sameFrame && report.frames == 1U);
    assert(report.reboundBackings == 1U && report.reboundBytes == 256U);
    assert(report.materializedBackings == 0U && report.copyBytes == 0U);
    assert(heapImported.images().data() == heapFrame.images().data());
    assert(heapImported.images()[0].payload.pixels.data() == heapFrame.images()[0].payload.pixels.data());
    assert(samplesOf(heapImported, heapImported.ranges()[0].payload.z.samples).allocation()
           == heapImported.images()[0].payload.pixels.allocation());
    assert(allBackingsInDomain(heapImported, domain));
    {
        const GraphicsEngineStats stats = engine.stats();
        assert(stats.adoptedBytes == 256U && stats.borrowedBytes == 0U && stats.managedBytes == 256U);
        assert(stats.imports.frames == 1U && stats.imports.reboundBackings == 1U && stats.imports.reboundBytes == 256U);
        assert(stats.imports.materializedBackings == 0U && stats.imports.copyBytes == 0U);
        assert(stats.producers[0].imports.reboundBytes == 256U);
        const auto accounting = GraphicsFrameAccounting::measure(heapImported);
        assert(accounting.valid && accounting.allocations == 1U && accounting.backingBytes == 256U);
    }

    // A second import is the already-admitted path: same handle, nothing re-charged.
    imported = producer.importFrame(heapImported, {}, &report);
    assert(imported && report.sameFrame && report.reboundBackings == 0U && report.reboundBytes == 0U);
    assert(report.materializedBackings == 0U && report.copyBytes == 0U);
    assert(engine.stats().managedBytes == 256U && engine.stats().imports.frames == 2U);

    // 2. Adopted vector and an external backing shared by two resources are re-bound with no byte touched,
    //    and capacity (including the whole 192-byte block) is counted once; a span-only owner borrow cannot
    //    attribute its owner's block, so the same import copies it (UnattributedBorrow).
    std::vector<float> samples(16U, 7.0F);
    const float* const samplesData = samples.data();
    const std::size_t adoptedBytes = samples.capacity() * sizeof(float);
    auto storage = std::make_shared<ImportExternalStorage>();
    const std::weak_ptr<ImportExternalStorage> storageWatch = storage;
    std::fill(reinterpret_cast<std::uint8_t*>(storage->data), reinterpret_cast<std::uint8_t*>(storage->data) + 192U,
              std::uint8_t{5});
    GraphicsExternalBacking backing = makeGraphicsExternalBacking(storage, storage->data, 192U, 64U).value();
    storage.reset();
    auto borrowOwner = std::make_shared<std::vector<std::uint8_t>>(16U, std::uint8_t{6});
    const std::weak_ptr<std::vector<std::uint8_t>> borrowWatch = borrowOwner;

    GraphicsFrame mixed;
    {
        GraphicsFrameAssembler builder;
        RangeFrame range;
        range.width = 4;
        range.height = 4;
        GraphicsResourceSamples rangeSamples(builder, "range", {}, 4, 4);
        rangeSamples.add(builder.adopt(std::move(samples)).value(), GraphicsChannelRole::CoordinateC,
                         range.z.samples);
        rangeSamples.add(builder.borrow<std::uint8_t>(backing, 0U, 16U).value(),
                         GraphicsChannelRole::Validity, range.z.validity);
        builder.addRange("range", std::move(range));
        GraphicsImage tokenImage;
        tokenImage.pixels = builder.borrow<std::uint8_t>(backing, 64U, 16U).value();
        tokenImage.width = 4;
        tokenImage.height = 4;
        tokenImage.stride = 4;
        tokenImage.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("token-image", std::move(tokenImage));
        GraphicsImage ownerImage;
        ownerImage.pixels =
            builder.borrow<std::uint8_t>(borrowOwner, borrowOwner->data(), 16U, GraphicsBorrow::Immutable).value();
        ownerImage.width = 4;
        ownerImage.height = 4;
        ownerImage.stride = 4;
        ownerImage.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("owner-image", std::move(ownerImage));
        mixed = std::move(builder).publish().value();
    }
    borrowOwner.reset();
    assert(!allBackingsInDomain(mixed, domain));
    const std::size_t before = engine.stats().managedBytes;
    auto mixedImported = producer.importFrame(mixed, {}, &report);
    assert(mixedImported);
    GraphicsFrame mixedFrame = std::move(mixedImported).value();
    assert(!report.sameFrame && report.reboundBackings == 2U && report.reboundBytes == adoptedBytes + 192U);
    assert(report.materializedBackings == 1U && report.copyBytes == 16U);
    assert(report.materializedFor(GraphicsMaterializeReason::UnattributedBorrow) == 1U);
    assert(reinterpret_cast<const float*>(samplesOf(mixedFrame, mixedFrame.ranges()[0].payload.z.samples).data())
           == samplesData);
    assert(samplesOf(mixedFrame, mixedFrame.ranges()[0].payload.z.validity).allocation()
           == mixedFrame.images()[0].payload.pixels.allocation());
    assert(mixedFrame.images()[1].payload.pixels.allocation() != mixed.images()[1].payload.pixels.allocation());
    assert(mixedFrame.images()[1].payload.pixels[0] == 6U && mixedFrame.images()[1].payload.pixels[15] == 6U);
    assert(allBackingsInDomain(mixedFrame, domain));
    {
        const GraphicsEngineStats stats = engine.stats();
        assert(stats.adoptedBytes == 256U + adoptedBytes);
        assert(stats.borrowedBytes == 192U && stats.publishedBytes == 16U);
        assert(stats.managedBytes == before + adoptedBytes + 192U + 16U);
        assert(stats.imports.reboundBackings == 3U && stats.imports.copyBytes == 16U);
        assert(stats.imports.materializedBackings == 1U);
        assert(stats.imports.materializedByReason[static_cast<std::size_t>(GraphicsMaterializeReason::UnattributedBorrow)] == 1U);
    }
    // The second resource that aliases the same backing never re-charges: importing the frame again is free.
    imported = producer.importFrame(mixedFrame, {}, &report);
    assert(imported && report.sameFrame && report.reboundBytes == 0U && engine.stats().managedBytes == before + adoptedBytes + 192U + 16U);

    // Releasing every holder returns the charges and releases the lifetime owners.
    mixed = {};
    backing = {};
    imported = GraphicsFrameError::None;
    // The copy does not pin the owner: only the original frame referenced it.
    assert(!storageWatch.expired() && borrowWatch.expired());
    mixedImported = GraphicsFrameError::None;
    mixedFrame = {};
    assert(storageWatch.expired());
    assert(engine.stats().adoptedBytes == 256U && engine.stats().borrowedBytes == 0U);
}

void importFrameMaterializesForOwnershipAndShareability()
{
    // 1. ForeignDomain: a frame admitted by engine A is copied into engine B, once per unique extent.
    {
        GraphicsEngine engineA({4096U});
        GraphicsEngine engineB({4096U});
        auto producerA = engineA.registerProducer({"a", 0U, 4096U}).value();
        auto producerB = engineB.registerProducer({"b", 0U, 4096U}).value();
        GraphicsFrame frameA = buildAliasedFrame(producerA.context(), 9U);
        assert(engineA.stats().managedBytes == 256U);

        GraphicsImportReport report;
        auto imported = producerB.importFrame(frameA, {}, &report);
        assert(imported);
        const GraphicsFrame frameB = std::move(imported).value();
        // The referenced extent is [0, 144): zValues at 0..64, mask and pixels at 128..144 (one copy).
        assert(!report.sameFrame && report.frames == 1U);
        assert(report.reboundBackings == 0U && report.reboundBytes == 0U);
        assert(report.materializedBackings == 1U && report.copyBytes == 144U);
        assert(report.materializedFor(GraphicsMaterializeReason::ForeignDomain) == 1U);
        assert(report.materializedFor(GraphicsMaterializeReason::NotShareable) == 0U);
        assert(allBackingsInDomain(frameB, producerB.context().domainId()));
        const GraphicsSpan<std::uint8_t> zBytesB =
            samplesOf(frameB, frameB.ranges()[0].payload.z.samples);
        const GraphicsSpan<std::uint8_t> maskBytesB =
            samplesOf(frameB, frameB.ranges()[0].payload.z.validity);
        assert(zBytesB.allocation() == frameB.images()[0].payload.pixels.allocation());
        assert(maskBytesB.data() == frameB.images()[0].payload.pixels.data());
        {
            const GraphicsSpan<std::uint8_t> zBytesA =
                samplesOf(frameA, frameA.ranges()[0].payload.z.samples);
            const GraphicsSpan<std::uint8_t> maskBytesA =
                samplesOf(frameA, frameA.ranges()[0].payload.z.validity);
            assert(zBytesB.allocation() != zBytesA.allocation());
            const auto* zA = reinterpret_cast<const std::byte*>(zBytesA.data());
            const auto* maskA = reinterpret_cast<const std::byte*>(maskBytesA.data());
            const auto* zB = reinterpret_cast<const std::byte*>(zBytesB.data());
            const auto* maskB = reinterpret_cast<const std::byte*>(maskBytesB.data());
            assert(maskB - zB == maskA - zA && maskB - zB == 128);
            assert(std::memcmp(zA, zB, 64U) == 0 && std::memcmp(maskA, maskB, 16U) == 0);
        }
        assert(zBytesB.allocation()->capacity() == 144U);
        assert(engineA.stats().managedBytes == 256U);
        const GraphicsEngineStats statsB = engineB.stats();
        assert(statsB.publishedBytes == 144U && statsB.managedBytes == 144U);
        assert(statsB.imports.materializedBackings == 1U && statsB.imports.copyBytes == 144U);
        assert(statsB.imports.materializedByReason[static_cast<std::size_t>(GraphicsMaterializeReason::ForeignDomain)] == 1U);

        // The copy is independent of A: releasing A's frame does not touch B.
        frameA = {};
        assert(engineA.stats().publishedBytes == 0U && engineA.stats().managedBytes == engineA.stats().idleBytes);
        const float* const zValuesB = reinterpret_cast<const float*>(zBytesB.data());
        assert(zValuesB[0] == 1.5F && zValuesB[15] == 16.5F);
        assert(maskBytesB.data()[0] == static_cast<std::uint8_t>(9U + 128U));
        assert(engineB.stats().managedBytes == 144U);

        // An external backing admitted by A is foreign to B as well, and is copied by its referenced extent.
        auto storage = std::make_shared<ImportExternalStorage>();
        std::fill(reinterpret_cast<std::uint8_t*>(storage->data), reinterpret_cast<std::uint8_t*>(storage->data) + 192U,
                  std::uint8_t{11});
        GraphicsExternalBacking backing = makeGraphicsExternalBacking(storage, storage->data, 192U, 64U).value();
        storage.reset();
        GraphicsFrame externalA;
        {
            GraphicsFrameAssembler builder(producerA.context());
            GraphicsImage image;
            image.pixels = builder.borrow<std::uint8_t>(backing, 64U, 16U).value();
            image.width = 4;
            image.height = 4;
            image.stride = 4;
            image.pixelFormat = GraphicsImagePixelFormat::Mono8;
            builder.addImage("ext", std::move(image));
            externalA = std::move(builder).publish().value();
        }
        assert(engineA.stats().borrowedBytes == 192U);
        auto externalImported = producerB.importFrame(externalA, {}, &report);
        assert(externalImported && report.materializedBackings == 1U && report.copyBytes == 16U);
        assert(report.materializedFor(GraphicsMaterializeReason::ForeignDomain) == 1U);
        assert(engineB.stats().borrowedBytes == 0U && engineA.stats().borrowedBytes == 192U);
        assert(externalImported.value().images()[0].payload.pixels[0] == 11U);
    }

    // 2. DetachRequested: the caller does not accept a retained Borrowed backing; Adopted still re-binds.
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"detach", 0U, 4096U}).value();
        std::vector<float> samples(16U, 4.0F);
        const float* const samplesData = samples.data();
        const std::size_t adoptedBytes = samples.capacity() * sizeof(float);
        auto owner = std::make_shared<ImportExternalStorage>();
        std::fill(reinterpret_cast<std::uint8_t*>(owner->data), reinterpret_cast<std::uint8_t*>(owner->data) + 192U,
                  std::uint8_t{21});
        const std::weak_ptr<ImportExternalStorage> ownerWatch = owner;
        GraphicsExternalBacking ownerBacking = makeGraphicsExternalBacking(owner, owner->data, 192U, 64U).value();
        owner.reset();
        GraphicsFrame frame;
        {
            GraphicsFrameAssembler builder;
            RangeFrame range;
            range.width = 4;
            range.height = 4;
            GraphicsResourceSamples rangeSamples(builder, "range", {}, 4, 4);
            rangeSamples.add(builder.adopt(std::move(samples)).value(), GraphicsChannelRole::CoordinateC,
                             range.z.samples);
            rangeSamples.add(builder.borrow<std::uint8_t>(ownerBacking, 0U, 16U).value(),
                             GraphicsChannelRole::Validity, range.z.validity);
            builder.addRange("range", std::move(range));
            frame = std::move(builder).publish().value();
        }
        ownerBacking = {};

        GraphicsImportOptions options;
        options.detachBorrowed = true;
        GraphicsImportReport report;
        auto imported = producer.importFrame(frame, options, &report);
        assert(imported);
        const GraphicsFrame detached = std::move(imported).value();
        assert(!report.sameFrame);
        assert(report.reboundBackings == 1U && report.reboundBytes == adoptedBytes);
        assert(report.materializedBackings == 1U && report.copyBytes == 16U);
        assert(report.materializedFor(GraphicsMaterializeReason::DetachRequested) == 1U);
        const GraphicsSpan<std::uint8_t> detachedZ =
            samplesOf(detached, detached.ranges()[0].payload.z.samples);
        const GraphicsSpan<std::uint8_t> detachedMask =
            samplesOf(detached, detached.ranges()[0].payload.z.validity);
        {
            const GraphicsSpan<std::uint8_t> originalMask =
                samplesOf(frame, frame.ranges()[0].payload.z.validity);
            assert(detachedMask.allocation() != originalMask.allocation());
        }
        assert(reinterpret_cast<const float*>(detachedZ.data()) == samplesData);
        assert(detachedMask.data()[0] == 21U);
        assert(allBackingsInDomain(detached, producer.context().domainId()));
        const GraphicsEngineStats stats = engine.stats();
        assert(stats.adoptedBytes == adoptedBytes && stats.borrowedBytes == 0U && stats.publishedBytes == 16U);
        // The detached copy no longer pins the borrowed owner: dropping the original frame releases it.
        assert(!ownerWatch.expired());
        frame = {};
        assert(ownerWatch.expired());
        assert(samplesOf(detached, detached.ranges()[0].payload.z.validity).data()[15] == 21U);
    }

    // 3a. UnattributedBorrow: two span-only borrows of one owner cannot be attributed to the owner's block, so each
    //     is copied as its own extent: only the borrowed bytes are charged, never the rest of the owner's buffer.
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"unattributed", 0U, 4096U}).value();
        auto owner = std::make_shared<std::vector<std::uint8_t>>(64U, std::uint8_t{40});
        const std::weak_ptr<std::vector<std::uint8_t>> ownerWatch = owner;
        for (std::size_t index = 0; index < owner->size(); ++index) (*owner)[index] = static_cast<std::uint8_t>(index);
        GraphicsFrame frame;
        {
            GraphicsFrameAssembler builder;
            for (const std::size_t offset : {std::size_t{0}, std::size_t{32}})
            {
                GraphicsImage image;
                image.pixels = builder.borrow<std::uint8_t>(owner, owner->data() + offset, 16U, GraphicsBorrow::Immutable).value();
                image.width = 4;
                image.height = 4;
                image.stride = 4;
                image.pixelFormat = GraphicsImagePixelFormat::Mono8;
                builder.addImage(offset == 0U ? "first" : "second", std::move(image));
            }
            frame = std::move(builder).publish().value();
        }
        owner.reset();
        for (const bool detach : {false, true})
        {
            GraphicsImportOptions options;
            options.detachBorrowed = detach;
            GraphicsImportReport report;
            auto imported = producer.importFrame(frame, options, &report);
            assert(imported && !report.sameFrame);
            assert(report.reboundBackings == 0U && report.reboundBytes == 0U);
            assert(report.materializedBackings == 2U && report.copyBytes == 32U);
            assert(report.materializedFor(GraphicsMaterializeReason::UnattributedBorrow) == 2U);
            assert(report.materializedFor(GraphicsMaterializeReason::DetachRequested) == 0U);
            const GraphicsFrame copy = std::move(imported).value();
            assert(copy.images()[0].payload.pixels[0] == 0U && copy.images()[1].payload.pixels[0] == 32U);
            assert(copy.images()[1].payload.pixels[15] == 47U);
            assert(allBackingsInDomain(copy, producer.context().domainId()));
            assert(engine.stats().borrowedBytes == 0U && engine.stats().adoptedBytes == 0U);
            assert(engine.stats().publishedBytes == 32U);
        }
        // The Local frame still pins the owner; the copies do not.
        assert(!ownerWatch.expired());
        frame = {};
        assert(ownerWatch.expired());
        assert(engine.stats().publishedBytes == 0U);
    }

    // 3. NotShareable: a Shared context needs mapping-backed storage, so a heap or Local backing is copied.
    {
        GraphicsEngine engine({1U << 20U});
        auto producer = engine.registerProducer({"shared", 0U, 1U << 20U}).value();
        GraphicsFrameContext sharedContext = graphics_backend_detail::SharedArenaAccess::createSharedContext(producer);
        const GraphicsFrame localFrame = buildAliasedFrame(GraphicsFrameContext::local(), 17U);
        GraphicsImportReport report;
        auto imported = importGraphicsFrame(sharedContext, localFrame, {}, &report);
        assert(imported);
        const GraphicsFrame sharedFrame = std::move(imported).value();
        assert(report.reboundBackings == 0U && report.materializedBackings == 1U && report.copyBytes == 144U);
        assert(report.materializedFor(GraphicsMaterializeReason::NotShareable) == 1U);
        const auto* sharedAllocation = dynamic_cast<const GraphicsSharedAllocation*>(
            sharedFrame.images()[0].payload.pixels.allocation().get());
        assert(sharedAllocation != nullptr);
        assert(engine.stats().mappedRegions == 1U);
        // A heap block of the same engine is not shareable either; a shared frame is already admitted.
        const GraphicsFrame heapFrame = buildAliasedFrame(producer.context(), 23U);
        imported = importGraphicsFrame(sharedContext, heapFrame, {}, &report);
        assert(imported && report.materializedFor(GraphicsMaterializeReason::NotShareable) == 1U);
        imported = importGraphicsFrame(sharedContext, sharedFrame, {}, &report);
        assert(imported && report.sameFrame && report.materializedBackings == 0U && report.reboundBackings == 0U);
        // The producer's own heap context re-binds a Local frame but would take the shared frame as admitted.
        imported = producer.importFrame(sharedFrame, {}, &report);
        assert(imported && report.sameFrame && report.materializedBackings == 0U);
    }
}

void importFrameRefusalsAreTypedAndLeaveNothingCharged()
{
    const auto assertNothingAdmitted = [](const GraphicsFrame& frame) { assert(allBackingsInDomain(frame, 0U)); };
    const auto assertNothingCharged = [](GraphicsEngine& engine) {
        const GraphicsEngineStats stats = engine.stats();
        assert(stats.adoptedBytes == 0U && stats.borrowedBytes == 0U && stats.writableBytes == 0U);
        assert(stats.publishedBytes == 0U && stats.managedBytes == stats.idleBytes);
        assert(stats.imports.frames == 0U);
    };

    // Capacity: the second of two backings does not fit, and the first is not left admitted.
    {
        GraphicsEngine engine({300U});
        auto producer = engine.registerProducer({"cap", 0U, 300U}).value();
        const GraphicsFrame frame = buildAliasedFrame(GraphicsFrameContext::local(), 1U);
        GraphicsFrame twoBackings;
        {
            GraphicsFrameAssembler builder;
            builder.revise(frame);
            builder.addImage("second", makeMonoImage(builder, 16, 8, 2U)); // 128 more bytes: 384 > 300
            twoBackings = std::move(builder).publish().value();
        }
        GraphicsImportReport report;
        report.reboundBytes = 99U;
        assert(producer.importFrame(twoBackings, {}, &report).error() == GraphicsFrameError::Capacity);
        assert(report.reboundBytes == 0U && report.frames == 0U);
        assertNothingAdmitted(twoBackings);
        assertNothingCharged(engine);
        // Materialization capacity: a foreign frame larger than the producer budget is refused cleanly.
        GraphicsEngine foreign({4096U});
        auto foreignProducer = foreign.registerProducer({"f", 0U, 4096U}).value();
        const GraphicsFrame foreignFrame = buildAliasedFrame(foreignProducer.context(), 4U);
        GraphicsEngine tinyEngine({100U});
        auto tinyProducer = tinyEngine.registerProducer({"s", 0U, 100U}).value();
        assert(tinyProducer.importFrame(foreignFrame).error() == GraphicsFrameError::Capacity);
        assertNothingCharged(tinyEngine);
        assert(foreign.stats().managedBytes == 256U);
    }

    // Allocation: a refused admission record or storage grant, with every rebind candidate left unadmitted.
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"alloc", 0U, 4096U}).value();
        const GraphicsFrame localFrame = buildAliasedFrame(GraphicsFrameContext::local(), 5U);
        {
            graphics_backend_testing::ScopedAllocationFailure failAlloc;
            assert(producer.importFrame(localFrame).error() == GraphicsFrameError::Allocation);
        }
        assertNothingAdmitted(localFrame);
        assertNothingCharged(engine);

        GraphicsEngine foreign({4096U});
        auto foreignProducer = foreign.registerProducer({"f", 0U, 4096U}).value();
        const GraphicsFrame foreignFrame = buildAliasedFrame(foreignProducer.context(), 6U);
        // A mixed frame: the Local image would be re-bound, the foreign range copied; the copy fails first
        // and the re-bind that would have succeeded is never committed.
        GraphicsFrame mixed;
        {
            GraphicsFrameAssembler builder;
            builder.revise(foreignFrame);
            builder.addImage("local-img", makeMonoImage(builder, 4, 4, 8U));
            mixed = std::move(builder).publish().value();
        }
        const GraphicsAllocation* const localBacking = mixed.images().back().payload.pixels.allocation().get();
        assert(localBacking->domainId() == 0U);
        {
            graphics_backend_testing::ScopedAllocationFailure failAlloc;
            assert(producer.importFrame(mixed).error() == GraphicsFrameError::Allocation);
        }
        assert(localBacking->domainId() == 0U);
        assertNothingCharged(engine);
    }

    // Capacity at the commit: the copy fits, the re-bind does not, and the finished copy is released again.
    {
        GraphicsEngine foreign({4096U});
        auto foreignProducer = foreign.registerProducer({"f", 0U, 4096U}).value();
        const GraphicsFrame foreignFrame = buildAliasedFrame(foreignProducer.context(), 4U);
        GraphicsFrame mixed;
        {
            GraphicsFrameAssembler builder;
            builder.revise(foreignFrame);
            builder.addImage("local-img", makeMonoImage(builder, 16, 8, 8U)); // 128 bytes to re-bind
            mixed = std::move(builder).publish().value();
        }
        const GraphicsAllocation* const localBacking = mixed.images().back().payload.pixels.allocation().get();
        GraphicsEngine tight({200U});
        auto tightProducer = tight.registerProducer({"t", 0U, 200U}).value();
        GraphicsImportReport report;
        assert(tightProducer.importFrame(mixed, {}, &report).error() == GraphicsFrameError::Capacity);
        assert(report.frames == 0U && report.materializedBackings == 0U && report.copyBytes == 0U);
        assert(localBacking->domainId() == 0U);
        assertNothingCharged(tight);
        // The same frame imports once the budget holds both: 144 copied bytes plus 128 re-bound bytes.
        GraphicsEngine roomy({512U});
        auto roomyProducer = roomy.registerProducer({"r", 0U, 512U}).value();
        auto imported = roomyProducer.importFrame(mixed, {}, &report);
        assert(imported && !report.sameFrame && report.reboundBytes == 128U && report.copyBytes == 144U);
        assert(roomy.stats().managedBytes == 272U && roomy.stats().adoptedBytes == 128U);
    }

    // Too many distinct backings for the stack table: refused before anything is acquired.
    {
        GraphicsEngine engine({1U << 20U});
        auto producer = engine.registerProducer({"many", 0U, 1U << 20U}).value();
        GraphicsFrame many;
        {
            GraphicsFrameAssembler builder;
            for (std::size_t index = 0; index <= kGraphicsImportMaxBackings; ++index)
            {
                builder.addImage("image-" + std::to_string(index), makeMonoImage(builder, 1, 1, 1U));
            }
            many = std::move(builder).publish().value();
        }
        assert(producer.importFrame(many).error() == GraphicsFrameError::Capacity);
        assertNothingAdmitted(many);
        assertNothingCharged(engine);
    }

    // InvalidInput: an empty handle, and an all-or-nothing re-bind set that includes a foreign claim.
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"invalid", 0U, 4096U}).value();
        assert(producer.importFrame(GraphicsFrame{}).error() == GraphicsFrameError::InvalidInput);
        GraphicsEngine other({4096U});
        auto otherProducer = other.registerProducer({"other", 0U, 4096U}).value();
        const GraphicsFrame localFrame = buildAliasedFrame(GraphicsFrameContext::local(), 7U);
        auto storage = std::make_shared<ImportExternalStorage>();
        GraphicsExternalBacking backing = makeGraphicsExternalBacking(storage, storage->data, 192U, 64U).value();
        GraphicsFrame claimedByOther;
        {
            GraphicsFrameAssembler builder(otherProducer.context());
            GraphicsImage image;
            image.pixels = builder.borrow<std::uint8_t>(backing, 0U, 16U).value();
            image.width = 4;
            image.height = 4;
            image.stride = 4;
            image.pixelFormat = GraphicsImagePixelFormat::Mono8;
            builder.addImage("claimed", std::move(image));
            claimedByOther = std::move(builder).publish().value();
        }
        const GraphicsAllocationRef localRef = localFrame.images()[0].payload.pixels.allocation();
        const GraphicsAllocationRef foreignRef = claimedByOther.images()[0].payload.pixels.allocation();
        const std::array<const GraphicsAllocationRef*, 2> set{&localRef, &foreignRef};
        assert(producer.context().rebindExternal(set.data(), set.size()).error() == GraphicsFrameError::InvalidInput);
        assert(localRef->domainId() == 0U && foreignRef->domainId() == otherProducer.context().domainId());
        assertNothingCharged(engine);
        const std::array<const GraphicsAllocationRef*, 1> one{&localRef};
        assert(producer.context().rebindExternal(one.data(), one.size()).value() == 256U);
        assert(localRef->domainId() == producer.context().domainId());
    }

    // Disconnected: a moved-from producer, a shut-down engine (even for an already-admitted frame), and a
    // context whose producer was unregistered. None of them falls back to an unmanaged frame.
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"gone", 0U, 4096U}).value();
        const GraphicsFrame admitted = buildAliasedFrame(producer.context(), 1U);
        const GraphicsFrame localFrame = buildAliasedFrame(GraphicsFrameContext::local(), 2U);
        GraphicsFrameContext contextCopy = producer.context();
        GraphicsProducer movedTo(std::move(producer));
        assert(producer.importFrame(localFrame).error() == GraphicsFrameError::Disconnected);
        assertNothingAdmitted(localFrame);
        movedTo = GraphicsProducer();
        assert(importGraphicsFrame(contextCopy, localFrame).error() == GraphicsFrameError::Disconnected);
        assert(importGraphicsFrame(contextCopy, admitted).error() == GraphicsFrameError::Disconnected);
        assertNothingAdmitted(localFrame);
    }
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"down", 0U, 4096U}).value();
        const GraphicsFrame admitted = buildAliasedFrame(producer.context(), 1U);
        const GraphicsFrame localFrame = buildAliasedFrame(GraphicsFrameContext::local(), 2U);
        assert(producer.importFrame(admitted));
        const std::size_t imports = engine.stats().imports.frames;
        engine.beginShutdown();
        assert(!producer.isActive());
        assert(producer.importFrame(admitted).error() == GraphicsFrameError::Disconnected);
        assert(producer.importFrame(localFrame).error() == GraphicsFrameError::Disconnected);
        assertNothingAdmitted(localFrame);
        assert(engine.stats().imports.frames == imports);
    }
}

void importedFrameRetainedOutsideViewerSurvivesProducerAndEngineTeardown()
{
    const auto buildInputs = [](GraphicsProducer& foreignProducer, std::weak_ptr<ImportExternalStorage>& storageWatch,
                                std::weak_ptr<std::vector<std::uint8_t>>& ownerWatch) {
        std::vector<GraphicsFrame> inputs;
        inputs.push_back(buildAliasedFrame(GraphicsFrameContext::local(), 31U));
        inputs.push_back(buildAliasedFrame(foreignProducer.context(), 32U));
        auto storage = std::make_shared<ImportExternalStorage>();
        storageWatch = storage;
        GraphicsExternalBacking backing = makeGraphicsExternalBacking(storage, storage->data, 192U, 64U).value();
        storage.reset();
        auto owner = std::make_shared<std::vector<std::uint8_t>>(16U, std::uint8_t{33});
        ownerWatch = owner;
        GraphicsFrameAssembler builder;
        GraphicsImage tokenImage;
        tokenImage.pixels = builder.borrow<std::uint8_t>(backing, 0U, 16U).value();
        tokenImage.width = 4;
        tokenImage.height = 4;
        tokenImage.stride = 4;
        tokenImage.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("token", std::move(tokenImage));
        GraphicsImage ownerImage;
        ownerImage.pixels =
            builder.borrow<std::uint8_t>(owner, owner->data(), 16U, GraphicsBorrow::Immutable).value();
        ownerImage.width = 4;
        ownerImage.height = 4;
        ownerImage.stride = 4;
        ownerImage.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("owner", std::move(ownerImage));
        inputs.push_back(std::move(builder).publish().value());
        return inputs;
    };

    for (const bool engineDiesFirst : {false, true})
    {
        GraphicsEngine foreignEngine({4096U});
        auto foreignProducer = foreignEngine.registerProducer({"foreign", 0U, 4096U}).value();
        std::weak_ptr<ImportExternalStorage> storageWatch;
        std::weak_ptr<std::vector<std::uint8_t>> ownerWatch;
        auto inputs = buildInputs(foreignProducer, storageWatch, ownerWatch);

        auto engine = std::make_unique<GraphicsEngine>(GraphicsEngine::Config{4096U});
        auto producer = std::make_unique<GraphicsProducer>(
            engine->registerProducer({"retained", 0U, 4096U}).value());
        GraphicsImportReport total;
        std::vector<GraphicsFrame> retained;
        for (const GraphicsFrame& input : inputs)
        {
            GraphicsImportReport report;
            auto imported = producer->importFrame(input, {}, &report);
            assert(imported);
            retained.push_back(std::move(imported).value());
            total += report;
        }
        // Local block (256) and token backing (192) re-bound; A's foreign block (144) and the span-only owner
        // borrow (16) copied.
        assert(total.reboundBackings == 2U && total.materializedBackings == 2U && total.copyBytes == 144U + 16U);
        assert(total.materializedFor(GraphicsMaterializeReason::ForeignDomain) == 1U);
        assert(total.materializedFor(GraphicsMaterializeReason::UnattributedBorrow) == 1U);
        inputs.clear();
        assert(!storageWatch.expired() && ownerWatch.expired());
        const std::size_t retainedBytes = engine->stats().managedBytes;
        assert(retainedBytes == 256U + 144U + 192U + 16U);

        // No viewer anywhere: the producer goes away and the retained frames keep their charge.
        const GraphicsEngineStats before = engine->stats();
        producer.reset();
        assert(engine->stats().managedBytes == retainedBytes);
        assert(engine->stats().activeProducers == 0U);
        assert(before.adoptedBytes == 256U && before.borrowedBytes == 192U && before.publishedBytes == 144U + 16U);

        if (engineDiesFirst)
        {
            engine.reset();
            // Retained frames stay readable after the engine is gone; the last release frees the owners.
            assert(retained[0].images()[0].payload.pixels[0] == static_cast<std::uint8_t>(31U + 128U));
            assert(retained[2].images()[0].payload.pixels[0] == 0U && retained[2].images()[1].payload.pixels[0] == 33U);
            assert(!storageWatch.expired() && ownerWatch.expired());
            retained.clear();
        }
        else
        {
            while (retained.size() > 1U)
            {
                retained.pop_back();
            }
            assert(engine->stats().managedBytes < retainedBytes);
            retained.clear();
            const GraphicsEngineStats after = engine->stats();
            assert(after.managedBytes == after.idleBytes);
            assert(after.adoptedBytes == 0U && after.borrowedBytes == 0U && after.publishedBytes == 0U);
            assert(after.writableBytes == 0U && after.producers.empty());
            assert(after.imports.reboundBackings == 2U && after.imports.materializedBackings == 2U);
        }
        assert(storageWatch.expired() && ownerWatch.expired());
    }
}

void importFrameConcurrentClaimsStayAllOrNothing()
{
    // Two engines import frames that share two Local backings in opposite orders, so claims can interleave.
    // Whatever each import returns, a failed import leaves nothing admitted in its engine and nothing charged,
    // and after every holder is gone both engines account zero.
    GraphicsEngine engineA({8192U});
    GraphicsEngine engineB({8192U});
    auto producerA = engineA.registerProducer({"a", 0U, 8192U}).value();
    auto producerB = engineB.registerProducer({"b", 0U, 8192U}).value();
    const std::uint64_t domainA = producerA.context().domainId();
    const std::uint64_t domainB = producerB.context().domainId();
    std::size_t bothFailed = 0;
    std::size_t oneWon = 0;
    for (int round = 0; round < 300; ++round)
    {
        GraphicsFrame frameXY;
        GraphicsFrame frameYX;
        {
            GraphicsFrameAssembler builder;
            GraphicsImage x = makeMonoImage(builder, 8, 8, 1U);
            GraphicsImage y = makeMonoImage(builder, 8, 8, 2U);
            GraphicsFrameAssembler first;
            first.addImage("x", x).addImage("y", y);
            frameXY = std::move(first).publish().value();
            GraphicsFrameAssembler second;
            second.addImage("y", y).addImage("x", x);
            frameYX = std::move(second).publish().value();
        }
        GraphicsResult<GraphicsFrame> resultA(GraphicsFrameError::None);
        GraphicsResult<GraphicsFrame> resultB(GraphicsFrameError::None);
        GraphicsImportReport reportA;
        GraphicsImportReport reportB;
        std::atomic<int> ready{0};
        const auto sync = [&ready] {
            ready.fetch_add(1);
            while (ready.load() < 2) std::this_thread::yield();
        };
        std::thread threadB([&] {
            sync();
            resultB = producerB.importFrame(frameYX, {}, &reportB);
        });
        sync();
        resultA = producerA.importFrame(frameXY, {}, &reportA);
        threadB.join();

        for (const bool isA : {true, false})
        {
            const GraphicsResult<GraphicsFrame>& result = isA ? resultA : resultB;
            const GraphicsImportReport& report = isA ? reportA : reportB;
            const std::uint64_t domain = isA ? domainA : domainB;
            const GraphicsEngineStats stats = (isA ? engineA : engineB).stats();
            if (result)
            {
                assert(allBackingsInDomain(result.value(), domain));
                assert(report.reboundBackings + report.materializedBackings == 2U);
            }
            else
            {
                assert(result.error() == GraphicsFrameError::InvalidInput);
                assert(stats.adoptedBytes == 0U && stats.borrowedBytes == 0U && stats.writableBytes == 0U);
                assert(!anyBackingInDomain(frameXY, domain));
            }
        }
        if (!resultA && !resultB) ++bothFailed;
        else if (!resultA || !resultB) ++oneWon;
        resultA = GraphicsFrameError::None;
        resultB = GraphicsFrameError::None;
        frameXY = {};
        frameYX = {};
        for (GraphicsEngine* engine : {&engineA, &engineB})
        {
            const GraphicsEngineStats stats = engine->stats();
            assert(stats.adoptedBytes == 0U && stats.borrowedBytes == 0U && stats.publishedBytes == 0U);
            assert(stats.writableBytes == 0U && stats.managedBytes == stats.idleBytes);
        }
    }
    static_cast<void>(bothFailed);
    static_cast<void>(oneWon);
}

} // namespace

/** A frame filled in engine memory is managed from the start and charged as one block. */
void addedResourcesFillEngineMemory()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"creation", 0U, 4096U}).value();
    GraphicsFrameBuilder builder(producer.context());
    const std::array<std::uint8_t, 4> pixels{1U, 2U, 3U, 4U};
    builder.addImage("image", {pixels.data(), 2, 2, GraphicsImagePixelFormat::Mono8});
    const auto range = builder.addRange("range", 4, 4);
    const auto z = range.addZ<float>();
    assert(z.data() != nullptr);
    std::fill_n(z.data(), 16U, 2.0F);
    auto frame = builder.publish();
    assert(frame && frame.value().firstImage()->payload.pixels[3] == 4U);
    const auto& allocation =
        samplesOf(frame.value(), frame.value().firstRange()->payload.z.samples).allocation();
    assert(allocation->origin() == GraphicsAllocationOrigin::Managed);
    assert(frame.value().firstImage()->payload.pixels.allocation().get() == allocation.get());

    GraphicsFrameBuilder large(producer.context());
    const auto largeRange = large.addRange("range", 64, 64);
    const auto largeZ = largeRange.addZ<float>();
    assert(!largeRange && largeZ.data() == nullptr);
    assert(large.publish().error() == GraphicsFrameError::Capacity);
}

int main()
{
    addedResourcesFillEngineMemory();
    headlessConstruction();
    reservationChecksLiveChargeAndTrimsIdle();
    reservationTrimFreesBrokerBacking();
    brokerAllocationFailureAfterEvictionReportsFreed();
    adaptiveBudgetConstraintsAndLifecycle();
    adaptiveLocalReusePreservesReservations();
    adaptiveFloorDoesNotClampSampledBudget();
    adaptiveExternalAttributionAndRollback();
    adaptiveSamplerObservesInFlightFactory();
    adaptiveSampleCannotReopenSpentRoom();
    adaptiveBrokerBudgetEventsWithoutBackings();
    adaptiveFloorLowerCoveringSampleDoesNotReclaim();
    adaptiveFloorAdmissionWithoutSampleOrCriticalPressure();
    adaptiveReclaimTargetBoundsArenaTrim();
    adaptiveSupportMatchesSharedProvisioning();
    adaptiveSharedBackingCommitment();
    adaptiveNativeSamplerSmoke();
#if defined(_WIN32) || defined(__linux__)
    adaptiveDeniedRegrantStopsAtTheIdleCandidate();
    adaptiveBrokerRetireBoundedByLiveExcess();
#endif
#if defined(__linux__)
    adaptiveBackingStoreExhaustion();
#endif
    localWorksWithNoEngine();
    managedConstructionWithNoFallback();
    eachTypedError();
    producerBudgetIsolationAndTrimming();
    disjointAndOverlappingSpansCountedOnce();
    multipleAllocationsInOneFrame();
    poolReuseWithGenerationChange();
    retiredIdleBlocksCounted();
    sharedFramesAcrossTwoViewers();
    abortedBuilderReturnsBlocks();
    shutdownWithRetainedFrameAndLateRelease();
    concurrentProducersAndShutdownQuiescence();
    concurrentAllocationWithForcedFailureRollback();
    externalBackingTokenOncePerBlockAccountingAndRefusals();
    managedPublishDomainCheck();
    sharedAllocationLifecycleAndReadOnlyViews();
    mappedBudgetAccountingAndTrimming();
    shutdownWithRetainedSharedAndReadOnlyViews();
    mixedHeapAndSharedRealizationsInSameArena();
    importFrameRebindsWithoutCopyAndChargesOnce();
    importFrameMaterializesForOwnershipAndShareability();
    importFrameRefusalsAreTypedAndLeaveNothingCharged();
    importedFrameRetainedOutsideViewerSurvivesProducerAndEngineTeardown();
    importFrameConcurrentClaimsStayAllOrNothing();
    return 0;
}
