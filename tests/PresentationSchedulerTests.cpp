#include "engine/presentation/PresentationScheduler.h"
#include "engine/GraphicsFrameBuilder.h"

#include <QElapsedTimer>
#include <QtTest/QtTest>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
thread_local bool countAllocations = false;
thread_local std::size_t allocationCount = 0;
}

void* operator new(std::size_t size)
{
    if (countAllocations) ++allocationCount;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

using graphics::presentation::PresentationScheduler;

namespace
{
constexpr std::uint64_t kMiB = 1024ull * 1024ull;

std::shared_ptr<const std::uint8_t> makeStorage()
{
    return std::shared_ptr<const std::uint8_t>(
        new std::uint8_t[1], std::default_delete<std::uint8_t[]>());
}

GraphicsSpan<std::uint8_t> makeSizedSpan(
    const std::uint64_t declaredBytes,
    std::shared_ptr<const std::uint8_t> storage = {})
{
    auto owner = storage ? std::move(storage) : makeStorage();
    const auto* data = owner.get();
    const std::size_t size = static_cast<std::size_t>((std::max)(declaredBytes, std::uint64_t(64)));
    GraphicsFrameBuilder builder;
    return builder.borrow<std::uint8_t>(std::move(owner), data, size, GraphicsBorrow::Immutable).value();
}

void addSizedImage(
    GraphicsFrameBuilder& builder,
    const char* id,
    const GraphicsSpan<std::uint8_t>& span)
{
    GraphicsImage image;
    image.pixels = span;
    image.width = 2;
    image.height = 2;
    image.stride = 8;
    image.pixelFormat = GraphicsImagePixelFormat::RGB24;
    builder.addImage(id, std::move(image), id);
}

GraphicsPresentationFrame sizedFrame(
    const std::uint64_t index,
    std::string source,
    const GraphicsSpan<std::uint8_t>& span)
{
    GraphicsFrameBuilder builder;
    addSizedImage(builder, "image", span);
    builder.content().metadata.frameIndex = index;
    GraphicsPresentationFrame frame;
    frame.payload = std::move(builder).publish().value();
    frame.sourceId = std::move(source);
    return frame;
}

GraphicsPresentationFrame sizedFrame(
    const std::uint64_t index,
    std::string source = {},
    const std::uint64_t declaredBytes = 64,
    std::shared_ptr<const std::uint8_t> storage = {})
{
    return sizedFrame(index, std::move(source), makeSizedSpan(declaredBytes, std::move(storage)));
}

GraphicsPresentationFrame frameFor(const std::uint64_t index, std::string source = {})
{
    return sizedFrame(index, std::move(source), 64U);
}

GraphicsPresentationConfig configFor(
    const GraphicsDisplayQueuePolicy policy,
    const std::uint32_t frames,
    const std::uint64_t capMiB,
    const std::uint64_t ceilingMiB = 2048)
{
    GraphicsPresentationConfig config;
    config.policy = policy;
    config.maxPendingFrames = frames;
    config.maxPendingBytes = capMiB * kMiB;
    config.hardFrameCeiling = ceilingMiB * kMiB;
    return config;
}

std::optional<PresentationScheduler::Item> takeAndRelease(
    PresentationScheduler& scheduler,
    const PresentationScheduler::WakeClass cls)
{
    auto item = scheduler.take(cls);
    if (item)
    {
        scheduler.releaseInFlight(*item);
    }
    return item;
}

struct WakeLog
{
    void record(const PresentationScheduler::WakeClass cls)
    {
        std::lock_guard<std::mutex> lock(mutex);
        calls.push_back(cls);
    }

    [[nodiscard]] std::size_t count(const PresentationScheduler::WakeClass cls) const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return static_cast<std::size_t>(std::count(calls.begin(), calls.end(), cls));
    }

    mutable std::mutex mutex;
    std::vector<PresentationScheduler::WakeClass> calls;
};

template <typename Predicate>
bool waitUntil(Predicate predicate, const int timeoutMs = 2000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs)
    {
        QTest::qWait(1);
    }
    return predicate();
}

bool useCapacityOne(PresentationScheduler& scheduler)
{
    GraphicsPresentationConfig config;
    config.policy = GraphicsDisplayQueuePolicy::Ordered;
    config.maxPendingFrames = 1;
    return scheduler.setConfig(config);
}

/** Owns one scheduler and tears it down through its required shutdown path. */
class SchedulerHarness final
{
public:
    SchedulerHarness()
        : scheduler([this](const PresentationScheduler::WakeClass cls) { wakes.record(cls); }, counters)
    {
    }

    ~SchedulerHarness()
    {
        std::vector<PresentationScheduler::Item> cancelled;
        scheduler.shutdown(cancelled);
    }

    SchedulerHarness(const SchedulerHarness&) = delete;
    SchedulerHarness& operator=(const SchedulerHarness&) = delete;

    WakeLog wakes;
    std::shared_ptr<graphics::PresentationPaintCounters> counters = std::make_shared<graphics::PresentationPaintCounters>();
    PresentationScheduler scheduler;
};

class PresentationSchedulerTests final : public QObject
{
    Q_OBJECT

private slots:
    void parityOrderedWorkerCapacityOne();
    void parityGuiDrainFifo();
    void guiSnapshotDrainIsBounded();
    void guiNeverJumpsQueuedWorkerItems();
    void configuredGuiSyncRejectsOnlyAboveCeiling();
    void configuredGuiDrainsPastWaitingTicket();
    void configuredGuiWaitsBehindStrictFence();
    void guiOrderedDefersBehindNonHeadStrict();
    void fencedGuiOrderedRejectsBehindWaitingTicket();
    void parityGuiRejectPausedFull();
    void parityStrictSharesSlot();
    void parityLatestCoalesceKeepsOrder();
    void parityAlternation();
    void noCallbackUnderLock();
    void onePostedWakePerClassUnderStall();
    void shutdownWakesAllWaiters();
    void cancelledItemsDestroyedOutsideLock();
    void capsCountAndBytes();
    void configBoundsMatchPublicContract();
    void effectiveDepthTable127MP();
    void latestReplaceUsesDistinctAfter();
    void latestReplaceGrowthRejectedKeepsOld();
    void latestReplaceTransientPeakRecorded();
    void newcomerNeverEvicts();
    void admissionMatchesFrameBands();
    void unlimitedCeilingAdmitsLargeFrames();
    void oversizeExclusiveWhenEmpty();
    void oversizeRejectedWhenNotEmpty();
    void oversizeAboveCeilingRejected();
    void sharedStorageCountedOnce();
    void sharedSlicesAndExclusiveZeroCredit();
    void latestSlotsAreNotBoundedByFifoDepth();
    void paintCountersStayStableAndReset();
    void sharedStoragePendingAndCurrentNotDoubleSubtracted();
    void ticketOrderFifoAmongWaiters();
    void strictTicketOrderNoStarvation();
    void strictCapShrinkOversizeCompletesFalse();
    void strictShutdownCompletesFalseOnce();
    void configEpochAdmissionImmediate();
    void applyBarrierOrderedToLatestNoReversal();
    void applyBarrierLatestToOrderedNoReversal();
    void perSourceMonotonicMixedExplicit();
    void perSourceMonotonicAfterLatestReplace();
    void capShrinkNoEviction();
    void waiterReevaluatesOnConfigEpoch();
    void waiterWakesOnClear();
    void clearCancelsQueuedAndAdmitsWaiting();
    void reregisterCancelsWaitingAfterStatsReset();
    void currentSourcesRetainSharedBacking();
    void retainedReleaseTransfersSharedPendingWithoutRefusal();
    void managedDomainRejectsLocalPayload();
    void guiDrainCompletesConfigSwitch();
    void waiterSwitchesToLatestOnPolicyChange();
    void explicitLatestUsesByteLedger();
    void waiterOversizeAfterByteCapShrink();
    void readbackPendingUntilBarrierClears();
    void toggle100ConcurrentIngressApplySequenceMonotonic();
    void strictLiveLatestCapDecreaseShutdownReclaimsLeases();
    void latestBurst100NewestWins();
    void orderedBurst100AllAdmittedInOrder();
    void invalidPayloadRejectedNoSlot();
    void unregisteredSourceReportsStatus();
    void vectorAddressReuseCountsNewStorage();
    void latestReplaceSharedCurrentRejected();
    void analysisRetainReleaseBalances();
    void rejectedVectorFramesDoNotRetainOwners();
    void countedAllocationRetainsOwnerUntilReleased();
    void inFlightVectorAnalysisNotDoubleCounted();
    void unboundedObservationSlotsNeverCapOrMove();
    void unusedObservationSlotsDoNotCreateRows();
    void warmedContributionPathDoesNotAllocate();
};

void PresentationSchedulerTests::parityOrderedWorkerCapacityOne()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));
    auto& wakes = harness.wakes;

    std::atomic<bool> firstReturned{false};
    std::thread first([&]()
    {
        firstReturned.store(scheduler.submitWorker(
            frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));
    first.join();
    QVERIFY(firstReturned.load());
    QCOMPARE(scheduler.stats().input, std::uint64_t(1U));
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(1U));

    std::atomic<bool> secondReturned{false};
    std::atomic<bool> secondAdmitted{false};
    std::thread second([&]()
    {
        secondAdmitted.store(scheduler.submitWorker(
            frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
        secondReturned.store(true);
    });
    auto cleanup = qScopeGuard([&]()
    {
        std::vector<PresentationScheduler::Item> cancelled;
        scheduler.shutdown(cancelled);
        if (second.joinable())
        {
            second.join();
        }
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QTest::qWait(20); // Confirms the worker is blocked in admission, not a timed assert.
    QVERIFY(!secondReturned.load());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    const auto firstItem = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(firstItem.has_value());
    QCOMPARE(firstItem->frame.payload.metadata().frameIndex, std::uint64_t(1U));
    QTRY_VERIFY_WITH_TIMEOUT(secondReturned.load(), 2000);
    second.join();
    QVERIFY(secondAdmitted.load());
    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));

    scheduler.rearm();
    const auto secondItem = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(secondItem.has_value());
    QCOMPARE(secondItem->frame.payload.metadata().frameIndex, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().input, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::parityGuiDrainFifo()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;

    std::atomic<bool> workerAdmitted{false};
    std::thread worker([&]()
    {
        workerAdmitted.store(scheduler.submitWorker(
            frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    });
    worker.join();
    QVERIFY(workerAdmitted.load());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    const auto drained = scheduler.submitGui(
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(drained.submission.admitted());
    QVERIFY(!drained.deferred);
    QVERIFY(!drained.strictClaim.has_value());
    QCOMPARE(drained.applyNow.size(), std::size_t(2U));
    QCOMPARE(drained.applyNow[0].frame.payload.metadata().frameIndex, std::uint64_t(1U));
    QCOMPARE(drained.applyNow[1].frame.payload.metadata().frameIndex, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().input, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::guiSnapshotDrainIsBounded()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b", "c"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, "b", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());

    const auto drained = scheduler.submitGui(sizedFrame(3U, "c", 8U * kMiB),
        PresentationScheduler::Mode::Configured);
    QVERIFY(drained.submission.admitted());
    QCOMPARE(drained.applyNow.size(), std::size_t(3U));
    QCOMPARE(drained.applyNow[0].frame.payload.metadata().frameIndex, std::uint64_t(1U));
    QCOMPARE(drained.applyNow[1].frame.payload.metadata().frameIndex, std::uint64_t(2U));
    QCOMPARE(drained.applyNow[2].frame.payload.metadata().frameIndex, std::uint64_t(3U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));

    // A frame admitted after the snapshot waits for the next wake.
    QVERIFY(scheduler.submitWorker(sizedFrame(4U, "b", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
    const auto next = scheduler.submitGui(sizedFrame(5U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured);
    QVERIFY(next.submission.admitted());
    QCOMPARE(next.applyNow.size(), std::size_t(2U));
    QCOMPARE(next.applyNow[0].frame.payload.metadata().frameIndex, std::uint64_t(4U));
    QCOMPARE(next.applyNow[1].frame.payload.metadata().frameIndex, std::uint64_t(5U));
}

void PresentationSchedulerTests::guiNeverJumpsQueuedWorkerItems()
{
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128, 256)));
        QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured).submission.admitted());
        const auto gui = scheduler.submitGui(sizedFrame(2U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured);
        QVERIFY(gui.submission.admitted());
        QCOMPARE(gui.applyNow.size(), std::size_t(2U));
        QCOMPARE(gui.applyNow[0].frame.payload.metadata().frameIndex, std::uint64_t(1U));
        QCOMPARE(gui.applyNow[1].frame.payload.metadata().frameIndex, std::uint64_t(2U));
    }
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        std::vector<PresentationScheduler::Item> cancelled;
        scheduler.setRegisteredSources({"a", "b"}, cancelled);
        QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128, 256)));
        QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", 8U * kMiB),
            PresentationScheduler::Mode::Configured).submission.admitted());
        const auto gui = scheduler.submitGui(sizedFrame(2U, "b", 8U * kMiB),
            PresentationScheduler::Mode::Configured);
        QVERIFY(gui.submission.admitted());
        QCOMPARE(gui.applyNow.size(), std::size_t(2U));
        QCOMPARE(gui.applyNow[0].frame.payload.metadata().frameIndex, std::uint64_t(1U));
        QCOMPARE(gui.applyNow[1].frame.payload.metadata().frameIndex, std::uint64_t(2U));
    }
}

void PresentationSchedulerTests::configuredGuiSyncRejectsOnlyAboveCeiling()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 1, 64, 128)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", 40U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());

    // The hard ceiling rejects before the snapshot drain and leaves the
    // pending frame untouched.
    const auto oversize = scheduler.submitGui(sizedFrame(2U, "b", 200U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(oversize.submission.status, GraphicsSubmitStatus::Oversize);
    QVERIFY(oversize.applyNow.empty());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().pendingBytes, 40U * kMiB);
    QCOMPARE(scheduler.stats().oversize, std::uint64_t(1U));

    // Above the soft cap but under the ceiling: the drain empties the pending
    // set, so the synchronous frame is applied instead of rejected.
    const auto large = scheduler.submitGui(sizedFrame(3U, "b", 100U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(large.submission.status, GraphicsSubmitStatus::Accepted);
    QCOMPARE(large.applyNow.size(), std::size_t(2U));
    QCOMPARE(large.applyNow[0].frame.payload.metadata().frameIndex, std::uint64_t(1U));
    QCOMPARE(large.applyNow[1].frame.payload.metadata().frameIndex, std::uint64_t(3U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().rejectedCapacity, std::uint64_t(0U));
    for (const auto& item : large.applyNow)
    {
        scheduler.releaseInFlight(item);
    }

    // A synchronous frame supersedes its own source's pending slot.
    QVERIFY(scheduler.submitWorker(sizedFrame(4U, "a", 40U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto replaced = scheduler.submitGui(sizedFrame(5U, "a", 40U * kMiB),
        PresentationScheduler::Mode::Configured);
    // Applied before return, so the result is Accepted; the superseded slot
    // is still handed back and counted as coalesced.
    QCOMPARE(replaced.submission.status, GraphicsSubmitStatus::Accepted);
    QVERIFY(replaced.replaced.has_value());
    QCOMPARE(replaced.replaced->frame.payload.metadata().frameIndex, std::uint64_t(4U));
    QCOMPARE(replaced.applyNow.size(), std::size_t(1U));
    QCOMPARE(replaced.applyNow[0].frame.payload.metadata().frameIndex, std::uint64_t(5U));
    QCOMPARE(scheduler.stats().coalesced, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    scheduler.releaseInFlight(replaced.applyNow[0]);

    // Configured Ordered follows the same rule.
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 64, 128)));
    QVERIFY(scheduler.submitWorker(sizedFrame(6U, {}, 40U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto orderedOversize = scheduler.submitGui(sizedFrame(7U, {}, 200U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(orderedOversize.submission.status, GraphicsSubmitStatus::Oversize);
    QVERIFY(orderedOversize.applyNow.empty());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
    const auto orderedLarge = scheduler.submitGui(sizedFrame(8U, {}, 100U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(orderedLarge.submission.status, GraphicsSubmitStatus::Accepted);
    QCOMPARE(orderedLarge.applyNow.size(), std::size_t(2U));
    QCOMPARE(orderedLarge.applyNow[0].frame.payload.metadata().frameIndex, std::uint64_t(6U));
    QCOMPARE(orderedLarge.applyNow[1].frame.payload.metadata().frameIndex, std::uint64_t(8U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::configuredGuiDrainsPastWaitingTicket()
{
    // A worker waiting for a FIFO credit is not admitted yet. A not-paused GUI
    // frame drains the backlog and applies without taking that credit, under
    // either configured policy.
    for (const auto policy : {GraphicsDisplayQueuePolicy::Ordered,
                              GraphicsDisplayQueuePolicy::LatestOnly})
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        QVERIFY(scheduler.setConfig(configFor(policy, 1, 128, 256)));
        QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 8U * kMiB),
            PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
        std::atomic<bool> admitted{false};
        std::thread waiter([&]()
        {
            admitted.store(scheduler.submitWorker(sizedFrame(2U, {}, 8U * kMiB),
                PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
        });
        const bool ticketWaiting = waitUntil(
            [&]() { return scheduler.waitingTicketCount() == 1U; });

        const auto gui = scheduler.submitGui(sizedFrame(3U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured);
        waiter.join();
        QVERIFY(ticketWaiting);
        QCOMPARE(gui.submission.status, GraphicsSubmitStatus::Accepted);
        QCOMPARE(gui.applyNow.size(), std::size_t(2U));
        QCOMPARE(gui.applyNow[0].frame.payload.metadata().frameIndex, std::uint64_t(1U));
        QCOMPARE(gui.applyNow[1].frame.payload.metadata().frameIndex, std::uint64_t(3U));
        // The waiting worker takes the freed credit after the GUI frame.
        QVERIFY(admitted.load());
        const auto next = scheduler.take(PresentationScheduler::WakeClass::Fifo);
        QVERIFY(next.has_value());
        QCOMPARE(next->frame.payload.metadata().frameIndex, std::uint64_t(2U));
        QVERIFY(next->admissionSequence > gui.submission.admissionSequence);
        QCOMPARE(scheduler.stats().rejectedCapacity, std::uint64_t(0U));
    }
}

void PresentationSchedulerTests::configuredGuiWaitsBehindStrictFence()
{
    // A queued Strict item fences the view like a pause: a GUI frame is not
    // applied past it, and it is not dropped either.
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128, 256)));
        std::thread strict([&]()
        {
            scheduler.submitWorker(sizedFrame(1U, {}, 8U * kMiB),
                PresentationScheduler::Mode::ExplicitStrict);
        });
        const bool queued = waitUntil([&]() { return scheduler.stats().queueDepth == 1U; });
        const auto gui = scheduler.submitGui(sizedFrame(2U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured);
        const auto depth = scheduler.stats().queueDepth;
        auto head = scheduler.take(PresentationScheduler::WakeClass::Fifo);
        if (head && head->waiter)
        {
            head->waiter->complete(true);
        }
        strict.join();
        QVERIFY(queued);
        QCOMPARE(gui.submission.status, GraphicsSubmitStatus::Accepted);
        QVERIFY(gui.applyNow.empty());
        QVERIFY(!gui.strictClaim.has_value());
        QCOMPARE(depth, std::uint64_t(2U));
        QVERIFY(head.has_value());
        QCOMPARE(head->frame.payload.metadata().frameIndex, std::uint64_t(1U));
        const auto slot = scheduler.take(PresentationScheduler::WakeClass::Latest);
        QVERIFY(slot.has_value());
        QCOMPARE(slot->frame.payload.metadata().frameIndex, std::uint64_t(2U));
    }
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128, 256)));
        std::thread strict([&]()
        {
            scheduler.submitWorker(sizedFrame(1U, {}, 8U * kMiB),
                PresentationScheduler::Mode::ExplicitStrict);
        });
        const bool queued = waitUntil([&]() { return scheduler.stats().queueDepth == 1U; });
        auto gui = scheduler.submitGui(sizedFrame(2U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured);
        if (gui.strictClaim && gui.strictClaim->waiter)
        {
            gui.strictClaim->waiter->complete(true);
        }
        else
        {
            std::vector<PresentationScheduler::Item> cancelled;
            scheduler.shutdown(cancelled);
        }
        strict.join();
        QVERIFY(queued);
        // The GUI call claims the Strict head and defers its own frame.
        QCOMPARE(gui.submission.status, GraphicsSubmitStatus::Accepted);
        QVERIFY(gui.strictClaim.has_value());
        QCOMPARE(gui.strictClaim->frame.payload.metadata().frameIndex, std::uint64_t(1U));
        QVERIFY(gui.deferred);
        QVERIFY(gui.applyNow.empty());
        QVERIFY(scheduler.isPaused());
        QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
        scheduler.resume();
        const auto deferred = scheduler.take(PresentationScheduler::WakeClass::Fifo);
        QVERIFY(deferred.has_value());
        QCOMPARE(deferred->frame.payload.metadata().frameIndex, std::uint64_t(2U));
    }
}

void PresentationSchedulerTests::guiOrderedDefersBehindNonHeadStrict()
{
    // [worker Ordered, worker Strict]: the Strict frame is queued but not at
    // the head. A not-paused GUI Ordered call must not drain past it, under
    // the configured path and the explicit path alike.
    for (const auto mode : {PresentationScheduler::Mode::Configured,
                            PresentationScheduler::Mode::ExplicitOrdered})
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 3, 128, 256)));
        QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured).submission.admitted());
        std::atomic<bool> strictPresented{false};
        std::thread strict([&]()
        {
            const auto result = scheduler.submitWorker(sizedFrame(2U, {}, 8U * kMiB),
                PresentationScheduler::Mode::ExplicitStrict);
            strictPresented.store(result.submission.admitted() && result.completed);
        });
        const bool queued = waitUntil([&]() { return scheduler.stats().queueDepth == 2U; });

        const auto gui = scheduler.submitGui(sizedFrame(3U, {}, 8U * kMiB), mode);
        const auto depth = scheduler.stats().queueDepth;

        // Drain in wake order and complete the Strict waiter when it is taken.
        std::vector<std::uint64_t> order;
        for (int index = 0; index < 3; ++index)
        {
            auto item = scheduler.take(PresentationScheduler::WakeClass::Fifo);
            if (!item)
            {
                break;
            }
            order.push_back(item->frame.payload.metadata().frameIndex);
            if (item->waiter)
            {
                item->waiter->complete(true);
            }
            scheduler.releaseInFlight(*item);
        }
        if (!strictPresented.load())
        {
            std::vector<PresentationScheduler::Item> cancelled;
            scheduler.shutdown(cancelled);
        }
        strict.join();

        QVERIFY(queued);
        QCOMPARE(gui.submission.status, GraphicsSubmitStatus::Accepted);
        QVERIFY(gui.applyNow.empty());
        QVERIFY(!gui.strictClaim.has_value());
        QVERIFY(gui.deferred);
        QCOMPARE(depth, std::uint64_t(3U));
        QCOMPARE(order, (std::vector<std::uint64_t>{1U, 2U, 3U}));
        QVERIFY(strictPresented.load());
    }
}

void PresentationSchedulerTests::fencedGuiOrderedRejectsBehindWaitingTicket()
{
    // Behind a Strict fence in a view that is not paused, a GUI Ordered frame
    // must not take a FIFO credit ahead of a worker that is waiting for one.
    // Covers the Strict frame at the head and behind an Ordered frame.
    for (const bool strictAtHead : {true, false})
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128, 256)));
        const auto submitStrict = [&scheduler]()
        {
            scheduler.submitWorker(sizedFrame(1U, {}, 8U * kMiB),
                PresentationScheduler::Mode::ExplicitStrict);
        };
        std::thread strict;
        std::thread waiter;
        // Release and join every producer even when a check below fails.
        auto join = qScopeGuard([&scheduler, &strict, &waiter]()
        {
            std::vector<PresentationScheduler::Item> cancelled;
            scheduler.shutdown(cancelled);
            if (waiter.joinable()) waiter.join();
            if (strict.joinable()) strict.join();
        });
        if (strictAtHead)
        {
            strict = std::thread(submitStrict);
            QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));
            QVERIFY(scheduler.submitWorker(sizedFrame(2U, {}, 8U * kMiB),
                PresentationScheduler::Mode::Configured).submission.admitted());
        }
        else
        {
            QVERIFY(scheduler.submitWorker(sizedFrame(2U, {}, 8U * kMiB),
                PresentationScheduler::Mode::Configured).submission.admitted());
            strict = std::thread(submitStrict);
        }
        QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 2U; }));
        waiter = std::thread([&scheduler]()
        {
            scheduler.submitWorker(sizedFrame(3U, {}, 8U * kMiB),
                PresentationScheduler::Mode::Configured);
        });
        // Fail on the precondition itself, not on a later rejection mismatch.
        QVERIFY2(waitUntil([&]() { return scheduler.waitingTicketCount() == 1U; }),
                 "the third worker never waited for a FIFO credit");

        for (const auto mode : {PresentationScheduler::Mode::Configured,
                                PresentationScheduler::Mode::ExplicitOrdered})
        {
            const auto gui = scheduler.submitGui(sizedFrame(4U, {}, 8U * kMiB), mode);
            QCOMPARE(gui.submission.status, GraphicsSubmitStatus::RejectedCapacity);
            QCOMPARE(std::string(gui.reason), std::string("earlier-worker-ticket"));
            QVERIFY(gui.applyNow.empty());
            QVERIFY(!gui.strictClaim.has_value());
            QVERIFY(!gui.deferred);
            QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(2U));
            QCOMPARE(scheduler.waitingTicketCount(), std::size_t(1U));
        }
        QCOMPARE(scheduler.stats().rejectedCapacity, std::uint64_t(2U));
    }
}

void PresentationSchedulerTests::parityGuiRejectPausedFull()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));

    scheduler.pause();
    const auto first = scheduler.submitGui(
        frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(first.submission.admitted());
    QVERIFY(first.deferred);
    QCOMPARE(scheduler.stats().input, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    const auto second = scheduler.submitGui(
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(!second.submission.admitted());
    QCOMPARE(std::string(second.reason), std::string("gui-ordered-slot-full"));
    QCOMPARE(scheduler.stats().input, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    scheduler.resume();
    QCOMPARE(harness.wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(1U));
    const auto item = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(item.has_value());
    QCOMPARE(item->frame.payload.metadata().frameIndex, std::uint64_t(1U));
}

void PresentationSchedulerTests::parityStrictSharesSlot()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));

    std::atomic<bool> strictReturned{false};
    std::atomic<bool> strictAdmitted{false};
    std::thread strict([&]()
    {
        strictAdmitted.store(scheduler.submitWorker(
            frameFor(1U), PresentationScheduler::Mode::ExplicitStrict).submission.admitted());
        strictReturned.store(true);
    });
    QVERIFY(waitUntil([&]()
    {
        const auto stats = scheduler.stats();
        return stats.input == 1U && stats.queueDepth == 1U;
    }));

    std::atomic<bool> orderedReturned{false};
    std::atomic<bool> orderedAdmitted{false};
    std::thread ordered([&]()
    {
        orderedAdmitted.store(scheduler.submitWorker(
            frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
        orderedReturned.store(true);
    });
    auto cleanup = qScopeGuard([&]()
    {
        std::vector<PresentationScheduler::Item> cancelled;
        scheduler.shutdown(cancelled);
        if (strict.joinable()) strict.join();
        if (ordered.joinable()) ordered.join();
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QTest::qWait(20); // Confirms the Ordered worker waits behind the Strict slot.
    QVERIFY(!orderedReturned.load());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    const auto first = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(first.has_value());
    QVERIFY(first->waiter != nullptr);
    QCOMPARE(first->frame.payload.metadata().frameIndex, std::uint64_t(1U));
    first->waiter->complete(true);
    QTRY_VERIFY_WITH_TIMEOUT(strictReturned.load(), 2000);
    strict.join();
    QVERIFY(strictAdmitted.load());

    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));
    scheduler.rearm();
    const auto second = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(second.has_value());
    QCOMPARE(second->frame.payload.metadata().frameIndex, std::uint64_t(2U));
    QTRY_VERIFY_WITH_TIMEOUT(orderedReturned.load(), 2000);
    ordered.join();
    QVERIFY(orderedAdmitted.load());
}

void PresentationSchedulerTests::parityLatestCoalesceKeepsOrder()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);

    QVERIFY(scheduler.submitWorker(
        frameFor(1U, "a"), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    QVERIFY(scheduler.submitWorker(
        frameFor(2U, "b"), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    auto last = scheduler.submitWorker(
        frameFor(3U, "a"), PresentationScheduler::Mode::ExplicitLatest);
    QVERIFY(last.submission.admitted());
    QVERIFY(last.replaced.has_value());
    QCOMPARE(last.replaced->frame.payload.metadata().frameIndex, std::uint64_t(1U));

    const auto stats = scheduler.stats();
    QCOMPARE(stats.input, std::uint64_t(3U));
    QCOMPARE(stats.coalesced, std::uint64_t(1U));
    QCOMPARE(stats.queueDepth, std::uint64_t(2U));

    const auto sourceA = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(sourceA.has_value());
    QCOMPARE(sourceA->frame.payload.metadata().frameIndex, std::uint64_t(3U));
    scheduler.rearm();
    const auto sourceB = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(sourceB.has_value());
    QCOMPARE(sourceB->frame.payload.metadata().frameIndex, std::uint64_t(2U));
    // The coalesced source kept its original pending position and age; the
    // replacement itself is a newer admission with a fresh sequence.
    QVERIFY(sourceA->admittedAt <= sourceB->admittedAt);
    QVERIFY(sourceA->admissionSequence > sourceB->admissionSequence);
    QCOMPARE(sourceA->admissionSequence, last.submission.admissionSequence);
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::parityAlternation()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    auto& wakes = harness.wakes;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);

    scheduler.pause();
    QVERIFY(scheduler.submitGui(
        frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    QVERIFY(scheduler.submitGui(
        frameFor(11U, "a"), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    scheduler.resume();
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(1U));
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Latest), std::size_t(0U));

    const auto orderedFirst = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(orderedFirst.has_value());
    QCOMPARE(orderedFirst->frame.payload.metadata().frameIndex, std::uint64_t(1U));

    // Taking the FIFO item moves the preference to Latest. Queue another FIFO
    // frame while paused, then resume with both classes pending.
    scheduler.pause();
    QVERIFY(scheduler.submitGui(
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    scheduler.resume();
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Latest), std::size_t(1U));

    const auto latest = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(latest.has_value());
    QCOMPARE(latest->frame.payload.metadata().frameIndex, std::uint64_t(11U));

    // Latest is now empty; the remaining FIFO frame must still receive a wake.
    scheduler.rearm();
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(2U));
    const auto orderedSecond = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(orderedSecond.has_value());
    QCOMPARE(orderedSecond->frame.payload.metadata().frameIndex, std::uint64_t(2U));
}

void PresentationSchedulerTests::noCallbackUnderLock()
{
#ifdef GRAPHICSENGINE_TESTING
    PresentationScheduler* schedulerPointer = nullptr;
    std::atomic<bool> callbackUnderLock{false};
    std::atomic<int> callbacks{0};
    PresentationScheduler scheduler([&](PresentationScheduler::WakeClass)
    {
        if (schedulerPointer != nullptr && schedulerPointer->lockHeldByCurrentThread())
        {
            callbackUnderLock.store(true);
        }
        callbacks.fetch_add(1);
    });
    schedulerPointer = &scheduler;
    // A failed QVERIFY returns early; shut down before the destructor asserts.
    auto shutdownGuard = qScopeGuard([&]()
    {
        std::vector<PresentationScheduler::Item> items;
        scheduler.shutdown(items);
    });

    QVERIFY(scheduler.submitWorker(
        frameFor(1U), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    QVERIFY(scheduler.submitWorker(
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    QVERIFY(!callbackUnderLock.load());
    QVERIFY(callbacks.load() >= 2);

    scheduler.pause();
    scheduler.resume();
    scheduler.rearm();
    const auto item = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(item.has_value());
    QVERIFY(!callbackUnderLock.load());

    // A frame deleter must also run after the scheduler has unlocked.
    std::shared_ptr<int> probe(new int(1), [&](int* value)
    {
        if (schedulerPointer->lockHeldByCurrentThread())
        {
            callbackUnderLock.store(true);
        }
        delete value;
    });
    GraphicsPresentationFrame guarded = frameFor(3U);
    guarded.onApplied = [probe]() {};
    probe.reset();
    scheduler.pause();
    QVERIFY(scheduler.submitGui(
        std::move(guarded), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.cancelAll("test", cancelled);
    // The first LatestOnly frame is still pending alongside the guarded Ordered frame.
    QCOMPARE(cancelled.size(), std::size_t(2U));
    cancelled.clear();
    QVERIFY(!callbackUnderLock.load());

    std::vector<PresentationScheduler::Item> shutdownItems;
    scheduler.shutdown(shutdownItems);
#else
    QSKIP("The scheduler lock observer is compiled only for test builds.");
#endif
}

void PresentationSchedulerTests::onePostedWakePerClassUnderStall()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));
    auto& wakes = harness.wakes;

    std::set<std::string> sources;
    for (int index = 0; index < 10000; ++index)
    {
        sources.insert("source-" + std::to_string(index));
    }
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources(std::move(sources), cancelled);

    std::atomic<bool> allAdmitted{true};
    std::thread producer([&]()
    {
        for (int index = 0; index < 10000; ++index)
        {
            if (!scheduler.submitWorker(
                    frameFor(static_cast<std::uint64_t>(index),
                             "source-" + std::to_string(index)),
                    PresentationScheduler::Mode::ExplicitLatest).submission.admitted())
            {
                allAdmitted.store(false);
                return;
            }
        }
    });
    producer.join();
    QVERIFY(allAdmitted.load());

    QCOMPARE(scheduler.stats().input, std::uint64_t(10000U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(10000U));
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Latest), std::size_t(1U));
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(0U));

    // The first FIFO frame fits the one-slot queue; the second must block.
    std::atomic<bool> firstOrderedReturned{false};
    std::atomic<bool> firstOrderedAdmitted{false};
    std::thread firstOrdered([&]()
    {
        firstOrderedAdmitted.store(scheduler.submitWorker(
            frameFor(10000U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
        firstOrderedReturned.store(true);
    });
    auto firstCleanup = qScopeGuard([&]()
    {
        std::vector<PresentationScheduler::Item> shutdownItems;
        scheduler.shutdown(shutdownItems);
        if (firstOrdered.joinable())
        {
            firstOrdered.join();
        }
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 10001U; }));
    QTRY_VERIFY_WITH_TIMEOUT(firstOrderedReturned.load(), 2000);
    firstOrdered.join();
    QVERIFY(firstOrderedAdmitted.load());
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(1U));

    std::atomic<bool> blockedReturned{false};
    std::atomic<bool> blockedAdmitted{true};
    std::thread blocked([&]()
    {
        blockedAdmitted.store(scheduler.submitWorker(
            frameFor(10001U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
        blockedReturned.store(true);
    });
    auto cleanup = qScopeGuard([&]()
    {
        std::vector<PresentationScheduler::Item> shutdownItems;
        scheduler.shutdown(shutdownItems);
        if (blocked.joinable())
        {
            blocked.join();
        }
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 10002U; }));
    QTest::qWait(20); // The second FIFO worker is blocked because the slot is full.
    QVERIFY(!blockedReturned.load());

    std::vector<PresentationScheduler::Item> shutdownItems;
    scheduler.shutdown(shutdownItems);
    QTRY_VERIFY_WITH_TIMEOUT(blockedReturned.load(), 2000);
    blocked.join();
    QVERIFY(!blockedAdmitted.load());
    QCOMPARE(shutdownItems.size(), std::size_t(10001U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().cancelled, std::uint64_t(10002U));
}

void PresentationSchedulerTests::shutdownWakesAllWaiters()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));
    constexpr int waiterCount = 4;

    std::atomic<int> returned{0};
    std::atomic<int> admitted{0};
    std::vector<std::thread> producers;
    std::shared_ptr<GraphicsPresentationWaiter> inFlightWaiter;
    auto cleanup = qScopeGuard([&]()
    {
        std::vector<PresentationScheduler::Item> cancelled;
        scheduler.shutdown(cancelled);
        if (inFlightWaiter)
        {
            // Release the worker even when shutdown's m_activeWaiters loop is
            // missing, so a failed assertion does not hang in join().
            inFlightWaiter->complete(false);
        }
        for (std::thread& producer : producers)
        {
            if (producer.joinable())
            {
                producer.join();
            }
        }
    });
    for (int index = 0; index < waiterCount; ++index)
    {
        producers.emplace_back([&, index]()
        {
            const auto result = scheduler.submitWorker(
                frameFor(static_cast<std::uint64_t>(index)),
                PresentationScheduler::Mode::ExplicitStrict);
            if (result.submission.admitted() && result.completed)
            {
                admitted.fetch_add(1);
            }
            returned.fetch_add(1);
        });
    }

    QVERIFY(waitUntil([&]()
    {
        return scheduler.stats().input == static_cast<std::uint64_t>(waiterCount);
    }));
    QTest::qWait(20); // One Strict frame is in the slot; the rest wait for capacity.
    QCOMPARE(returned.load(), 0);

    // Move the slot frame into the GUI layer without completing its waiter,
    // matching GraphicsViewer's m_livePresentationWork. Freeing the slot admits
    // one capacity waiter, so the remaining two stay blocked. The in-flight
    // waiter can only be reached through m_activeWaiters at shutdown.
    const auto inFlight = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(inFlight.has_value());
    inFlightWaiter = inFlight->waiter;
    QVERIFY(inFlightWaiter != nullptr);
    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));
    QTest::qWait(20);
    QCOMPARE(returned.load(), 0);

    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.shutdown(cancelled);
    // Surface a missing m_activeWaiters completion as an assertion here instead
    // of hanging in join() until the ctest timeout.
    QVERIFY(waitUntil([&]() { return returned.load() == waiterCount; }));
    for (std::thread& producer : producers)
    {
        producer.join();
    }

    QCOMPARE(returned.load(), waiterCount);
    QCOMPARE(admitted.load(), 0);
    // The taken frame is owned by the GUI layer; only the replacement slot
    // frame remains pending at shutdown.
    QCOMPARE(cancelled.size(), std::size_t(1U));
    QCOMPARE(scheduler.stats().cancelled, std::uint64_t(3U)); // slot + two capacity waiters
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
    QVERIFY(scheduler.isShuttingDown());
    QVERIFY(!inFlightWaiter->wait());
}

void PresentationSchedulerTests::cancelledItemsDestroyedOutsideLock()
{
#ifdef GRAPHICSENGINE_TESTING
    PresentationScheduler* schedulerPointer = nullptr;
    std::atomic<bool> destroyedUnderLock{false};
    PresentationScheduler scheduler([&](PresentationScheduler::WakeClass)
    {
        if (schedulerPointer != nullptr && schedulerPointer->lockHeldByCurrentThread())
        {
            destroyedUnderLock.store(true);
        }
    });
    schedulerPointer = &scheduler;
    // A failed QVERIFY returns early; shut down before the destructor asserts.
    auto shutdownGuard = qScopeGuard([&]()
    {
        std::vector<PresentationScheduler::Item> items;
        scheduler.shutdown(items);
    });

    const auto probingFrame = [&](const std::uint64_t index)
    {
        std::shared_ptr<int> probe(new int(1), [&](int* value)
        {
            if (schedulerPointer->lockHeldByCurrentThread())
            {
                destroyedUnderLock.store(true);
            }
            delete value;
        });
        GraphicsPresentationFrame frame = frameFor(index);
        frame.onApplied = [probe]() {};
        return frame;
    };

    scheduler.pause();
    QVERIFY(scheduler.submitGui(
        probingFrame(1U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    QVERIFY(scheduler.submitGui(
        probingFrame(2U), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());

    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.cancelAll("test", cancelled);
    QCOMPARE(cancelled.size(), std::size_t(2U));
    QVERIFY(!destroyedUnderLock.load());

    cancelled.clear();
    QVERIFY(!destroyedUnderLock.load());

    // A coalesced LatestOnly replacement is also handed back and destroyed
    // only after the scheduler unlocked.
    scheduler.resume();
    QVERIFY(scheduler.submitGui(
        probingFrame(3U), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    auto replacement = scheduler.submitGui(
        probingFrame(4U), PresentationScheduler::Mode::ExplicitLatest);
    QVERIFY(replacement.submission.admitted());
    QVERIFY(replacement.replaced.has_value());
    replacement.replaced.reset();
    QVERIFY(!destroyedUnderLock.load());

    std::vector<PresentationScheduler::Item> shutdownItems;
    scheduler.shutdown(shutdownItems);
    shutdownItems.clear();
    QVERIFY(!destroyedUnderLock.load());
#else
    QSKIP("The scheduler lock observer is compiled only for test builds.");
#endif
}

void PresentationSchedulerTests::configBoundsMatchPublicContract()
{
    // Expected values are written out so that a change to the public
    // constants cannot pass by changing isValid() with them.
    QCOMPARE(GraphicsPresentationConfig::kMinimumPendingFrames, 1U);
    QCOMPARE(GraphicsPresentationConfig::kMaximumPendingFrames, 10U);
    QCOMPARE(GraphicsPresentationConfig::kMinimumPendingBytes, 64ull << 20);
    QCOMPARE(GraphicsPresentationConfig::kMaximumPendingBytes, 16ull << 30);

    const auto valid = [](std::uint32_t frames, std::uint64_t bytes, std::uint64_t ceiling) {
        GraphicsPresentationConfig config;
        config.maxPendingFrames = frames;
        config.maxPendingBytes = bytes;
        config.hardFrameCeiling = ceiling;
        return config.isValid();
    };
    QVERIFY(valid(1U, 64ull << 20, 64ull << 20));
    QVERIFY(valid(10U, 16ull << 30, 16ull << 30));
    QVERIFY(!valid(0U, 1ull << 30, 2ull << 30));
    QVERIFY(!valid(11U, 1ull << 30, 2ull << 30));
    QVERIFY(!valid(2U, (64ull << 20) - 1U, 2ull << 30));
    QVERIFY(!valid(2U, (16ull << 30) + 1U, 32ull << 30));
    QVERIFY(!valid(2U, 1ull << 30, (1ull << 30) - 1U));
    QVERIFY(valid(2U, 1ull << 30, ~std::uint64_t(0)));
}

void PresentationSchedulerTests::capsCountAndBytes()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64, 128)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 32U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, {}, 24U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    auto stats = scheduler.stats();
    QCOMPARE(stats.queueDepth, std::uint64_t(2U));
    QCOMPARE(stats.pendingBytes, 56U * kMiB);

    const auto third = scheduler.submitGui(sizedFrame(3U, {}, 16U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered);
    QCOMPARE(third.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    const auto big = scheduler.submitGui(sizedFrame(4U, {}, 80U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered);
    QCOMPARE(big.submission.status, GraphicsSubmitStatus::Oversize);
    const auto overCeiling = scheduler.submitGui(sizedFrame(5U, {}, 200U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered);
    QCOMPARE(overCeiling.submission.status, GraphicsSubmitStatus::Oversize);
    stats = scheduler.stats();
    QCOMPARE(stats.input, std::uint64_t(5U));
    QCOMPARE(stats.rejectedCapacity, std::uint64_t(1U));
    QCOMPARE(stats.oversize, std::uint64_t(2U));
    QCOMPARE(stats.pendingBytes, 56U * kMiB);
}

void PresentationSchedulerTests::effectiveDepthTable127MP()
{
    struct Row
    {
        const char* label;
        std::uint64_t bytesPerPixel;
        std::uint32_t expectedDepth;
    };
    const Row rows[] = {
        {"Bayer8", 1U, 8U},
        {"Mono16", 2U, 4U},
        {"RGB8", 3U, 2U},
        {"RGBA8", 4U, 2U},
        {"RGB16", 6U, 1U},
        {"RGBA16", 8U, 1U},
    };
    for (const Row& row : rows)
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 10, 1024)));
        const std::uint64_t pixels = 127U * kMiB;
        const auto submission = scheduler.submitWorker(
            sizedFrame(1U, {}, pixels * row.bytesPerPixel),
            PresentationScheduler::Mode::Configured);
        QVERIFY2(submission.submission.admitted(), row.label);
        const auto state = scheduler.configState();
        QCOMPARE(state.lastFrameBytes, pixels * row.bytesPerPixel);
        QVERIFY2(state.effectiveDepthForLastFrame == row.expectedDepth, row.label);
    }
}

void PresentationSchedulerTests::latestReplaceUsesDistinctAfter()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96, 128)));
    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());

    GraphicsPresentationFrame replacement = sizedFrame(2U, "a", shared);
    {
        GraphicsFrameBuilder builder;
        builder.revise(replacement.payload);
        addSizedImage(builder, "extra", makeSizedSpan(20U * kMiB));
        replacement.payload = std::move(builder).publish().value();
    }
    auto result = scheduler.submitWorker(std::move(replacement),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(result.submission.status, GraphicsSubmitStatus::ReplacedPending);
    QVERIFY(result.replaced.has_value());
    QCOMPARE(result.replaced->frame.payload.metadata().frameIndex, std::uint64_t(1U));
    const auto stats = scheduler.stats();
    QCOMPARE(stats.coalesced, std::uint64_t(1U));
    QCOMPARE(stats.pendingBytes, 80U * kMiB);
}

void PresentationSchedulerTests::latestReplaceGrowthRejectedKeepsOld()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 1024, 2048)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", 121U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, "b", 121U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto before = scheduler.stats().pendingBytes;

    const auto rejected = scheduler.submitWorker(sizedFrame(3U, "a", 950U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(scheduler.stats().pendingBytes, before);
    QCOMPARE(scheduler.stats().coalesced, std::uint64_t(0U));

    const auto kept = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(kept.has_value());
    QCOMPARE(kept->frame.payload.metadata().frameIndex, std::uint64_t(1U));
}

void PresentationSchedulerTests::latestReplaceTransientPeakRecorded()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 1024, 2048)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", 100U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, "a", 150U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().peakTransientPendingBytes, 250U * kMiB);
    QCOMPARE(scheduler.stats().pendingBytes, 150U * kMiB);
}

void PresentationSchedulerTests::newcomerNeverEvicts()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 200, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", 120U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto rejected = scheduler.submitWorker(sizedFrame(2U, "b", 120U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
    const auto kept = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(kept.has_value());
    QCOMPARE(kept->frame.payload.metadata().frameIndex, std::uint64_t(1U));
}

void PresentationSchedulerTests::admissionMatchesFrameBands()
{
    // The settings panel previews with graphicsFrameAdmissionBand(); it must
    // predict the scheduler's real admission for each band and policy.
    const GraphicsPresentationConfig config =
        configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64, 128);
    const struct
    {
        std::uint64_t mib;
        GraphicsFrameAdmissionBand band;
    } rows[] = {
        {32U, GraphicsFrameAdmissionBand::Normal},
        {64U, GraphicsFrameAdmissionBand::Normal},
        {100U, GraphicsFrameAdmissionBand::Exclusive},
        {128U, GraphicsFrameAdmissionBand::Exclusive},
        {129U, GraphicsFrameAdmissionBand::Oversize},
    };
    for (const auto policy : {GraphicsDisplayQueuePolicy::LatestOnly, GraphicsDisplayQueuePolicy::Ordered})
    {
        for (const auto& row : rows)
        {
            auto rowConfig = config;
            rowConfig.policy = policy;
            const std::uint64_t bytes = row.mib * kMiB;
            QCOMPARE(graphicsFrameAdmissionBand(rowConfig, bytes), row.band);

            // Empty queue: Normal and Exclusive are admitted, Oversize is not.
            SchedulerHarness empty;
            std::vector<PresentationScheduler::Item> emptyCancelled;
            empty.scheduler.setRegisteredSources({"a", "other"}, emptyCancelled);
            QVERIFY(empty.scheduler.setConfig(rowConfig));
            const auto alone = empty.scheduler.submitWorker(sizedFrame(1U, "a", bytes),
                PresentationScheduler::Mode::Configured);
            QVERIFY2(alone.submission.admitted() == (row.band != GraphicsFrameAdmissionBand::Oversize),
                     qPrintable(QStringLiteral("policy %1, %2 MiB, status %3")
                                    .arg(int(policy)).arg(row.mib).arg(int(alone.submission.status))));
            QCOMPARE(empty.scheduler.configState().effectiveDepthForLastFrame,
                     graphicsEffectiveDepth(rowConfig, bytes));
            QCOMPARE(empty.scheduler.configState().worstCaseRetainedBytes,
                     graphicsWorstCaseRetainedBytes(rowConfig, bytes));
            if (row.band == GraphicsFrameAdmissionBand::Exclusive)
            {
                // The exclusive frame itself is pending, so the bound is 3 x frame.
                QCOMPARE(empty.scheduler.stats().pendingBytes, bytes);
                QCOMPARE(graphicsWorstCaseRetainedBytes(rowConfig, bytes), 3U * bytes);

                // Same source again while it is the only pending frame: LatestOnly
                // replaces its slot; Ordered rejects as oversize.
                const auto same = empty.scheduler.submitWorker(sizedFrame(3U, "a", bytes),
                    PresentationScheduler::Mode::Configured);
                if (policy == GraphicsDisplayQueuePolicy::LatestOnly)
                    QCOMPARE(same.submission.status, GraphicsSubmitStatus::ReplacedPending);
                else
                    QCOMPARE(same.submission.status, GraphicsSubmitStatus::Oversize);
            }

            // Another source pending: Exclusive and Oversize frames are rejected
            // as oversize without waiting, under both policies.
            // A Normal frame that does not fit the remaining byte budget would
            // wait for drain (Ordered), so only a fitting one is sent.
            if (row.band == GraphicsFrameAdmissionBand::Normal && row.mib + 8U > 64U)
                continue;
            SchedulerHarness busy;
            std::vector<PresentationScheduler::Item> busyCancelled;
            busy.scheduler.setRegisteredSources({"a", "other"}, busyCancelled);
            QVERIFY(busy.scheduler.setConfig(rowConfig));
            QVERIFY(busy.scheduler.submitWorker(sizedFrame(1U, "other", 8U * kMiB),
                PresentationScheduler::Mode::Configured).submission.admitted());
            const auto shared = busy.scheduler.submitWorker(sizedFrame(2U, "a", bytes),
                PresentationScheduler::Mode::Configured);
            if (row.band == GraphicsFrameAdmissionBand::Normal)
                QVERIFY(shared.submission.admitted());
            else
                QCOMPARE(shared.submission.status, GraphicsSubmitStatus::Oversize);
        }
    }
}

void PresentationSchedulerTests::unlimitedCeilingAdmitsLargeFrames()
{
    constexpr std::uint64_t largeBytes = (3ull << 30) + 1U;
    GraphicsPresentationConfig config;
    QCOMPARE(config.hardFrameCeiling, 0U);
    QVERIFY(config.isValid());
    QCOMPARE(graphicsFrameAdmissionBand(config, largeBytes), GraphicsFrameAdmissionBand::Exclusive);
    QCOMPARE(graphicsEffectiveDepth(config, largeBytes), 1U);
    QCOMPARE(graphicsWorstCaseRetainedBytes(config, largeBytes), 3U * largeBytes);
    auto invalid = config;
    invalid.hardFrameCeiling = config.maxPendingBytes - 1U;
    QVERIFY(!invalid.isValid());
    {
        SchedulerHarness defaultSource;
        // An empty source ID remains valid without source registration.
        QVERIFY(defaultSource.scheduler.submitWorker(sizedFrame(1U, {}, largeBytes),
            PresentationScheduler::Mode::Configured).submission.admitted());
    }

    for (const auto policy : {GraphicsDisplayQueuePolicy::LatestOnly, GraphicsDisplayQueuePolicy::Ordered})
    {
        for (const bool gui : {false, true})
        {
            SchedulerHarness harness;
            auto& scheduler = harness.scheduler;
            std::vector<PresentationScheduler::Item> cancelled;
            scheduler.setRegisteredSources({"a", "b"}, cancelled);
            config.policy = policy;
            QVERIFY(scheduler.setConfig(config));
            // Pausing makes GUI admission use the pending queue too.
            scheduler.pause();
            const auto submit = [&](const char* source) {
                auto frame = sizedFrame(1U, source, largeBytes);
                return gui ? scheduler.submitGui(std::move(frame), PresentationScheduler::Mode::Configured).submission
                           : scheduler.submitWorker(std::move(frame), PresentationScheduler::Mode::Configured).submission;
            };
            // Paused GUI Ordered retains its existing soft-cap rejection;
            // removing the hard ceiling must not change that fence policy.
            if (gui && policy == GraphicsDisplayQueuePolicy::Ordered)
            {
                QCOMPARE(submit("a").status, GraphicsSubmitStatus::RejectedCapacity);
                scheduler.resume();
                auto direct = scheduler.submitGui(sizedFrame(1U, "a", largeBytes),
                    PresentationScheduler::Mode::Configured);
                QCOMPARE(direct.submission.status, GraphicsSubmitStatus::Accepted);
                QCOMPARE(direct.applyNow.size(), std::size_t(1));
                scheduler.releaseInFlight(direct.applyNow.front());
            }
            else
            {
                QCOMPARE(submit("a").status, GraphicsSubmitStatus::Accepted);
                QCOMPARE(scheduler.stats().pendingBytes, largeBytes);
                QCOMPARE(submit("b").status, GraphicsSubmitStatus::Oversize);
                if (policy == GraphicsDisplayQueuePolicy::LatestOnly)
                    QCOMPARE(submit("a").status, GraphicsSubmitStatus::ReplacedPending);
            }
            scheduler.cancelAll("test", cancelled);
            auto limited = config;
            limited.hardFrameCeiling = largeBytes - 1U;
            QVERIFY(scheduler.setConfig(limited));
            QCOMPARE(submit("a").status, GraphicsSubmitStatus::Oversize);
        }
    }
}

void PresentationSchedulerTests::oversizeExclusiveWhenEmpty()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64, 128)));
    const auto accepted = scheduler.submitWorker(sizedFrame(1U, {}, 80U * kMiB),
        PresentationScheduler::Mode::Configured);
    QVERIFY(accepted.submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 80U * kMiB);
    // Above the pending cap but within the ceiling: admitted alone, depth 1.
    QCOMPARE(scheduler.configState().effectiveDepthForLastFrame, std::uint32_t(1U));
    // Above the ceiling: always rejected, depth 0, and the rejected size is reported.
    const auto rejected = scheduler.submitWorker(sizedFrame(2U, {}, 200U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::Oversize);
    QCOMPARE(scheduler.configState().lastFrameBytes, 200U * kMiB);
    QCOMPARE(scheduler.configState().effectiveDepthForLastFrame, std::uint32_t(0U));
}

void PresentationSchedulerTests::oversizeRejectedWhenNotEmpty()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64, 128)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 32U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto rejected = scheduler.submitWorker(sizedFrame(2U, {}, 80U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::Oversize);
    QCOMPARE(scheduler.stats().oversize, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
}

void PresentationSchedulerTests::oversizeAboveCeilingRejected()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64, 128)));
    const auto rejected = scheduler.submitWorker(sizedFrame(1U, {}, 200U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::Oversize);
    QCOMPARE(scheduler.stats().oversize, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

// Observation slots remain stable across registration growth, retirement and statistics reset.
void PresentationSchedulerTests::paintCountersStayStableAndReset()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);
    auto* first = harness.counters->sourcePaintCounter("a");
    first->fetch_add(1, std::memory_order_relaxed);
    std::set<std::string> sources;
    for (int i = 0; i < 100; ++i) sources.insert("s" + std::to_string(i));
    scheduler.setRegisteredSources(std::move(sources), cancelled);
    QCOMPARE(harness.counters->sourcePaintCounter("a"), first);
    auto stats = scheduler.stats();
    auto it = std::find_if(stats.perSource.begin(), stats.perSource.end(),
                           [](const auto& source) { return source.sourceId == "a"; });
    QVERIFY(it != stats.perSource.end());
    QCOMPARE(it->painted, std::uint64_t(1));
    scheduler.resetStats();
    QCOMPARE(first->load(std::memory_order_relaxed), std::uint64_t(0));
    QCOMPARE(harness.counters->sourcePaintCounter("a"), first);
}

// LatestOnly has one slot per source; the FIFO depth is not a total ticket bound.
void PresentationSchedulerTests::latestSlotsAreNotBoundedByFifoDepth()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::set<std::string> ids;
    constexpr std::uint32_t count = GraphicsPresentationConfig::kMaximumPendingFrames + 2U;
    for (std::uint32_t i = 0; i < count; ++i) ids.insert("source-" + std::to_string(i));
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources(ids, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 1, 64)));
    GraphicsFrameBuilder builder;
    const auto shared = builder.adopt(std::vector<std::uint8_t>(64U)).value();
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto frame = sizedFrame(i, "source-" + std::to_string(i), shared);
        QVERIFY(scheduler.submitWorker(std::move(frame), PresentationScheduler::Mode::Configured).submission.admitted());
    }
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(count));
    QVERIFY(scheduler.stats().queueDepth > GraphicsPresentationConfig::kMaximumPendingFrames);
}

// Run 2 retains allocation-identity credits and exclusive occupancy (#663).
void PresentationSchedulerTests::sharedSlicesAndExclusiveZeroCredit()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64, 128)));
    GraphicsFrameBuilder builder;
    const auto allocation = builder.adopt(std::vector<std::uint8_t>(1024U * 1024U)).value();
    const auto first = GraphicsFrameBuilder::slice<std::uint8_t>(allocation, 0U, 16U).value();
    const auto second = GraphicsFrameBuilder::slice<std::uint8_t>(allocation, 16U, 16U).value();
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", first), PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);
    QCOMPARE(scheduler.stats().retainedBytes, 1U * kMiB);
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, "a", second), PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1));
    GraphicsFrameBuilder largeBuilder;
    const auto large = largeBuilder.adopt(std::vector<std::uint8_t>(65U * kMiB)).value();
    const auto admission = scheduler.submitWorker(sizedFrame(3U, "b", large), PresentationScheduler::Mode::ExplicitLatest);
    QVERIFY(!admission.submission.admitted());
}

void PresentationSchedulerTests::sharedStorageCountedOnce()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96, 128)));
    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, "b", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 60U * kMiB);
    QCOMPARE(scheduler.stats().peakPendingBytes, 60U * kMiB);
}

void PresentationSchedulerTests::sharedStoragePendingAndCurrentNotDoubleSubtracted()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96, 128)));
    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().retainedBytes, 60U * kMiB);

    GraphicsPresentationFrame next = sizedFrame(2U, "b", shared);
    {
        GraphicsFrameBuilder builder;
        builder.revise(next.payload);
        addSizedImage(builder, "extra", makeSizedSpan(20U * kMiB));
        next.payload = std::move(builder).publish().value();
    }
    QVERIFY(scheduler.submitWorker(std::move(next),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 20U * kMiB);
    QCOMPARE(scheduler.stats().retainedBytes, 60U * kMiB);

    auto applied = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(applied.has_value());
    scheduler.markApplied(*applied);
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().retainedBytes, 80U * kMiB);
}

void PresentationSchedulerTests::ticketOrderFifoAmongWaiters()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 128)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 16U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());

    std::atomic<bool> aReturned{false};
    std::atomic<bool> aAccepted{false};
    std::thread a([&]()
    {
        aAccepted.store(scheduler.submitWorker(sizedFrame(2U, {}, 16U * kMiB),
            PresentationScheduler::Mode::Configured).submission.admitted());
        aReturned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));

    auto route = std::make_shared<GraphicsPresentationRouteState>();
    const auto generation = route->advanceGeneration();
    std::atomic<bool> cReturned{false};
    std::atomic<GraphicsSubmitStatus> cStatus{GraphicsSubmitStatus::Accepted};
    std::thread c([&]()
    {
        GraphicsPresentationFrame frame = sizedFrame(3U, {}, 16U * kMiB);
        frame.routeToken = GraphicsPresentationRouteToken{route, generation};
        cStatus.store(scheduler.submitWorker(std::move(frame),
            PresentationScheduler::Mode::Configured).submission.status);
        cReturned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 3U; }));

    std::atomic<bool> bReturned{false};
    std::atomic<bool> bAccepted{false};
    std::thread b([&]()
    {
        bAccepted.store(scheduler.submitWorker(sizedFrame(4U, {}, 16U * kMiB),
            PresentationScheduler::Mode::Configured).submission.admitted());
        bReturned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 4U; }));

    (void)route->advanceGeneration();
    QVERIFY(waitUntil([&]() { return cReturned.load(); }));
    c.join();
    QCOMPARE(cStatus.load(), GraphicsSubmitStatus::Stale);

    const auto first = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(first.has_value());
    QCOMPARE(first->frame.payload.metadata().frameIndex, std::uint64_t(1U));
    QVERIFY(waitUntil([&]() { return aReturned.load(); }));
    a.join();
    QVERIFY(aAccepted.load());

    const auto second = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(second.has_value());
    QCOMPARE(second->frame.payload.metadata().frameIndex, std::uint64_t(2U));
    QVERIFY(waitUntil([&]() { return bReturned.load(); }));
    b.join();
    QVERIFY(bAccepted.load());
    const auto third = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(third.has_value());
    QCOMPARE(third->frame.payload.metadata().frameIndex, std::uint64_t(4U));
    QCOMPARE(scheduler.stats().staleDiscarded, std::uint64_t(1U));
}

void PresentationSchedulerTests::strictTicketOrderNoStarvation()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 128)));

    std::atomic<bool> stop{false};
    std::thread hot([&]()
    {
        for (int index = 0; index < 40 && !stop.load(); ++index)
        {
            if (!scheduler.submitWorker(sizedFrame(static_cast<std::uint64_t>(index), {}, 8U * kMiB),
                    PresentationScheduler::Mode::Configured).submission.admitted())
            {
                return;
            }
        }
    });
    auto finish = qScopeGuard([&]()
    {
        stop.store(true);
        std::vector<PresentationScheduler::Item> cancelled;
        scheduler.shutdown(cancelled);
        if (hot.joinable())
        {
            hot.join();
        }
    });

    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));
    std::atomic<bool> strictReturned{false};
    std::atomic<bool> strictAccepted{false};
    std::thread strict([&]()
    {
        const auto result = scheduler.submitWorker(sizedFrame(100U, {}, 8U * kMiB),
            PresentationScheduler::Mode::ExplicitStrict);
        strictAccepted.store(result.submission.admitted());
        strictReturned.store(true);
    });

    QVERIFY(waitUntil([&]() { return scheduler.waitingTicketCount() >= 2U; }));

    int credits = 0;
    bool strictTaken = false;
    QElapsedTimer timer;
    timer.start();
    while (!strictReturned.load() && timer.elapsed() < 5000)
    {
        auto item = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
        if (item)
        {
            if (item->frame.payload.metadata().frameIndex == 100U)
            {
                strictTaken = true;
            }
            else if (!strictTaken)
            {
                ++credits;
            }
            if (item->waiter)
            {
                item->waiter->complete(true);
            }
        }
        else
        {
            QTest::qWait(1);
        }
    }
    QVERIFY(strictReturned.load());
    strict.join();
    QVERIFY(strictAccepted.load());
    QVERIFY2(credits <= 2, qPrintable(QStringLiteral("strict waited %1 credits").arg(credits)));
}

void PresentationSchedulerTests::strictCapShrinkOversizeCompletesFalse()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 128, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 20U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> returned{false};
    std::atomic<GraphicsSubmitStatus> status{GraphicsSubmitStatus::Accepted};
    std::thread strict([&]()
    {
        status.store(scheduler.submitWorker(sizedFrame(2U, {}, 80U * kMiB),
            PresentationScheduler::Mode::ExplicitStrict).submission.status);
        returned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 64, 256)));
    QVERIFY(waitUntil([&]() { return returned.load(); }));
    strict.join();
    QCOMPARE(status.load(), GraphicsSubmitStatus::Oversize);
    QCOMPARE(scheduler.stats().oversize, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
}

void PresentationSchedulerTests::strictShutdownCompletesFalseOnce()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 128)));
    std::atomic<bool> returned{false};
    std::atomic<bool> admitted{false};
    std::atomic<bool> completed{true};
    std::thread strict([&]()
    {
        const auto result = scheduler.submitWorker(sizedFrame(1U, {}, 16U * kMiB),
            PresentationScheduler::Mode::ExplicitStrict);
        admitted.store(result.submission.admitted());
        completed.store(result.completed);
        returned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.shutdown(cancelled);
    QVERIFY(waitUntil([&]() { return returned.load(); }));
    strict.join();
    QVERIFY(admitted.load());
    QVERIFY(!completed.load());
    QCOMPARE(scheduler.stats().cancelled, std::uint64_t(1U));
    std::vector<PresentationScheduler::Item> again;
    scheduler.shutdown(again);
    QCOMPARE(scheduler.stats().cancelled, std::uint64_t(1U));
}

void PresentationSchedulerTests::configEpochAdmissionImmediate()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    const auto first = scheduler.submitWorker(sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured);
    QVERIFY(first.submission.admitted());
    QCOMPARE(first.submission.configEpoch, scheduler.configState().configEpoch);
    QVERIFY(!scheduler.configState().pending);

    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    const auto state = scheduler.configState();
    QVERIFY(state.pending);
    QCOMPARE(state.pendingReason, std::string("latest-drain"));
    const auto second = scheduler.submitWorker(sizedFrame(2U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured);
    QVERIFY(second.submission.admitted());
    QCOMPARE(second.submission.configEpoch, state.configEpoch);
    QVERIFY(scheduler.configState().pending);

    auto old = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(old.has_value());
    QVERIFY(!scheduler.configState().pending);
}

void PresentationSchedulerTests::applyBarrierOrderedToLatestNoReversal()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, {}, 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128, 256)));
    QCOMPARE(scheduler.configState().pendingReason, std::string("ordered-drain"));
    QVERIFY(scheduler.submitWorker(sizedFrame(3U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(4U, "b", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());

    QVERIFY(!scheduler.take(PresentationScheduler::WakeClass::Latest).has_value());
    const auto old1 = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    const auto old2 = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(old1.has_value() && old2.has_value());
    QCOMPARE(old1->configEpoch, old2->configEpoch);
    QVERIFY(old1->configEpoch < scheduler.configState().configEpoch);
    QVERIFY(!scheduler.configState().pending);
    const auto new1 = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    const auto new2 = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(new1.has_value() && new2.has_value());
    QVERIFY(new1->configEpoch > old1->configEpoch);
    QVERIFY(new2->admissionSequence > new1->admissionSequence);
}

void PresentationSchedulerTests::applyBarrierLatestToOrderedNoReversal()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, "b", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128, 256)));
    QCOMPARE(scheduler.configState().pendingReason, std::string("latest-drain"));
    QVERIFY(scheduler.submitWorker(sizedFrame(3U, {}, 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(4U, {}, 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());

    QVERIFY(!scheduler.take(PresentationScheduler::WakeClass::Fifo).has_value());
    const auto old1 = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    const auto old2 = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(old1.has_value() && old2.has_value());
    QVERIFY(!scheduler.configState().pending);
    const auto new1 = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    const auto new2 = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(new1.has_value() && new2.has_value());
    QVERIFY(new1->configEpoch > old1->configEpoch);
}

void PresentationSchedulerTests::perSourceMonotonicMixedExplicit()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    QVERIFY(scheduler.submitGui(sizedFrame(2U, "a", 8U * kMiB),
        PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    QVERIFY(!scheduler.take(PresentationScheduler::WakeClass::Latest).has_value());
    const auto fifo = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(fifo.has_value());
    const auto latest = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(latest.has_value());
    QVERIFY(latest->admissionSequence > fifo->admissionSequence);
}

void PresentationSchedulerTests::perSourceMonotonicAfterLatestReplace()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);
    // Latest slot first, then an Ordered frame, then a Latest replacement in
    // the same epoch. The replacement is newer than the Ordered frame, so it
    // must not be applied before it.
    QVERIFY(scheduler.submitGui(sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    const auto ordered = scheduler.submitWorker(sizedFrame(2U, "a", 8U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(ordered.submission.admitted());
    const auto replaced = scheduler.submitGui(sizedFrame(3U, "a", 8U * kMiB),
        PresentationScheduler::Mode::ExplicitLatest);
    QCOMPARE(replaced.submission.status, GraphicsSubmitStatus::ReplacedPending);
    QVERIFY(replaced.submission.admissionSequence > ordered.submission.admissionSequence);

    QVERIFY(!scheduler.take(PresentationScheduler::WakeClass::Latest).has_value());
    const auto fifo = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(fifo.has_value());
    QCOMPARE(fifo->frame.payload.metadata().frameIndex, std::uint64_t(2U));
    const auto latest = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(latest.has_value());
    QCOMPARE(latest->frame.payload.metadata().frameIndex, std::uint64_t(3U));
    QVERIFY(latest->admissionSequence > fifo->admissionSequence);
}

void PresentationSchedulerTests::capShrinkNoEviction()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 60U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, {}, 60U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64, 256)));
    const auto state = scheduler.configState();
    QVERIFY(state.pending);
    QCOMPARE(state.effective.maxPendingBytes, 128U * kMiB);
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().pendingBytes, 120U * kMiB);
    const auto rejected = scheduler.submitGui(sizedFrame(3U, {}, 8U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(2U));
}

// Run 2 fences clear against queued and waiting work (#662).
void PresentationSchedulerTests::clearCancelsQueuedAndAdmitsWaiting()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));
    const auto queued = scheduler.submitWorker(frameFor(1U), PresentationScheduler::Mode::Configured);
    QVERIFY(queued.submission.admitted());
    PresentationScheduler::WorkerResult waiting;
    std::thread worker([&] { waiting = scheduler.submitWorker(frameFor(2U), PresentationScheduler::Mode::Configured); });
    const bool blocked = waitUntil([&] { return scheduler.waitingTicketCount() == 1U; });
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.cancelAll("clear", cancelled);
    if (!blocked) scheduler.shutdown(cancelled);
    worker.join();
    QVERIFY(blocked);
    QCOMPARE(cancelled.size(), std::size_t(1));
    QCOMPARE(cancelled.front().admissionSequence, queued.submission.admissionSequence);
    QVERIFY(waiting.submission.admitted());
    QVERIFY(waiting.submission.admissionSequence > queued.submission.admissionSequence);
}

void PresentationSchedulerTests::reregisterCancelsWaitingAfterStatsReset()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);
    QVERIFY(useCapacityOne(scheduler));
    QVERIFY(scheduler.submitWorker(frameFor(1U, "a"), PresentationScheduler::Mode::Configured).submission.admitted());
    PresentationScheduler::WorkerResult waiting;
    std::thread worker([&] { waiting = scheduler.submitWorker(frameFor(2U, "a"), PresentationScheduler::Mode::Configured); });
    const bool blocked = waitUntil([&] { return scheduler.waitingTicketCount() == 1U; });
    scheduler.resetStats();
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    if (!blocked) scheduler.shutdown(cancelled);
    worker.join();
    QVERIFY(blocked);
    QCOMPARE(waiting.submission.status, GraphicsSubmitStatus::Stale);
    QCOMPARE(cancelled.size(), std::size_t(1));
}

void PresentationSchedulerTests::currentSourcesRetainSharedBacking()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    const auto shared = makeSizedSpan(4U * kMiB);
    for (const auto* source : {"a", "b"})
    {
        QVERIFY(scheduler.submitWorker(sizedFrame(1U, source, shared), PresentationScheduler::Mode::Configured).submission.admitted());
        auto item = scheduler.take(PresentationScheduler::WakeClass::Latest);
        QVERIFY(item.has_value());
        scheduler.markApplied(*item);
    }
    QCOMPARE(scheduler.stats().retainedBytes, 4U * kMiB);
    QVERIFY(scheduler.submitWorker(sizedFrame(2U, "a", 2U * kMiB), PresentationScheduler::Mode::Configured).submission.admitted());
    auto item = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(item.has_value());
    scheduler.markApplied(*item);
    QCOMPARE(scheduler.stats().retainedBytes, 6U * kMiB);
    scheduler.releaseCurrent();
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0));
}

void PresentationSchedulerTests::retainedReleaseTransfersSharedPendingWithoutRefusal()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"current", "a", "b", "c"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96, 128)));
    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(scheduler.submitWorker(sizedFrame(1, "current", shared), PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);
    auto pending = sizedFrame(2, "a", shared);
    GraphicsFrameBuilder builder;
    builder.revise(pending.payload);
    addSizedImage(builder, "extra", makeSizedSpan(20U * kMiB));
    pending.payload = std::move(builder).publish().value();
    QVERIFY(scheduler.submitWorker(std::move(pending), PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(3, "b", 40U * kMiB), PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().physicalBytes, 120U * kMiB);
    scheduler.releaseCurrent();
    QCOMPARE(scheduler.stats().pendingBytes, 120U * kMiB);
    QCOMPARE(scheduler.stats().physicalBytes, 120U * kMiB);
    QVERIFY(scheduler.stats().pendingOverCap);
    QCOMPARE(scheduler.submitWorker(sizedFrame(4, "c", 1U * kMiB), PresentationScheduler::Mode::Configured).submission.status, GraphicsSubmitStatus::RejectedCapacity);
    auto first = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(first.has_value());
    QVERIFY(!scheduler.stats().pendingOverCap);
    auto second = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(second.has_value());
    QCOMPARE(scheduler.stats().physicalBytes, std::uint64_t(0));
}

void PresentationSchedulerTests::managedDomainRejectsLocalPayload()
{
    PresentationScheduler scheduler([](PresentationScheduler::WakeClass) {}, nullptr, 42U);
    const auto result = scheduler.submitWorker(frameFor(1U), PresentationScheduler::Mode::Configured);
    QCOMPARE(result.submission.status, GraphicsSubmitStatus::WrongStorageDomain);
    QCOMPARE(scheduler.stats().wrongStorageDomain, std::uint64_t(1));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0));
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.shutdown(cancelled);
}

void PresentationSchedulerTests::waiterWakesOnClear()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));
    QVERIFY(scheduler.submitWorker(frameFor(1U), PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> admitted{false};
    std::thread waiter([&] { admitted = scheduler.submitWorker(frameFor(2U), PresentationScheduler::Mode::Configured).submission.admitted(); });
    QElapsedTimer deadline;
    deadline.start();
    while (scheduler.waitingTicketCount() != 1U && deadline.elapsed() < 5000) std::this_thread::yield();
    const bool waiting = scheduler.waitingTicketCount() == 1U;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.cancelAll("clear", cancelled);
    if (!waiting) scheduler.shutdown(cancelled);
    waiter.join();
    QVERIFY(waiting);
    QVERIFY(admitted.load());
    QCOMPARE(cancelled.size(), std::size_t(1));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1));
    const auto item = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(item.has_value());
    QCOMPARE(item->frame.payload.metadata().frameIndex, std::uint64_t(2));
}

// Run 2 makes the requested settings effective once old queued work drains (#662).
void PresentationSchedulerTests::guiDrainCompletesConfigSwitch()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    QVERIFY(scheduler.submitWorker(frameFor(1U), PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    QVERIFY(scheduler.configState().pending);
    auto result = scheduler.submitGui(frameFor(2U), PresentationScheduler::Mode::Configured);
    QVERIFY(result.submission.admitted());
    for (const auto& item : result.applyNow) scheduler.releaseInFlight(item);
    QVERIFY(!scheduler.configState().pending);
}

void PresentationSchedulerTests::waiterReevaluatesOnConfigEpoch()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 64, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 20U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> returned{false};
    std::atomic<bool> admitted{false};
    std::atomic<std::uint64_t> epoch{0};
    std::thread waiter([&]()
    {
        const auto result = scheduler.submitWorker(sizedFrame(2U, {}, 20U * kMiB),
            PresentationScheduler::Mode::Configured);
        admitted.store(result.submission.admitted());
        epoch.store(result.submission.configEpoch);
        returned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64, 256)));
    QVERIFY(waitUntil([&]() { return returned.load(); }));
    waiter.join();
    QVERIFY(admitted.load());
    QCOMPARE(epoch.load(), scheduler.configState().configEpoch);
}

void PresentationSchedulerTests::waiterSwitchesToLatestOnPolicyChange()
{
    // E4: a worker waiting for an Ordered credit re-evaluates when the policy
    // becomes LatestOnly, without waiting for the GUI to drain the FIFO.
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 128, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 20U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> returned{false};
    GraphicsSubmitResult submitted;
    std::thread waiter([&]()
    {
        submitted = scheduler.submitWorker(sizedFrame(2U, {}, 20U * kMiB),
            PresentationScheduler::Mode::Configured).submission;
        returned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QVERIFY(!returned.load());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 1, 128, 256)));
    // No take(): the old FIFO frame still occupies the only Ordered credit.
    QVERIFY(waitUntil([&]() { return returned.load(); }));
    waiter.join();
    QVERIFY(submitted.admitted());
    QCOMPARE(submitted.admittedAs, GraphicsDisplayQueuePolicy::LatestOnly);
    QCOMPARE(submitted.configEpoch, scheduler.configState().configEpoch);
    QVERIFY(submitted.admissionWait.count() > 0);
    QCOMPARE(scheduler.stats().admissionWaitCount, std::uint64_t(1U));

    // The old Ordered frame drains first (epoch barrier), then the LatestOnly slot.
    QVERIFY(!scheduler.take(PresentationScheduler::WakeClass::Latest).has_value());
    const auto old = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(old.has_value());
    QCOMPARE(old->frame.payload.metadata().frameIndex, std::uint64_t(1U));
    const auto latest = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(latest.has_value());
    QCOMPARE(latest->frame.payload.metadata().frameIndex, std::uint64_t(2U));
    QCOMPARE(latest->admittedAs, GraphicsDisplayQueuePolicy::LatestOnly);
}

void PresentationSchedulerTests::explicitLatestUsesByteLedger()
{
    // Explicit LatestOnly counts its bytes like every other mode: it shares
    // the pending cap, and an above-cap frame is admitted only exclusively.
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64, 128)));
    constexpr auto explicitLatest = PresentationScheduler::Mode::ExplicitLatest;
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", 40U * kMiB), explicitLatest)
                .submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 40U * kMiB);
    QCOMPARE(scheduler.configState().lastFrameBytes, 40U * kMiB);
    // 40 + 40 MiB exceeds the 64 MiB cap: a second source is rejected for capacity.
    const auto second = scheduler.submitWorker(sizedFrame(2U, "b", 40U * kMiB), explicitLatest);
    QCOMPARE(second.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    // An above-cap frame from another source is oversize while "a" is pending.
    const auto large = scheduler.submitWorker(sizedFrame(3U, "b", 100U * kMiB), explicitLatest);
    QCOMPARE(large.submission.status, GraphicsSubmitStatus::Oversize);
    // ... but may replace "a"'s only slot exclusively, up to the ceiling.
    const auto replace = scheduler.submitWorker(sizedFrame(4U, "a", 100U * kMiB), explicitLatest);
    QCOMPARE(replace.submission.status, GraphicsSubmitStatus::ReplacedPending);
    QCOMPARE(scheduler.stats().pendingBytes, 100U * kMiB);
    // Above the hard ceiling is always oversize.
    const auto huge = scheduler.submitWorker(sizedFrame(5U, "a", 200U * kMiB), explicitLatest);
    QCOMPARE(huge.submission.status, GraphicsSubmitStatus::Oversize);
    QCOMPARE(scheduler.stats().oversize, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().rejectedCapacity, std::uint64_t(1U));
}

void PresentationSchedulerTests::waiterOversizeAfterByteCapShrink()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 128, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 20U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> returned{false};
    std::atomic<GraphicsSubmitStatus> status{GraphicsSubmitStatus::Accepted};
    std::thread waiter([&]()
    {
        status.store(scheduler.submitWorker(sizedFrame(2U, {}, 80U * kMiB),
            PresentationScheduler::Mode::Configured).submission.status);
        returned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 64, 256)));
    QVERIFY(waitUntil([&]() { return returned.load(); }));
    waiter.join();
    QCOMPARE(status.load(), GraphicsSubmitStatus::Oversize);
    QCOMPARE(scheduler.stats().oversize, std::uint64_t(1U));
}

void PresentationSchedulerTests::readbackPendingUntilBarrierClears()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128, 256)));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, {}, 20U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128, 256)));
    auto state = scheduler.configState();
    QVERIFY(state.pending);
    QCOMPARE(state.pendingReason, std::string("ordered-drain"));
    QCOMPARE(state.requested.policy, GraphicsDisplayQueuePolicy::LatestOnly);
    QCOMPARE(state.effective.policy, GraphicsDisplayQueuePolicy::Ordered);
    QCOMPARE(state.lastFrameBytes, 20U * kMiB);
    QCOMPARE(state.effectiveDepthForLastFrame, std::uint32_t(2U));
    QCOMPARE(state.worstCaseRetainedBytes, 168U * kMiB);
    // 2 frames + 1 unnamed-source slot + in-flight + current.
    QCOMPARE(state.worstCaseProducerLeases, std::uint32_t(5U));

    const auto old = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(old.has_value());
    state = scheduler.configState();
    QVERIFY(!state.pending);
    QVERIFY(state.pendingReason.empty());
    QCOMPARE(state.effective.policy, GraphicsDisplayQueuePolicy::LatestOnly);

    // Per-source slots follow the registered source count, not the frame cap.
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b", "c", "d"}, cancelled);
    QCOMPARE(scheduler.configState().worstCaseProducerLeases, std::uint32_t(2U + 5U + 2U));
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128, 256)));
    QCOMPARE(scheduler.configState().worstCaseProducerLeases, std::uint32_t(2U + 2U));
}

void PresentationSchedulerTests::invalidPayloadRejectedNoSlot()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    const auto rejected = scheduler.submitWorker(GraphicsPresentationFrame{},
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::InvalidPayload);
    const auto stats = scheduler.stats();
    QCOMPARE(stats.input, std::uint64_t(1U));
    QCOMPARE(stats.invalidPayload, std::uint64_t(1U));
    QCOMPARE(stats.queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::unregisteredSourceReportsStatus()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);
    for (const auto policy : {GraphicsDisplayQueuePolicy::LatestOnly, GraphicsDisplayQueuePolicy::Ordered})
    {
        QVERIFY(scheduler.setConfig(configFor(policy, 2, 128)));
        const auto worker = scheduler.submitWorker(sizedFrame(1U, "missing", 1U * kMiB),
            PresentationScheduler::Mode::Configured);
        QCOMPARE(worker.submission.status, GraphicsSubmitStatus::UnregisteredSource);
        QVERIFY(!worker.submission.admitted());
        const auto gui = scheduler.submitGui(sizedFrame(2U, "missing", 1U * kMiB),
            PresentationScheduler::Mode::Configured);
        QCOMPARE(gui.submission.status, GraphicsSubmitStatus::UnregisteredSource);
    }
    const auto stats = scheduler.stats();
    QCOMPARE(stats.unregisteredSource, std::uint64_t(4U));
    QCOMPARE(stats.input, std::uint64_t(0U));
    QCOMPARE(stats.queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::latestBurst100NewestWins()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    for (std::uint64_t index = 1U; index <= 100U; ++index)
    {
        const auto result = scheduler.submitWorker(sizedFrame(index, "a", 1U * kMiB),
            PresentationScheduler::Mode::Configured);
        QVERIFY(result.submission.admitted());
    }
    const auto stats = scheduler.stats();
    QCOMPARE(stats.coalesced, std::uint64_t(99U));
    QCOMPARE(stats.queueDepth, std::uint64_t(1U));
    const auto newest = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(newest.has_value());
    QCOMPARE(newest->frame.payload.metadata().frameIndex, std::uint64_t(100U));
}

void PresentationSchedulerTests::orderedBurst100AllAdmittedInOrder()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    std::atomic<bool> done{false};
    std::atomic<int> admitted{0};
    std::thread producer([&]()
    {
        for (std::uint64_t index = 1U; index <= 100U; ++index)
        {
            if (scheduler.submitWorker(sizedFrame(index, {}, 1U * kMiB),
                    PresentationScheduler::Mode::Configured).submission.admitted())
            {
                admitted.fetch_add(1);
            }
        }
        done.store(true);
    });
    auto cleanup = qScopeGuard([&]()
    {
        std::vector<PresentationScheduler::Item> cancelled;
        scheduler.shutdown(cancelled);
        if (producer.joinable())
        {
            producer.join();
        }
    });
    std::vector<std::uint64_t> applied;
    QElapsedTimer timer;
    timer.start();
    while (applied.size() < 100U && timer.elapsed() < 10000)
    {
        auto item = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
        if (item)
        {
            applied.push_back(item->frame.payload.metadata().frameIndex);
        }
        else
        {
            QTest::qWait(1);
        }
    }
    QVERIFY(done.load());
    producer.join();
    QCOMPARE(admitted.load(), 100);
    QCOMPARE(applied.size(), std::size_t(100U));
    for (std::size_t index = 0; index < applied.size(); ++index)
    {
        QCOMPARE(applied[index], static_cast<std::uint64_t>(index + 1U));
    }
}

void PresentationSchedulerTests::strictLiveLatestCapDecreaseShutdownReclaimsLeases()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128, 256)));

    std::atomic<int> leases{0};
    auto storage = std::shared_ptr<const std::uint8_t>(
        new std::uint8_t[1],
        [&leases](const std::uint8_t* pointer)
        {
            leases.fetch_add(1);
            delete[] pointer;
        });
    auto shared = makeSizedSpan(16U * kMiB, std::move(storage));
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "a", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> strictReturned{false};
    std::thread strict([&]()
    {
        scheduler.submitWorker(sizedFrame(2U, "b", shared),
            PresentationScheduler::Mode::ExplicitStrict);
        strictReturned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64, 256)));
    shared = {};
    std::vector<PresentationScheduler::Item> released;
    scheduler.shutdown(released);
    QVERIFY(waitUntil([&]() { return strictReturned.load(); }));
    strict.join();
    released.clear();
    QCOMPARE(leases.load(), 1);
}

void PresentationSchedulerTests::toggle100ConcurrentIngressApplySequenceMonotonic()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    std::set<std::string> sources;
    for (int index = 0; index < 4; ++index)
    {
        sources.insert("s" + std::to_string(index));
    }
    scheduler.setRegisteredSources(std::move(sources), cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128, 256)));

    struct Record
    {
        std::string source;
        std::uint64_t sequence;
        std::uint64_t epoch;
    };
    std::mutex recordMutex;
    std::vector<Record> records;
    std::atomic<bool> stop{false};
    std::atomic<int> admitted{0};

    std::thread taker([&]()
    {
        while (!stop.load() || !scheduler.isIdle())
        {
            auto item = scheduler.take(PresentationScheduler::WakeClass::Fifo);
            if (!item)
            {
                item = scheduler.take(PresentationScheduler::WakeClass::Latest);
            }
            if (!item)
            {
                QTest::qWait(1);
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(recordMutex);
                records.push_back({item->sourceId, item->admissionSequence, item->configEpoch});
            }
            scheduler.markApplied(*item);
        }
    });

    std::thread toggler([&]()
    {
        for (int index = 0; index < 100; ++index)
        {
            const auto policy = index % 2 == 0
                ? GraphicsDisplayQueuePolicy::Ordered : GraphicsDisplayQueuePolicy::LatestOnly;
            scheduler.setConfig(configFor(policy, 2, 128, 256));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    std::vector<std::thread> producers;
    for (int source = 0; source < 4; ++source)
    {
        producers.emplace_back([&, source]()
        {
            const std::string sourceId = "s" + std::to_string(source);
            for (int index = 0; index < 25; ++index)
            {
                const auto result = scheduler.submitWorker(
                    sizedFrame(static_cast<std::uint64_t>(source * 1000 + index),
                               sourceId, 8U * kMiB),
                    PresentationScheduler::Mode::Configured);
                if (result.submission.admitted())
                {
                    admitted.fetch_add(1);
                }
            }
        });
    }
    toggler.join();
    for (std::thread& producer : producers)
    {
        producer.join();
    }
    stop.store(true);
    taker.join();

    QVERIFY(!records.empty());
    QVERIFY(admitted.load() > 0);
    std::map<std::string, std::uint64_t> lastSequence;
    std::uint64_t lastEpoch = 0;
    for (const Record& record : records)
    {
        const auto previous = lastSequence.find(record.source);
        if (previous != lastSequence.end())
        {
            QVERIFY(record.sequence > previous->second);
        }
        lastSequence[record.source] = record.sequence;
        QVERIFY(record.epoch >= lastEpoch);
        lastEpoch = record.epoch;
    }
}


void PresentationSchedulerTests::vectorAddressReuseCountsNewStorage()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64, 128)));

    const auto makeRangeFrame = [](const std::uint64_t index, std::string source,
                                   const int width, const int height)
    {
        GraphicsFrameBuilder builder;
        RangeFrame range;
        range.width = width;
        range.height = height;
        range.zValues = builder.adopt(std::vector<float>(static_cast<std::size_t>(width) * height, 1.0F)).value();
        builder.addRange("range", std::move(range), "Range");
        builder.content().metadata.frameIndex = index;
        GraphicsPresentationFrame frame;
        frame.payload = std::move(builder).publish().value();
        frame.sourceId = std::move(source);
        return frame;
    };

    // Apply a 60 MiB range frame, release the test's own handle and current,
    // then create and submit a new 60 MiB frame. Because the ledger holds a
    // GraphicsAllocationRef while counting current, frame 1's allocation
    // cannot be freed or reused (no ABA), and frame 2 counts as new pending storage.
    QVERIFY(scheduler.submitWorker(makeRangeFrame(1U, "a", 4096, 3840),
        PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    QVERIFY(current->frame.payload.ranges().size() == 1U);
    scheduler.markApplied(*current);
    current.reset();

    GraphicsPresentationFrame nextA = makeRangeFrame(2U, "a", 4096, 3840);

    QVERIFY(scheduler.submitWorker(makeRangeFrame(3U, "b", 4096, 2560),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 40U * kMiB);

    const auto rejected = scheduler.submitWorker(std::move(nextA),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(scheduler.stats().pendingBytes, 40U * kMiB);
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
}

void PresentationSchedulerTests::latestReplaceSharedCurrentRejected()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.setRegisteredSources({"current", "a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96, 128)));

    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(scheduler.submitWorker(sizedFrame(1U, "current", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);

    GraphicsPresentationFrame pendingA = sizedFrame(2U, "a", shared);
    {
        GraphicsFrameBuilder builder;
        builder.revise(pendingA.payload);
        addSizedImage(builder, "extra", makeSizedSpan(20U * kMiB));
        pendingA.payload = std::move(builder).publish().value();
    }
    QVERIFY(scheduler.submitWorker(std::move(pendingA),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.submitWorker(sizedFrame(3U, "b", 40U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 60U * kMiB);

    // Replacing a with X(90) must count the 20 MiB that a actually holds in
    // pending, not subtract the 60 MiB shared with current. Correct result:
    // 60 - 20 + 90 = 130 > 96, so the old frame stays.
    const auto rejected = scheduler.submitWorker(sizedFrame(4U, "a", 90U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(scheduler.stats().pendingBytes, 60U * kMiB);
    QCOMPARE(scheduler.stats().coalesced, std::uint64_t(0U));
}


void PresentationSchedulerTests::analysisRetainReleaseBalances()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    GraphicsFrameBuilder builder;
    RangeFrame range;
    range.width = 1024;
    range.height = 1024;
    range.zValues = builder.adopt(std::vector<float>(1024U * 1024U, 1.0F)).value();
    builder.addRange("range", std::move(range), "Range");
    const GraphicsFrame frame = std::move(builder).publish().value();

    const auto before = scheduler.stats().retainedBytes;
    scheduler.retainAnalysis(frame);
    QVERIFY(scheduler.stats().retainedBytes > before);
    const auto retainedOnce = scheduler.stats().retainedBytes;
    scheduler.retainAnalysis(frame);
    QCOMPARE(scheduler.stats().retainedBytes, retainedOnce);
    scheduler.releaseAnalysis(frame);
    QVERIFY(scheduler.stats().retainedBytes > before);
    scheduler.releaseAnalysis(frame);
    QCOMPARE(scheduler.stats().retainedBytes, before);
}

void PresentationSchedulerTests::rejectedVectorFramesDoNotRetainOwners()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64, 64)));

    std::weak_ptr<const std::uint8_t> weak;
    {
        auto owner = makeStorage();
        weak = owner;
        const GraphicsPresentationFrame frame = sizedFrame(
            1U, {}, makeSizedSpan(std::uint64_t(4096) * 4100U * sizeof(float), std::move(owner)));
        for (int index = 0; index < 20; ++index)
        {
            const auto rejected = scheduler.submitWorker(GraphicsPresentationFrame(frame),
                PresentationScheduler::Mode::Configured);
            QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::Oversize);
        }
    }
    QVERIFY(weak.expired());
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));
}


void PresentationSchedulerTests::countedAllocationRetainsOwnerUntilReleased()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128, 128)));

    // 1. Pending -> in-flight -> current retains the borrowed owner across
    //    destruction of all external handles until releaseCurrent() runs.
    std::weak_ptr<const std::uint8_t> weak;
    {
        auto storage = makeStorage();
        weak = storage;
        QVERIFY(scheduler.submitWorker(
            sizedFrame(1U, {}, 60U * kMiB, std::move(storage)),
            PresentationScheduler::Mode::Configured).submission.admitted());
    }
    QVERIFY(!weak.expired());
    auto item = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(item.has_value());
    scheduler.markApplied(*item);
    QCOMPARE(scheduler.stats().retainedBytes, 60U * kMiB);

    item.reset();
    QVERIFY(!weak.expired());
    scheduler.releaseCurrent();
    QVERIFY(weak.expired());
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));

    // 2. Previous current is released when markApplied transitions to a newer frame.
    std::weak_ptr<const std::uint8_t> weakOld;
    {
        auto oldStorage = makeStorage();
        weakOld = oldStorage;
        QVERIFY(scheduler.submitWorker(
            sizedFrame(2U, {}, 60U * kMiB, std::move(oldStorage)),
            PresentationScheduler::Mode::Configured).submission.admitted());
    }
    auto first = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(first.has_value());
    scheduler.markApplied(*first);
    first.reset();
    QVERIFY(!weakOld.expired());

    QVERIFY(scheduler.submitWorker(
        sizedFrame(3U, {}, 10U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    auto second = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(second.has_value());
    scheduler.markApplied(*second);
    second.reset();
    QVERIFY(weakOld.expired());
    QCOMPARE(scheduler.stats().retainedBytes, 10U * kMiB);
    scheduler.releaseCurrent();
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));
}

void PresentationSchedulerTests::inFlightVectorAnalysisNotDoubleCounted()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64, 128)));

    GraphicsFrameBuilder builder;
    RangeFrame range;
    range.width = 1024;
    range.height = 1024;
    range.zValues = builder.adopt(std::vector<float>(1024U * 1024U, 1.0F)).value();
    builder.addRange("range", std::move(range), "Range");
    builder.content().metadata.frameIndex = 1U;
    GraphicsPresentationFrame frame;
    frame.payload = std::move(builder).publish().value();
    QVERIFY(scheduler.submitWorker(std::move(frame),
        PresentationScheduler::Mode::Configured).submission.admitted());

    auto item = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(item.has_value());
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));

    // The in-flight frame already keeps its allocation alive. Live
    // retention must not double-count or leak retained bytes.
    scheduler.retainAnalysis(item->frame.payload, item->admissionSequence);
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));
    scheduler.releaseAnalysis(item->frame.payload);

    scheduler.markApplied(*item);
    QCOMPARE(scheduler.stats().retainedBytes, 4U * kMiB);
    scheduler.releaseCurrent();
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));
}

void PresentationSchedulerTests::unusedObservationSlotsDoNotCreateRows()
{
    SchedulerHarness harness;
    std::vector<PresentationScheduler::Item> cancelled;
    harness.scheduler.setRegisteredSources({"camA", "camB"}, cancelled);
    QCOMPARE(harness.scheduler.stats().perSource.size(), std::size_t(0));
    harness.scheduler.resetStats();
    QCOMPARE(harness.scheduler.stats().perSource.size(), std::size_t(0));
    harness.scheduler.setRegisteredSources({"camC"}, cancelled);
    QCOMPARE(harness.scheduler.stats().perSource.size(), std::size_t(0));
    harness.counters->sourcePaintCounter("camC")->fetch_add(1);
    QCOMPARE(harness.scheduler.stats().perSource.size(), std::size_t(1));
}

void PresentationSchedulerTests::unboundedObservationSlotsNeverCapOrMove()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    std::set<std::string> initial;
    for (int i = 0; i < 200; ++i)
    {
        initial.insert("src-" + std::to_string(i));
    }
    scheduler.setRegisteredSources(initial, cancelled);
    auto* ptr0 = harness.counters->sourcePaintCounter("src-0");
    auto* ptr199 = harness.counters->sourcePaintCounter("src-199");

    std::set<std::string> expanded = std::move(initial);
    for (int i = 200; i < 320; ++i)
    {
        expanded.insert("src-" + std::to_string(i));
    }
    scheduler.setRegisteredSources(expanded, cancelled);
    auto* ptr319 = harness.counters->sourcePaintCounter("src-319");

    QCOMPARE(harness.counters->sourcePaintCounter("src-0"), ptr0);
    QCOMPARE(harness.counters->sourcePaintCounter("src-199"), ptr199);
    ptr0->fetch_add(2, std::memory_order_relaxed);
    ptr319->fetch_add(5, std::memory_order_relaxed);

    const auto stats = scheduler.stats();
    QCOMPARE(stats.perSource.size(), std::size_t(2U));
    const auto find = [&](const std::string& id)
    {
        for (const auto& item : stats.perSource)
        {
            if (item.sourceId == id) return item;
        }
        return GraphicsSourcePresentationStats{};
    };
    QCOMPARE(find("src-0").painted, std::uint64_t(2U));
    QCOMPARE(find("src-319").painted, std::uint64_t(5U));

    scheduler.resetStats();
    QCOMPARE(ptr0->load(std::memory_order_relaxed), std::uint64_t(0U));
    QCOMPARE(ptr319->load(std::memory_order_relaxed), std::uint64_t(0U));
    QCOMPARE(harness.counters->sourcePaintCounter("src-0"), ptr0);
    QCOMPARE(harness.counters->sourcePaintCounter("src-319"), ptr319);
}

void PresentationSchedulerTests::warmedContributionPathDoesNotAllocate()
{
    graphics::PresentationPaintCounters counters;
    graphics::SourceContributionTracker tracker;
    std::size_t sourceSlots[12];
    for (std::size_t i = 0; i < 12; ++i)
        sourceSlots[i] = counters.ensureSlot("source-" + std::to_string(i));
    tracker.reserveSlots(12);
    const auto run = [&] {
        const auto revision = tracker.allocateRevision();
        tracker.submitConversion(revision, sourceSlots, 12, &counters);
        tracker.installRevision(revision, &counters);
        tracker.beginPaintOrRender();
        counters.notePaintCall();
        counters.notePaintedFrame();
        tracker.completePaint(&counters, true);
    };
    run();
    allocationCount = 0;
    countAllocations = true;
    run();
    countAllocations = false;
    QCOMPARE(allocationCount, std::size_t(0));
    QCOMPARE(counters.paintedFrames(), std::uint64_t(2));
}

}

QTEST_GUILESS_MAIN(PresentationSchedulerTests)

#include "PresentationSchedulerTests.moc"
