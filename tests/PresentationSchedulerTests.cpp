#include "QtTestHangLimit.h"
#include <QEventLoop>
#include <QTimer>
#include "engine/presentation/DerivedBuildPipeline.h"
#include "engine/presentation/LivePresentationCycle.h"
#include "engine/presentation/PresentationScheduler.h"
#include "graphics/PresentationCompletion.h"
#include "GraphicsResourceFixture.h"
#include "GraphicsImageFixture.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsBackingAccountingIdentity.h"
#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/GraphicsSharedBroker.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QRegularExpression>
#include <QSemaphore>
#include <QThread>
#include <QtTest/QtTest>

#include <algorithm>
#include <any>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <optional>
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

using graphics::presentation::DerivedBuildDelivery;
using graphics::presentation::DerivedBuildDiscardOutcome;
using graphics::presentation::DerivedBuildFinished;
using graphics::presentation::DerivedBuildKind;
using graphics::presentation::DerivedBuildPipeline;
using graphics::presentation::DerivedBuildRequest;
using graphics::presentation::DerivedBuildResult;
using graphics::presentation::LivePresentationCycle;
using graphics::presentation::PresentationItem;
using graphics::presentation::PresentationScheduler;

namespace
{
/** Test fixture payload: one frame and the logical source ID it targets. */
struct TestFrame
{
    GraphicsFrame payload;
    std::string sourceId;
    std::optional<GraphicsPresentationRouteToken> routeToken;
    /** Held by the request's terminal observer so tests can watch where it is destroyed. */
    std::function<void()> onApplied;
};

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
    GraphicsFrameAssembler builder;
    return builder.borrow<std::uint8_t>(std::move(owner), data, size, GraphicsBorrow::Immutable).value();
}

// Test-only implementation of the private capability. Two immutable
// wrappers over the same real owner carry an explicitly assigned identity.
// This exercises cross-module RTTI and ownership, not native broker pinning.
class FixtureBackingView final : public GraphicsAllocation,
                                 public graphics::storage::BackingAccountingIdentityProvider
{
public:
    FixtureBackingView(std::shared_ptr<const std::vector<std::uint8_t>> owner,
                       graphics::storage::BrokerBackingIdentity identity)
        : GraphicsAllocation(reinterpret_cast<std::byte*>(
              const_cast<std::uint8_t*>(owner->data())), owner->size(),
              GraphicsAllocationOrigin::Borrowed, identity.generation,
              GraphicsAllocationState::Published, identity.domain)
        , m_owner(std::move(owner)), m_identity(identity) {}

    bool brokerBackingIdentity(graphics::storage::BrokerBackingIdentity& identity) const noexcept override
    {
        identity = m_identity;
        return true;
    }

private:
    void destroy() noexcept override { delete this; }
    std::shared_ptr<const std::vector<std::uint8_t>> m_owner;
    graphics::storage::BrokerBackingIdentity m_identity;
};

class FixtureBackingAllocator final : public GraphicsFrameAllocator
{
public:
    FixtureBackingAllocator(std::shared_ptr<const std::vector<std::uint8_t>> owner,
                            graphics::storage::BrokerBackingIdentity identity)
        : m_owner(std::move(owner)), m_identity(identity) {}

    GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t, std::size_t) noexcept override
    {
        return GraphicsFrameError::InvalidInput;
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        GraphicsAllocationOrigin origin, std::size_t bytes, ExternalAllocationFactory, void*) noexcept override
    {
        if (origin != GraphicsAllocationOrigin::Borrowed || bytes != 16U)
            return GraphicsFrameError::InvalidInput;
        auto* view = new (std::nothrow) FixtureBackingView(m_owner, m_identity);
        if (!view) return GraphicsFrameError::Allocation;
        return GraphicsAllocationRef::adoptNew(view);
    }

private:
    std::shared_ptr<const std::vector<std::uint8_t>> m_owner;
    graphics::storage::BrokerBackingIdentity m_identity;
};

GraphicsSpan<std::uint8_t> fixtureBackingSpan(
    const std::shared_ptr<const std::vector<std::uint8_t>>& owner,
    const graphics::storage::BrokerBackingIdentity& identity, std::size_t offset)
{
    GraphicsFrameContext context(std::make_shared<FixtureBackingAllocator>(owner, identity));
    GraphicsFrameAssembler builder(context);
    return builder.borrow(owner, owner->data() + offset, 16U, GraphicsBorrow::Immutable).value();
}

void addSizedImage(
    GraphicsFrameAssembler& builder,
    const char* id,
    const GraphicsSpan<std::uint8_t>& span)
{
    ImageSamples samples;
    samples.width = 2;
    samples.height = 2;
    samples.format = GraphicsPixelFormat::RGB8;
    samples.stride = 8;
    samples.addTo(builder, span, id, id);
}

TestFrame sizedFrame(
    const std::uint64_t index,
    std::string source,
    const GraphicsSpan<std::uint8_t>& span)
{
    GraphicsFrameAssembler builder;
    addSizedImage(builder, "image", span);
    builder.content().metadata.frameIndex = index;
    TestFrame frame;
    frame.payload = std::move(builder).publish().value();
    frame.sourceId = std::move(source);
    return frame;
}

TestFrame sizedFrame(
    const std::uint64_t index,
    std::string source = {},
    const std::uint64_t declaredBytes = 64,
    std::shared_ptr<const std::uint8_t> storage = {})
{
    return sizedFrame(index, std::move(source), makeSizedSpan(declaredBytes, std::move(storage)));
}

TestFrame frameFor(const std::uint64_t index, std::string source = {})
{
    return sizedFrame(index, std::move(source), 64U);
}

GraphicsPresentationConfig configFor(
    const GraphicsDisplayQueuePolicy policy,
    const std::uint32_t frames,
    const std::uint64_t capMiB)
{
    GraphicsPresentationConfig config;
    config.policy = policy;
    config.maxPendingFrames = frames;
    config.maxPendingBytes = capMiB * kMiB;
    return config;
}


/** A binding whose slot is not registered: the scheduler refuses it as an unregistered source. */
GraphicsSourceBinding unregisteredBinding()
{
    return GraphicsSourceBinding{0xFFFFU, 1U};
}

/** Resolves the fixture's logical source ID to the scheduler's current binding. */
PresentationScheduler::Request toRequest(PresentationScheduler& scheduler, TestFrame&& frame)
{
    PresentationScheduler::Request request;
    request.frame = std::move(frame.payload);
    request.routeToken = std::move(frame.routeToken);
    if (frame.onApplied)
    {
        request.onOutcome = [hold = std::move(frame.onApplied)](const GraphicsFrameEvent&) { hold(); };
    }
    if (!frame.sourceId.empty())
    {
        const auto binding = scheduler.bindingForId(frame.sourceId);
        // An unknown ID maps to a slot that is not registered.
        request.source = binding ? *binding : unregisteredBinding();
    }
    return request;
}

PresentationScheduler::WorkerResult submitWorker(
    PresentationScheduler& scheduler, TestFrame&& frame, const PresentationScheduler::Mode mode)
{
    return scheduler.submitWorker(toRequest(scheduler, std::move(frame)), mode);
}

PresentationScheduler::GuiResult submitGui(
    PresentationScheduler& scheduler, TestFrame&& frame, const PresentationScheduler::Mode mode)
{
    return scheduler.submitGui(toRequest(scheduler, std::move(frame)), mode);
}

/** Registers the IDs in sorted order; registered source `i` takes slot `i + 1`. */
void registerSources(PresentationScheduler& scheduler, const std::set<std::string>& ids,
                     std::vector<PresentationScheduler::Item>& cancelled)
{
    scheduler.setRegisteredSources(std::vector<std::string>(ids.begin(), ids.end()), cancelled);
}

std::string sourceIdOf(PresentationScheduler& scheduler, const PresentationScheduler::Item& item)
{
    (void)scheduler;
    return std::to_string(item.request.source.slot);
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
bool waitUntil(Predicate predicate, const int timeoutMs = graphics_test::hangLimitMs)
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

namespace
{

using Cycle = LivePresentationCycle;

PresentationItem makeItem(const std::uint64_t sequence = 7)
{
    PresentationItem item;
    item.admissionSequence = sequence;
    return item;
}

Cycle::BarrierKey makeKey(const char* tabId, const char* targetIdentity = "res")
{
    Cycle::BarrierKey key;
    key.tabId = QString::fromLatin1(tabId);
    key.tabGeneration = 3;
    key.hostBindingGeneration = 5;
    key.targetIdentity = QString::fromLatin1(targetIdentity);
    return key;
}

/** Settle-time owner resolution, mirroring GraphicsViewer's hostForTab predicate. */
std::function<bool(const Cycle::BarrierKey&)> ownerIs(const QHash<QString, std::uintptr_t>& owners,
                                                     const std::uintptr_t hostIdentity)
{
    return [owners, hostIdentity](const Cycle::BarrierKey& key) {
        return owners.value(key.tabId, 0) == hostIdentity;
    };
}

/** Widget-free owner double: counts ingress callbacks and captures results. */
struct Harness
{
    int pauses = 0;
    int resumes = 0;
    int finishedCount = 0;
    bool anyLive = true;
    bool finishFromAnyLiveCallback = false;
    bool diagnostics = false;
    quint64 diagnosticEpochValue = 0;
    std::any lastResult;
    bool finishedOnGuiThread = false;
    int diagnosticEpochQueries = 0;

    Cycle cycle{
        Cycle::Callbacks{
            [this]() { ++pauses; },
            [this]() { ++resumes; },
            [this]() {
                if (finishFromAnyLiveCallback)
                {
                    finishFromAnyLiveCallback = false;
                    cycle.finishAndResumeIngress();
                }
                return anyLive;
            },
            [this](std::any result) {
                ++finishedCount;
                lastResult = std::move(result);
                finishedOnGuiThread = QThread::currentThread() == qApp->thread();
            },
            [this]() { return diagnostics; },
            [this]() {
                ++diagnosticEpochQueries;
                return diagnosticEpochValue;
            }},
        nullptr};

    void begin()
    {
        PresentationItem item = makeItem();
        auto root = std::make_shared<GraphicsFrame>();
        QVERIFY(cycle.beginCycle(item, root));
    }

    void armAndComplete(std::vector<Cycle::BarrierKey> keys)
    {
        const std::uint64_t serial = cycle.activeSerial();
        QVERIFY(cycle.activeSerial() != 0);
        QVERIFY(cycle.armBarrier(serial, std::move(keys)));
        cycle.completeBarrierRegistration(serial);
    }
};

/** Gate controlling how many leading fake builds block their worker. */
struct DerivedGate
{
    QSemaphore entered{0};
    QSemaphore release{0};
    std::atomic<int> enteredCount{0};
    std::atomic<int> blockBudget{0};
    std::atomic<int> invocations{0};
};

/** Fake builder: blocks while budget remains, then returns a payload marker. */
std::function<DerivedBuildResult(const DerivedBuildRequest&, const std::atomic<bool>&)> gatedDerivedBuilder(
    const std::shared_ptr<DerivedGate>& gate, const bool throwAfterGate = false)
{
    return [gate, throwAfterGate](const DerivedBuildRequest&, const std::atomic<bool>&) -> DerivedBuildResult {
        gate->invocations.fetch_add(1);
        if (gate->blockBudget.fetch_sub(1) > 0)
        {
            gate->enteredCount.fetch_add(1);
            gate->entered.release();
            gate->release.acquire();
        }
        if (throwAfterGate)
        {
            throw std::bad_alloc();
        }
        DerivedBuildResult result;
        result.rowPointStarts = {0, 1};
        return result;
    };
}

DerivedBuildRequest makeDerivedRequest(const std::uint64_t conversionRevision, const QString& tabId = QStringLiteral("tab-a"))
{
    DerivedBuildRequest request;
    request.kind = DerivedBuildKind::PointCloud;
    request.conversionRevision = conversionRevision;
    request.fence.tabId = tabId;
    return request;
}

/** Widget-free owner double for DerivedBuildPipeline, mirroring the viewer's verdicts. */
struct DerivedHarness
{
    using DiscardRecord = std::pair<std::uint64_t, DerivedBuildDiscardOutcome>;

    std::vector<DiscardRecord> discards;
    std::vector<std::uint64_t> installed;
    std::vector<DerivedBuildFinished> delivered;
    QString activeTabId = QStringLiteral("tab-a");
    bool taskActive = false;
    int taskBegins = 0;
    int taskEnds = 0;
    int statusRefreshes = 0;
    int completionsRun = 0;
    bool destroyPipelineOnDeliver = false;
    /** Display a finished build although a newer one of the same tab waits, as the viewer does. */
    bool showSuperseded = false;
    /** One-shot re-entry hooks: each runs once inside the named callback. */
    std::function<void()> onDiscard;
    std::function<void()> onDeliver;
    std::function<void()> onPrepare;
    std::function<void()> onTaskBegin;
    std::function<void()> onTaskEnd;
    std::unique_ptr<DerivedBuildPipeline> pipeline;

    static void runOnce(std::function<void()>& hook)
    {
        if (const auto run = std::exchange(hook, nullptr)) run();
    }

    /** How often this conversion revision was settled, by install or discard. */
    [[nodiscard]] int settlements(const std::uint64_t revision) const
    {
        const auto discarded = std::count_if(discards.begin(), discards.end(),
            [revision](const DiscardRecord& record) { return record.first == revision; });
        return static_cast<int>(discarded + std::count(installed.begin(), installed.end(), revision));
    }

    void makePipeline(std::function<DerivedBuildResult(const DerivedBuildRequest&, const std::atomic<bool>&)> build)
    {
        pipeline = std::make_unique<DerivedBuildPipeline>(DerivedBuildPipeline::Callbacks{
            [this](const std::uint64_t revision, const DerivedBuildDiscardOutcome outcome) {
                discards.emplace_back(revision, outcome);
                runOnce(onDiscard);
            },
            [this](DerivedBuildFinished finished) { return deliver(std::move(finished)); },
            [this](const graphics::presentation::DerivedBuildFence& fence, DerivedBuildKind) {
                graphics::presentation::DerivedBuildPreparation preparation;
                preparation.forActiveTab = fence.tabId.isEmpty() || fence.tabId == activeTabId;
                runOnce(onPrepare);
                return preparation;
            },
            std::move(build),
            [this](const bool active, DerivedBuildKind) {
                if (active)
                {
                    if (!taskActive)
                    {
                        taskActive = true;
                        ++taskBegins;
                        runOnce(onTaskBegin);
                    }
                }
                else if (taskActive)
                {
                    taskActive = false;
                    ++taskEnds;
                    runOnce(onTaskEnd);
                }
            },
            [this]() { ++statusRefreshes; }});
    }

    DerivedBuildDelivery deliver(DerivedBuildFinished finished)
    {
        delivered.push_back(finished);
        runOnce(onDeliver);
        if (destroyPipelineOnDeliver)
        {
            destroyPipelineOnDeliver = false;
            pipeline.reset();
            return {true, true};
        }
        const bool superseded = showSuperseded && pipeline != nullptr && !finished.cancelled
            && pipeline->hasPendingForTab(finished.result.fence.tabId);
        if (pipeline == nullptr || (finished.result.generation != pipeline->generation() && !superseded))
        {
            return {false, false};
        }
        if (finished.result.rowPointStarts.empty())
        {
            discards.emplace_back(finished.result.conversionRevision, DerivedBuildDiscardOutcome::StaleDiscarded);
            return {true, true};
        }
        installed.push_back(finished.result.conversionRevision);
        return {true, true};
    }

    void parkCompletion()
    {
        pipeline->parkCompletion([this]() { ++completionsRun; });
    }
};

} // namespace

class PresentationSchedulerTests final : public QObject
{
    Q_OBJECT

private slots:
    void parityOrderedWorkerCapacityOne();
    void guiSnapshotDrainIsBounded();
    void guiNeverJumpsQueuedWorkerItems();
    void configuredGuiSyncRejectsOnlyAboveCeiling();
    void configuredGuiDrainsPastWaitingTicket();
    void parityGuiDrainFifo();
    void fencedGuiOrderedRejectsBehindWaitingTicket();
    void shutdownWakesAllWaiters();
    void parityGuiRejectPausedFull();
    void parityLatestCoalesceKeepsOrder();
    void parityAlternation();
    void noCallbackUnderLock();
    void onePostedWakePerClassUnderStall();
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
    void sharedStorageCountedOnce();
    void capabilityBackingAccountingRetainsDistinctWrappers();
    void nativeBrokerBackingAccountingRetainsDistinctPins();
    void nativeBrokerBackingNamespacesStayDistinct();
    void sharedSlicesAndExclusiveZeroCredit();
    void latestSlotsAreNotBoundedByFifoDepth();
    void paintCountersStayStableAndReset();
    void targetRevisionTracksExactPaint();
    void targetReceiptEnqueueDoesNotAllocate();
    void targetSettlePreservesRevisionAndContribution();
    void sharedStoragePendingAndCurrentNotDoubleSubtracted();
    void ticketOrderFifoAmongWaiters();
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
    void blockedWorkerRechecksIncarnationAfterStatsReset();
    void exclusiveOversizeRejectsZeroCreditOccupant();
    void currentSourcesReleaseSharedBackingExactlyOnce();
    void warmedGuiAdmissionAllocationIsSteadyAndSourceIndependent();
    void currentSourcesRetainSharedBacking();
    void retainedReleaseTransfersSharedPendingWithoutRefusal();
    void managedDomainRejectsLocalPayload();
    void guiDrainCompletesConfigSwitch();
    void waiterSwitchesToLatestOnPolicyChange();
    void explicitLatestUsesByteLedger();
    void waiterOversizeAfterByteCapShrink();
    void readbackPendingUntilBarrierClears();
    void toggle100ConcurrentIngressApplySequenceMonotonic();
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
    void removedSourcesKeepBoundedCounts();
    void replacedSourcesDoNotLendTheirSlotsToTheReplacement();
    void warmedContributionPathDoesNotAllocate();

    // LivePresentationCycle: the paired calculate, commit and pace cycle.
    void throwingCalculationStillDeliversOneCompletion()
    {
        Harness harness;
        harness.begin();
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Live calculation failed"));
        QVERIFY(harness.cycle.dispatchCalculation([]() -> std::any { throw std::bad_alloc(); }));
        QTRY_COMPARE(harness.finishedCount, 1);
        QVERIFY(!harness.lastResult.has_value());
        QVERIFY(harness.finishedOnGuiThread);
        QVERIFY(harness.cycle.finishAndResumeIngress());
        QCOMPARE(harness.resumes, 1);
    }

    void beginPausesIngressOnce()
    {
        Harness harness;
        harness.begin();
        QCOMPARE(harness.pauses, 1);
        QVERIFY(harness.cycle.isActive());
        QCOMPARE(harness.cycle.activeSerial(), std::uint64_t(1));

        PresentationItem second = makeItem(9);
        auto root = std::make_shared<GraphicsFrame>();
        QVERIFY(!harness.cycle.beginCycle(second, root));
        QCOMPARE(second.admissionSequence, std::uint64_t(9));
        QCOMPARE(harness.pauses, 1);
    }

    void settleBeforeRegistrationCompleteDoesNotResume()
    {
        Harness harness;
        harness.anyLive = false;
        harness.begin();
        const std::uint64_t serial = harness.cycle.activeSerial();
        const Cycle::BarrierKey key = makeKey("tab-a");
        QVERIFY(harness.cycle.armBarrier(serial, {key}));
        harness.cycle.settleBarrierTarget(serial, key);
        QCOMPARE(harness.resumes, 0);
        QVERIFY(harness.cycle.isActive());

        harness.cycle.completeBarrierRegistration(serial);
        QCOMPARE(harness.resumes, 1);
        QVERIFY(!harness.cycle.isActive());
    }

    void settleAfterRegistrationCompleteTakesSlackThenResumesOnce()
    {
        Harness harness;
        harness.begin();
        const std::uint64_t serial = harness.cycle.activeSerial();
        const Cycle::BarrierKey key = makeKey("tab-a");
        QVERIFY(harness.cycle.armBarrier(serial, {key}));
        harness.cycle.completeBarrierRegistration(serial);
        QCOMPARE(harness.resumes, 0);
        QVERIFY(harness.cycle.isActive());

        harness.cycle.settleBarrierTarget(serial, key);
        QVERIFY(harness.cycle.resumeDelayMs() >= 2);
        QVERIFY(harness.cycle.resumeTimerActive());
        QTRY_VERIFY_WITH_TIMEOUT(harness.resumes == 1, graphics_test::hangLimitMs);
        QVERIFY(!harness.cycle.isActive());
    }

    void duplicateAndUnknownKeysAreIdempotent()
    {
        Harness harness;
        harness.anyLive = false;
        harness.begin();
        const std::uint64_t serial = harness.cycle.activeSerial();
        const Cycle::BarrierKey key = makeKey("tab-a");
        QVERIFY(harness.cycle.armBarrier(serial, {key}));
        harness.cycle.completeBarrierRegistration(serial);

        harness.cycle.settleBarrierTarget(serial, makeKey("tab-other"));
        QCOMPARE(harness.resumes, 0);
        harness.cycle.settleBarrierTarget(serial, key);
        harness.cycle.settleBarrierTarget(serial, key);
        QCOMPARE(harness.resumes, 1);
        QVERIFY(!harness.cycle.finishAndResumeIngress());
        QCOMPARE(harness.resumes, 1);
    }

    void settleByTabOnlySettlesThatTab()
    {
        Harness harness;
        harness.anyLive = false;
        harness.begin();
        const std::uint64_t serial = harness.cycle.activeSerial();
        const Cycle::BarrierKey first = makeKey("tab-a", "r1");
        const Cycle::BarrierKey second = makeKey("tab-b", "r2");
        QVERIFY(harness.cycle.armBarrier(serial, {first, second}));
        harness.cycle.completeBarrierRegistration(serial);

        harness.cycle.settleBarrierTargetsForTab(QStringLiteral("tab-a"));
        QCOMPARE(harness.resumes, 0);
        harness.cycle.settleBarrierTargetsForTab(QStringLiteral("tab-b"));
        QCOMPARE(harness.resumes, 1);
    }

    void settleByHostOnlySettlesThatHost()
    {
        Harness harness;
        harness.anyLive = false;
        harness.begin();
        const std::uint64_t serial = harness.cycle.activeSerial();
        QVERIFY(harness.cycle.armBarrier(
            serial, {makeKey("tab-a", "r1"), makeKey("tab-b", "r2")}));
        harness.cycle.completeBarrierRegistration(serial);

        const QHash<QString, std::uintptr_t> owners{
            {QStringLiteral("tab-a"), 0xA}, {QStringLiteral("tab-b"), 0xB}};
        harness.cycle.settleBarrierTargetsMatching(ownerIs(owners, 0xA), false);
        QCOMPARE(harness.resumes, 0);
        harness.cycle.settleBarrierTargetsMatching(ownerIs(owners, 0xB), false);
        QCOMPARE(harness.resumes, 1);
    }

    void settleResolvesOwnerAtSettleTimeAfterTransfer()
    {
        // Guard the settle-time owner rule: tab-a starts on host 0xA and
        // tab-b on host 0xC; tab-a then transfers to host 0xC while both
        // keys are pending. Settling the old host 0xA must settle nothing,
        // and settling host 0xC must settle BOTH keys (the owner is resolved
        // when settling, not when the barrier was armed).
        Harness harness;
        harness.anyLive = false;
        harness.begin();
        const std::uint64_t serial = harness.cycle.activeSerial();
        QVERIFY(harness.cycle.armBarrier(
            serial, {makeKey("tab-a", "r1"), makeKey("tab-b", "r2")}));
        harness.cycle.completeBarrierRegistration(serial);

        QHash<QString, std::uintptr_t> owners{
            {QStringLiteral("tab-a"), 0xC}, {QStringLiteral("tab-b"), 0xC}};
        harness.cycle.settleBarrierTargetsMatching(ownerIs(owners, 0xA), false);
        QCOMPARE(harness.resumes, 0);
        QVERIFY(harness.cycle.isActive());
        harness.cycle.settleBarrierTargetsMatching(ownerIs(owners, 0xC), false);
        QCOMPARE(harness.resumes, 1);
    }

    void settleByHostImmediateBypassesSlack()
    {
        Harness harness;
        harness.begin();
        const std::uint64_t serial = harness.cycle.activeSerial();
        QVERIFY(harness.cycle.armBarrier(serial, {makeKey("tab-a")}));
        harness.cycle.completeBarrierRegistration(serial);

        const QHash<QString, std::uintptr_t> owners{{QStringLiteral("tab-a"), 0xA}};
        harness.cycle.settleBarrierTargetsMatching(ownerIs(owners, 0xA), true);
        QCOMPARE(harness.resumes, 1);
        QCOMPARE(harness.cycle.resumeDelayMs(), 0);
        QVERIFY(!harness.cycle.isActive());
    }

    void lateSettleOfOldSerialIsIgnored()
    {
        Harness harness;
        harness.anyLive = false;
        harness.begin();
        const std::uint64_t oldSerial = harness.cycle.activeSerial();
        const Cycle::BarrierKey key = makeKey("tab-a");
        QVERIFY(harness.cycle.armBarrier(oldSerial, {key}));
        harness.cycle.completeBarrierRegistration(oldSerial);
        harness.cycle.settleBarrierTarget(oldSerial, key);
        QCOMPARE(harness.resumes, 1);

        harness.begin();
        const std::uint64_t newSerial = harness.cycle.activeSerial();
        QVERIFY(newSerial > oldSerial);
        QVERIFY(harness.cycle.armBarrier(newSerial, {key}));
        harness.cycle.completeBarrierRegistration(newSerial);
        harness.cycle.settleBarrierTarget(oldSerial, key);
        QCOMPARE(harness.resumes, 1);
        QVERIFY(harness.cycle.isActive());
        harness.cycle.settleBarrierTarget(newSerial, key);
        QCOMPARE(harness.resumes, 2);
    }

    void slackBoundariesAndHzCap()
    {
        // 25% of the measured cost, rounded up, minimum 2 ms.
        QCOMPARE(Cycle::decideSlackDelayMs(0, 0), 2);
        QCOMPARE(Cycle::decideSlackDelayMs(4000, 0), 2);
        QCOMPARE(Cycle::decideSlackDelayMs(4001, 0), 2);
        QCOMPARE(Cycle::decideSlackDelayMs(8000, 0), 2);
        QCOMPARE(Cycle::decideSlackDelayMs(8001, 0), 3);
        QCOMPARE(Cycle::decideSlackDelayMs(40000, 0), 10);
        QCOMPARE(Cycle::decideSlackDelayMs(40001, 0), 11);
        // The Hz cap widens the slack so the whole cycle meets the period.
        QCOMPARE(Cycle::decideSlackDelayMs(0, 1000), 2);
        QCOMPARE(Cycle::decideSlackDelayMs(4000, 1000), 2);
        QCOMPARE(Cycle::decideSlackDelayMs(8000, 10), 92);
        QCOMPARE(Cycle::decideSlackDelayMs(100000, 10), 25);
        QCOMPARE(Cycle::decideSlackDelayMs(0, 1), 1000);
        QCOMPARE(Cycle::decideSlackDelayMs(0, -5), 2);
    }

    void cappedCycleWaitsForMonotonicDeadline_data()
    {
        QTest::addColumn<bool>("diagnostics");
        QTest::newRow("diagnostics-off") << false;
        QTest::newRow("diagnostics-on") << true;
    }

    void cappedCycleWaitsForMonotonicDeadline()
    {
        QFETCH(bool, diagnostics);
        Harness harness;
        harness.diagnostics = diagnostics;
        harness.diagnosticEpochValue = 5;
        harness.cycle.setMaxHz(20);
        harness.begin();
        const auto serial = harness.cycle.activeSerial();
        harness.armAndComplete({});
        QVERIFY(harness.cycle.resumeTimerActive());
        QCOMPARE(harness.pauses, 1);

        // A timer observation may precede the monotonic deadline.
        // Keep this ordinary 20 Hz cycle active until its measured period has elapsed.
        harness.cycle.resumeTimeoutAtElapsedForTest(45'500'000);
        QCOMPARE(harness.resumes, 0);
        QVERIFY(harness.cycle.isActive());
        QCOMPARE(harness.cycle.activeSerial(), serial);
        QCOMPARE(harness.cycle.resumeTimer()->interval(), 5);
        QVERIFY(harness.cycle.resumeTimerActive());

        harness.cycle.resumeTimeoutAtElapsedForTest(49'999'999);
        QCOMPARE(harness.resumes, 0);
        QCOMPARE(harness.cycle.activeSerial(), serial);
        QCOMPARE(harness.cycle.resumeTimer()->interval(), 1);
        QVERIFY(harness.cycle.resumeTimerActive());

        harness.cycle.resumeTimeoutAtElapsedForTest(50'000'000);
        QCOMPARE(harness.resumes, 1);
        QVERIFY(!harness.cycle.isActive());
        QVERIFY(!harness.cycle.resumeTimerActive());
        QCOMPARE(harness.cycle.diagnosticEarlyResumeWakes(), quint64(diagnostics ? 2 : 0));
        QCOMPARE(harness.cycle.diagnosticEarlyResumeMaxNs(), quint64(diagnostics ? 4'500'000 : 0));
        harness.cycle.resetDiagnosticTiming();
        QCOMPARE(harness.cycle.diagnosticEarlyResumeWakes(), quint64(0));
        QCOMPARE(harness.cycle.diagnosticEarlyResumeMaxNs(), quint64(0));
    }

    void cappedCycleExplicitFinishDoesNotWaitForDeadline()
    {
        Harness harness;
        harness.cycle.setMaxHz(20);
        harness.begin();
        harness.armAndComplete({});
        QVERIFY(harness.cycle.resumeTimerActive());
        QVERIFY(harness.cycle.finishAndResumeIngress());
        QCOMPARE(harness.resumes, 1);
        QVERIFY(!harness.cycle.isActive());
        QVERIFY(!harness.cycle.resumeTimerActive());
    }

    void noLiveBindingLeftFinishesWithoutSlack()
    {
        Harness harness;
        harness.anyLive = false;
        harness.diagnostics = true;
        harness.diagnosticEpochValue = 5;
        harness.begin();
        harness.cycle.setMaxHz(10);
        harness.armAndComplete({});
        QCOMPARE(harness.resumes, 1);
        QCOMPARE(harness.cycle.resumeDelayMs(), 0);
        QVERIFY(!harness.cycle.isActive());
        QCOMPARE(harness.cycle.diagnosticTiming().count, quint64(1));
    }

    void measuredWorkWidensSlack()
    {
        Harness harness;
        harness.begin();
        harness.cycle.captureRequestRevision();
        QVERIFY(harness.cycle.dispatchCalculation([]() -> std::any {
            QThread::msleep(30);
            return std::any(42);
        }));
        QTRY_VERIFY_WITH_TIMEOUT(harness.finishedCount == 1, graphics_test::hangLimitMs);
        QCOMPARE(std::any_cast<int>(harness.lastResult), 42);
        QVERIFY(harness.finishedOnGuiThread);

        harness.armAndComplete({});
        QVERIFY(harness.cycle.lastCostUs() >= 30000);
        QVERIFY(harness.cycle.resumeDelayMs() >= 8);
        QTRY_VERIFY_WITH_TIMEOUT(harness.resumes == 1, graphics_test::hangLimitMs);
    }

    void invalidationWhileCalculatingIsObservable()
    {
        Harness harness;
        harness.begin();
        harness.cycle.captureRequestRevision();
        auto entered = std::make_shared<QSemaphore>(0);
        auto release = std::make_shared<QSemaphore>(0);
        QVERIFY(harness.cycle.dispatchCalculation([entered, release]() -> std::any {
            entered->release();
            release->acquire();
            return std::any(7);
        }));
        QVERIFY(entered->tryAcquire(1, graphics_test::hangLimitMs));
        harness.cycle.invalidateForRequestEdit();
        harness.cycle.invalidateForClearOrTopology();
        QVERIFY(harness.cycle.activeEpoch() != harness.cycle.epoch());
        QVERIFY(harness.cycle.activeRequestRevision() != harness.cycle.requestRevision());
        release->release();
        QTRY_VERIFY_WITH_TIMEOUT(harness.finishedCount == 1, graphics_test::hangLimitMs);
        QCOMPARE(std::any_cast<int>(harness.lastResult), 7);
    }

    void finishFromInsideCallbackResumesExactlyOnce()
    {
        Harness harness;
        harness.finishFromAnyLiveCallback = true;
        harness.begin();
        harness.armAndComplete({});
        QCOMPARE(harness.resumes, 1);
        QVERIFY(!harness.cycle.isActive());
        QVERIFY(!harness.cycle.resumeTimerActive());
        QVERIFY(!harness.cycle.finishAndResumeIngress());
        QCOMPARE(harness.resumes, 1);
    }

    void dispatchWithoutActiveCycleIsRejected()
    {
        Cycle cycle{Cycle::Callbacks{}, nullptr};
        QVERIFY(!cycle.dispatchCalculation([]() -> std::any { return std::any(1); }));
        QVERIFY(!cycle.finishAndResumeIngress());
    }

    void destructionWhileWorkerRunsDeliversNothing()
    {
        auto entered = std::make_shared<QSemaphore>(0);
        auto release = std::make_shared<QSemaphore>(0);
        auto finished = std::make_shared<int>(0);
        auto resumes = std::make_shared<int>(0);
        auto cycle = std::make_unique<Cycle>(Cycle::Callbacks{
            nullptr,
            [resumes]() { ++*resumes; },
            nullptr,
            [finished](std::any) { ++*finished; },
            nullptr,
            nullptr});
        PresentationItem item = makeItem();
        QVERIFY(cycle->beginCycle(item, std::make_shared<GraphicsFrame>()));
        QVERIFY(cycle->dispatchCalculation([entered, release]() -> std::any {
            entered->release();
            release->acquire();
            return std::any(3);
        }));
        QVERIFY(entered->tryAcquire(1, graphics_test::hangLimitMs));
        release->release();
        // Destroy without returning to the event loop: the queued finish
        // must be discarded, never delivered into the dead owner.
        cycle.reset();
        QCoreApplication::processEvents();
        QCOMPARE(*finished, 0);
        QCOMPARE(*resumes, 0);
    }

    // DerivedBuildPipeline: one running plus one pending build, latest wins.
    void derivedLatestWinsDiscardsReplacedPendingOnce()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(103)));
        const std::vector<DerivedHarness::DiscardRecord> replaced{
            {102, DerivedBuildDiscardOutcome::Superseded}};
        QVERIFY(harness.discards == replaced);

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(harness.installed.size() == 1U, graphics_test::hangLimitMs);
        QCOMPARE(harness.installed.front(), std::uint64_t(103));
        QCOMPARE(harness.delivered.size(), std::size_t(2U));
        QCOMPARE(harness.delivered[0].result.conversionRevision, std::uint64_t(101));
        QCOMPARE(harness.delivered[1].result.conversionRevision, std::uint64_t(103));
        const std::vector<DerivedHarness::DiscardRecord> expected{
            {102, DerivedBuildDiscardOutcome::Superseded},
            {101, DerivedBuildDiscardOutcome::StaleDiscarded}};
        QVERIFY(harness.discards == expected);
        QCOMPARE(harness.taskBegins, 1);
        QCOMPARE(harness.taskEnds, 1);
        QCOMPARE(harness.statusRefreshes, 1);
        QVERIFY(!harness.pipeline->inFlight());
    }

    void derivedDisplayedSupersededResultEndsIndicatorBeforeNextFinishes()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(2);
        DerivedHarness harness;
        harness.showSuperseded = true;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(2); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));
        harness.parkCompletion();

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(gate->enteredCount.load() == 2, graphics_test::hangLimitMs);
        QCOMPARE(harness.installed, std::vector<std::uint64_t>({101}));
        QVERIFY(harness.discards.empty());
        QCOMPARE(harness.taskEnds, 1);
        QCOMPARE(harness.statusRefreshes, 1);
        // Pacing observers still wait for the newest build.
        QCOMPARE(harness.completionsRun, 0);
        QVERIFY(harness.pipeline->isRunning());

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(!harness.pipeline->inFlight(), graphics_test::hangLimitMs);
        QCOMPARE(harness.installed, std::vector<std::uint64_t>({101, 102}));
        QVERIFY(harness.discards.empty());
        QCOMPARE(harness.statusRefreshes, 2);
        QCOMPARE(harness.completionsRun, 1);
    }

    void derivedSupersedePendingKeepsRunningBuild()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.showSuperseded = true;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(2); });
        QVERIFY(harness.pipeline->supersedePending());
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));

        QVERIFY(harness.pipeline->supersedePending());
        const std::vector<DerivedHarness::DiscardRecord> replaced{
            {102, DerivedBuildDiscardOutcome::Superseded}};
        QVERIFY(harness.discards == replaced);
        QVERIFY(!harness.pipeline->hasPending());
        QVERIFY(harness.pipeline->isRunning());
        QVERIFY(!harness.pipeline->cancellationForTest()->load());
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(103)));

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(!harness.pipeline->inFlight(), graphics_test::hangLimitMs);
        QCOMPARE(harness.installed, std::vector<std::uint64_t>({101, 103}));
        QVERIFY(harness.discards == replaced);

        // The settlement may destroy the pipeline; the caller must learn it.
        gate->blockBudget.store(1);
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(104)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(105)));
        harness.onDiscard = [&]() { gate->release.release(); harness.pipeline.reset(); };
        auto* const pipeline = harness.pipeline.get();
        QVERIFY(!pipeline->supersedePending());
    }

    void derivedSupersedePendingReportsReentry_data()
    {
        QTest::addColumn<bool>("submitsAgain");
        QTest::newRow("cancel") << false;
        QTest::newRow("submit") << true;
    }

    // The settlement callback may cancel or submit. The owner must then not add its older request.
    void derivedSupersedePendingReportsReentry()
    {
        QFETCH(bool, submitsAgain);
        const auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget = 1;
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(1)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(2)));
        harness.onDiscard = [&] {
            if (submitsAgain) QVERIFY(harness.pipeline->submit(makeDerivedRequest(3)));
            else harness.pipeline->cancel();
        };
        const bool mayProceed = harness.pipeline->supersedePending();
        const bool pending = harness.pipeline->hasPending();
        gate->release.release(); // Before any check: a failure must not leave the worker blocked.
        QVERIFY(!mayProceed);
        QCOMPARE(pending, submitsAgain);
        QTRY_VERIFY(!harness.pipeline->inFlight());
        QCOMPARE(harness.settlements(1), 1);
        QCOMPARE(harness.settlements(2), 1);
        QCOMPARE(harness.settlements(3), submitsAgain ? 1 : 0);
    }

    void derivedCancelWithRunningAndPending()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));
        harness.parkCompletion();
        const auto stop = harness.pipeline->cancellationForTest();
        QVERIFY(stop != nullptr && !stop->load());

        harness.pipeline->cancel();
        QVERIFY(stop->load());
        const std::vector<DerivedHarness::DiscardRecord> cancelledPending{
            {102, DerivedBuildDiscardOutcome::Cancelled}};
        QVERIFY(harness.discards == cancelledPending);
        QVERIFY(!harness.pipeline->hasPending());

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(!harness.pipeline->inFlight(), graphics_test::hangLimitMs);
        QCOMPARE(harness.delivered.size(), std::size_t(1U));
        QCOMPARE(harness.delivered.front().result.conversionRevision, std::uint64_t(101));
        QVERIFY(harness.delivered.front().cancelled);
        const std::vector<DerivedHarness::DiscardRecord> expected{
            {102, DerivedBuildDiscardOutcome::Cancelled},
            {101, DerivedBuildDiscardOutcome::Cancelled}};
        QVERIFY(harness.discards == expected);
        QVERIFY(harness.installed.empty());
        QCOMPARE(harness.completionsRun, 1);
        QCOMPARE(harness.taskEnds, 1);
    }

    void derivedStaleResultDiscardedAndPendingStarts()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(harness.installed.size() == 1U, graphics_test::hangLimitMs);
        QCOMPARE(harness.installed.front(), std::uint64_t(102));
        const std::vector<DerivedHarness::DiscardRecord> expected{
            {101, DerivedBuildDiscardOutcome::StaleDiscarded}};
        QVERIFY(harness.discards == expected);
        QCOMPARE(harness.delivered.size(), std::size_t(2U));
        QCOMPARE(harness.statusRefreshes, 1);
    }

    void derivedNextPendingRefusedForOtherTabReleasesCompletions()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101, QStringLiteral("tab-a"))));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102, QStringLiteral("tab-b"))));
        harness.parkCompletion();

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(harness.completionsRun == 1, graphics_test::hangLimitMs);
        QCOMPARE(harness.delivered.size(), std::size_t(1U));
        QVERIFY(harness.installed.empty());
        const std::vector<DerivedHarness::DiscardRecord> expected{
            {101, DerivedBuildDiscardOutcome::StaleDiscarded},
            {102, DerivedBuildDiscardOutcome::Cancelled}};
        QVERIFY(harness.discards == expected);
        QCOMPARE(harness.taskEnds, 1);
        QCOMPARE(harness.statusRefreshes, 0);
        QVERIFY(!harness.pipeline->inFlight());
    }

    void derivedCompletionsWaitForIdleAndRunOnce()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(2);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));
        harness.parkCompletion();
        harness.parkCompletion();

        gate->release.release();
        // The second build now blocks the worker: nothing is idle yet.
        QTRY_VERIFY_WITH_TIMEOUT(gate->enteredCount.load() >= 2, graphics_test::hangLimitMs);
        QCOMPARE(harness.completionsRun, 0);
        QCOMPARE(harness.taskEnds, 0);
        QVERIFY(harness.pipeline->isRunning());

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(harness.completionsRun == 2, graphics_test::hangLimitMs);
        QCOMPARE(harness.installed.front(), std::uint64_t(102));
        QCoreApplication::processEvents();
        QCOMPARE(harness.completionsRun, 2);
        QCOMPARE(harness.taskEnds, 1);
        QVERIFY(!harness.pipeline->inFlight());
    }

    void derivedWorkerExceptionSettlesRevisionOnce()
    {
        auto gate = std::make_shared<DerivedGate>();
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate, true));
        harness.parkCompletion();
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));

        QTRY_VERIFY_WITH_TIMEOUT(harness.delivered.size() == 1U, graphics_test::hangLimitMs);
        QVERIFY(harness.delivered.front().result.workerFailed);
        QCOMPARE(harness.delivered.front().result.conversionRevision, std::uint64_t(101));
        QVERIFY(harness.delivered.front().result.rowPointStarts.empty());
        const std::vector<DerivedHarness::DiscardRecord> expected{
            {101, DerivedBuildDiscardOutcome::StaleDiscarded}};
        QVERIFY(harness.discards == expected);
        QVERIFY(harness.installed.empty());
        QCOMPARE(harness.completionsRun, 1);
        QCOMPARE(harness.taskEnds, 1);
        QCOMPARE(harness.statusRefreshes, 1);
        QVERIFY(!harness.pipeline->inFlight());
    }

    void derivedDestructionWithRunningBuildDeliversNothing()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        harness.parkCompletion();

        gate->release.release();
        harness.pipeline.reset();
        QVERIFY(harness.pipeline == nullptr);
        QCoreApplication::processEvents();
        QVERIFY(harness.delivered.empty());
        QVERIFY(harness.discards.empty());
        QCOMPARE(harness.completionsRun, 0);
    }

    void derivedDestructionFromInsideCallbackDeliversNothingMore()
    {
        auto gate = std::make_shared<DerivedGate>();
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        harness.destroyPipelineOnDeliver = true;
        harness.parkCompletion();
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));

        QTRY_VERIFY_WITH_TIMEOUT(harness.pipeline == nullptr, graphics_test::hangLimitMs);
        QCOMPARE(harness.delivered.size(), std::size_t(1U));
        QCoreApplication::processEvents();
        QCOMPARE(harness.delivered.size(), std::size_t(1U));
        QVERIFY(harness.discards.empty());
        QVERIFY(harness.installed.empty());
        QCOMPARE(harness.completionsRun, 0);
        QCOMPARE(harness.taskEnds, 0);
        QCOMPARE(harness.statusRefreshes, 0);
    }

    void derivedDestructionFromInsideCompletionStopsFinishedHandling()
    {
        auto gate = std::make_shared<DerivedGate>();
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        harness.pipeline->parkCompletion([&harness]() { harness.pipeline.reset(); });
        harness.parkCompletion();
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));

        QTRY_VERIFY_WITH_TIMEOUT(harness.pipeline == nullptr, graphics_test::hangLimitMs);
        QCOMPARE(harness.installed.size(), std::size_t(1U));
        QCOMPARE(harness.taskEnds, 1);
        QCOMPARE(harness.completionsRun, 0);
        QCOMPARE(harness.statusRefreshes, 0);
    }

    // A callback may submit or cancel again: every revision settles exactly once and one build runs.
    void derivedSubmitWhileDeliveringSupersedesPending()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));
        harness.parkCompletion();
        harness.onDeliver = [&harness]() { QVERIFY(harness.pipeline->submit(makeDerivedRequest(103))); };

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(harness.completionsRun == 1, graphics_test::hangLimitMs);
        QCOMPARE(harness.installed, std::vector<std::uint64_t>{103});
        const std::vector<DerivedHarness::DiscardRecord> expected{
            {102, DerivedBuildDiscardOutcome::Superseded},
            {101, DerivedBuildDiscardOutcome::StaleDiscarded}};
        QVERIFY(harness.discards == expected);
        QCOMPARE(gate->invocations.load(), 2);
        QCOMPARE(harness.taskEnds, 1);
        QVERIFY(!harness.pipeline->inFlight());
    }

    void derivedSubmitWhileEndingTaskKeepsCompletionsParked()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        int completionsAtInstall = -1;
        harness.pipeline->parkCompletion([&]() { completionsAtInstall = static_cast<int>(harness.installed.size()); });
        harness.onTaskEnd = [&harness]() { QVERIFY(harness.pipeline->submit(makeDerivedRequest(102))); };

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(completionsAtInstall >= 0, graphics_test::hangLimitMs);
        // The parked completion waits for the build that the signal handler started.
        QCOMPARE(completionsAtInstall, 2);
        QCOMPARE(harness.installed, (std::vector<std::uint64_t>{101, 102}));
        QVERIFY(harness.discards.empty());
        QCOMPARE(harness.taskBegins, 2);
        QCOMPARE(harness.taskEnds, 2);
        QVERIFY(!harness.pipeline->inFlight());
    }

    void derivedSubmitWhileReplacingPendingKeepsNewest()
    {
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));
        harness.onDiscard = [&harness]() { QVERIFY(harness.pipeline->submit(makeDerivedRequest(104))); };
        QVERIFY(!harness.pipeline->submit(makeDerivedRequest(103)));

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(!harness.pipeline->inFlight(), graphics_test::hangLimitMs);
        QCOMPARE(harness.installed, std::vector<std::uint64_t>{104});
        const std::vector<DerivedHarness::DiscardRecord> expected{
            {102, DerivedBuildDiscardOutcome::Superseded},
            {103, DerivedBuildDiscardOutcome::Superseded},
            {101, DerivedBuildDiscardOutcome::StaleDiscarded}};
        QVERIFY(harness.discards == expected);
        QCOMPARE(harness.taskEnds, 1);
    }

    void derivedCancelWhileBeginningTaskStartsNothing()
    {
        auto gate = std::make_shared<DerivedGate>();
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        harness.onTaskBegin = [&harness]() { harness.pipeline->cancel(); };
        QVERIFY(!harness.pipeline->submit(makeDerivedRequest(101)));

        QVERIFY(!harness.pipeline->inFlight());
        const std::vector<DerivedHarness::DiscardRecord> expected{{101, DerivedBuildDiscardOutcome::Cancelled}};
        QVERIFY(harness.discards == expected);
        // No build will finish, so the refused submit itself ends the indicator.
        QCOMPARE(harness.taskEnds, 1);
        QVERIFY(!harness.taskActive);
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));
        QTRY_VERIFY_WITH_TIMEOUT(!harness.pipeline->inFlight(), graphics_test::hangLimitMs);
        QCOMPARE(harness.installed, std::vector<std::uint64_t>{102});
        QCOMPARE(gate->invocations.load(), 1);
    }

    void derivedReentryWhilePreparingNextSettlesPendingOnce_data()
    {
        QTest::addColumn<bool>("submitAgain");
        QTest::newRow("cancel") << false;
        QTest::newRow("submit") << true;
    }

    void derivedReentryWhilePreparingNextSettlesPendingOnce()
    {
        QFETCH(const bool, submitAgain);
        auto gate = std::make_shared<DerivedGate>();
        gate->blockBudget.store(1);
        DerivedHarness harness;
        harness.makePipeline(gatedDerivedBuilder(gate));
        auto unblock = qScopeGuard([gate]() { gate->release.release(); gate->release.release(); });
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(101)));
        QVERIFY(gate->entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(harness.pipeline->submit(makeDerivedRequest(102)));
        harness.parkCompletion();
        harness.onPrepare = [&harness, submitAgain]() {
            if (submitAgain) QVERIFY(harness.pipeline->submit(makeDerivedRequest(103)));
            else harness.pipeline->cancel();
        };

        gate->release.release();
        QTRY_VERIFY_WITH_TIMEOUT(harness.completionsRun == 1, graphics_test::hangLimitMs);
        QCOMPARE(harness.settlements(101), 1);
        QCOMPARE(harness.settlements(102), 1);
        QCOMPARE(harness.settlements(103), submitAgain ? 1 : 0);
        QCOMPARE(gate->invocations.load(), submitAgain ? 2 : 1);
        QCOMPARE(harness.installed, submitAgain ? std::vector<std::uint64_t>{103} : std::vector<std::uint64_t>{});
        QCOMPARE(harness.taskEnds, 1);
        QVERIFY(!harness.pipeline->inFlight());
    }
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
        firstReturned.store(submitWorker(scheduler,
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
        secondAdmitted.store(submitWorker(scheduler,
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
    QCOMPARE(firstItem->request.frame.metadata().frameIndex, std::uint64_t(1U));
    QTRY_VERIFY_WITH_TIMEOUT(secondReturned.load(), graphics_test::hangLimitMs);
    second.join();
    QVERIFY(secondAdmitted.load());
    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));

    scheduler.rearm();
    const auto secondItem = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(secondItem.has_value());
    QCOMPARE(secondItem->request.frame.metadata().frameIndex, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().input, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::guiSnapshotDrainIsBounded()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b", "c"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, "b", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());

    const auto drained = submitGui(scheduler, sizedFrame(3U, "c", 8U * kMiB),
        PresentationScheduler::Mode::Configured);
    QVERIFY(drained.submission.admitted());
    QCOMPARE(drained.applyNow.size(), std::size_t(3U));
    QCOMPARE(drained.applyNow[0].request.frame.metadata().frameIndex, std::uint64_t(1U));
    QCOMPARE(drained.applyNow[1].request.frame.metadata().frameIndex, std::uint64_t(2U));
    QCOMPARE(drained.applyNow[2].request.frame.metadata().frameIndex, std::uint64_t(3U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));

    // A frame admitted after the snapshot waits for the next wake.
    QVERIFY(submitWorker(scheduler, sizedFrame(4U, "b", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
    const auto next = submitGui(scheduler, sizedFrame(5U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured);
    QVERIFY(next.submission.admitted());
    QCOMPARE(next.applyNow.size(), std::size_t(2U));
    QCOMPARE(next.applyNow[0].request.frame.metadata().frameIndex, std::uint64_t(4U));
    QCOMPARE(next.applyNow[1].request.frame.metadata().frameIndex, std::uint64_t(5U));
}

void PresentationSchedulerTests::guiNeverJumpsQueuedWorkerItems()
{
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
        QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured).submission.admitted());
        const auto gui = submitGui(scheduler, sizedFrame(2U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured);
        QVERIFY(gui.submission.admitted());
        QCOMPARE(gui.applyNow.size(), std::size_t(2U));
        QCOMPARE(gui.applyNow[0].request.frame.metadata().frameIndex, std::uint64_t(1U));
        QCOMPARE(gui.applyNow[1].request.frame.metadata().frameIndex, std::uint64_t(2U));
    }
    {
        SchedulerHarness harness;
        auto& scheduler = harness.scheduler;
        std::vector<PresentationScheduler::Item> cancelled;
        registerSources(scheduler, {"a", "b"}, cancelled);
        QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
        QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", 8U * kMiB),
            PresentationScheduler::Mode::Configured).submission.admitted());
        const auto gui = submitGui(scheduler, sizedFrame(2U, "b", 8U * kMiB),
            PresentationScheduler::Mode::Configured);
        QVERIFY(gui.submission.admitted());
        QCOMPARE(gui.applyNow.size(), std::size_t(2U));
        QCOMPARE(gui.applyNow[0].request.frame.metadata().frameIndex, std::uint64_t(1U));
        QCOMPARE(gui.applyNow[1].request.frame.metadata().frameIndex, std::uint64_t(2U));
    }
}

void PresentationSchedulerTests::configuredGuiSyncRejectsOnlyAboveCeiling()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 1, 64)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", 40U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());

    // Above the soft cap but under the ceiling: the drain empties the pending
    // set, so the synchronous frame is applied instead of rejected.
    const auto large = submitGui(scheduler, sizedFrame(3U, "b", 100U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(large.submission.status, GraphicsSubmitStatus::Accepted);
    QCOMPARE(large.applyNow.size(), std::size_t(2U));
    QCOMPARE(large.applyNow[0].request.frame.metadata().frameIndex, std::uint64_t(1U));
    QCOMPARE(large.applyNow[1].request.frame.metadata().frameIndex, std::uint64_t(3U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().rejectedCapacity, std::uint64_t(0U));
    for (const auto& item : large.applyNow)
    {
        scheduler.releaseInFlight(item);
    }

    // A synchronous frame supersedes its own source's pending slot.
    QVERIFY(submitWorker(scheduler, sizedFrame(4U, "a", 40U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto replaced = submitGui(scheduler, sizedFrame(5U, "a", 40U * kMiB),
        PresentationScheduler::Mode::Configured);
    // Applied before return, so the result is Accepted; the superseded slot
    // is still handed back and counted as coalesced.
    QCOMPARE(replaced.submission.status, GraphicsSubmitStatus::Accepted);
    QVERIFY(replaced.replaced.has_value());
    QCOMPARE(replaced.replaced->request.frame.metadata().frameIndex, std::uint64_t(4U));
    QCOMPARE(replaced.applyNow.size(), std::size_t(1U));
    QCOMPARE(replaced.applyNow[0].request.frame.metadata().frameIndex, std::uint64_t(5U));
    QCOMPARE(scheduler.stats().coalesced, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    scheduler.releaseInFlight(replaced.applyNow[0]);

    // Configured Ordered follows the same rule.
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 64)));
    QVERIFY(submitWorker(scheduler, sizedFrame(6U, {}, 40U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto orderedLarge = submitGui(scheduler, sizedFrame(8U, {}, 100U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(orderedLarge.submission.status, GraphicsSubmitStatus::Accepted);
    QCOMPARE(orderedLarge.applyNow.size(), std::size_t(2U));
    QCOMPARE(orderedLarge.applyNow[0].request.frame.metadata().frameIndex, std::uint64_t(6U));
    QCOMPARE(orderedLarge.applyNow[1].request.frame.metadata().frameIndex, std::uint64_t(8U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::parityGuiDrainFifo()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;

    std::atomic<bool> workerAdmitted{false};
    std::thread worker([&]()
    {
        workerAdmitted.store(submitWorker(scheduler,
            frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    });
    worker.join();
    QVERIFY(workerAdmitted.load());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    const auto drained = submitGui(scheduler,
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(drained.submission.admitted());
    QVERIFY(!drained.deferred);
    QCOMPARE(drained.applyNow.size(), std::size_t(2U));
    QCOMPARE(drained.applyNow[0].request.frame.metadata().frameIndex, std::uint64_t(1U));
    QCOMPARE(drained.applyNow[1].request.frame.metadata().frameIndex, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().input, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::fencedGuiOrderedRejectsBehindWaitingTicket()
{
    // A GUI Ordered frame must not take a FIFO credit ahead of a worker that is waiting for one.
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    std::thread waiter;
    // Release and join every producer even when a check below fails.
    auto join = qScopeGuard([&scheduler, &waiter]()
    {
        std::vector<PresentationScheduler::Item> cancelled;
        scheduler.shutdown(cancelled);
        if (waiter.joinable()) waiter.join();
    });
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, {}, 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 2U; }));
    waiter = std::thread([&scheduler]()
    {
        (void)submitWorker(scheduler, sizedFrame(3U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured);
    });
    // Fail on the precondition itself, not on a later rejection mismatch.
    QVERIFY2(waitUntil([&]() { return scheduler.waitingTicketCount() == 1U; }),
             "the third worker never waited for a FIFO credit");

    const auto gui = submitGui(scheduler, sizedFrame(4U, {}, 8U * kMiB),
                               PresentationScheduler::Mode::ExplicitOrdered);
    QCOMPARE(gui.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(std::string(gui.reason), std::string("earlier-worker-ticket"));
    QVERIFY(gui.applyNow.empty());
    QVERIFY(!gui.deferred);
    QVERIFY(!gui.submission.ticket.has_value());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(2U));
    QCOMPARE(scheduler.waitingTicketCount(), std::size_t(1U));
    QCOMPARE(scheduler.stats().rejectedCapacity, std::uint64_t(1U));
}

void PresentationSchedulerTests::shutdownWakesAllWaiters()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));
    constexpr int waiterCount = 3;

    std::atomic<int> returned{0};
    std::atomic<int> refused{0};
    std::vector<std::thread> producers;
    auto cleanup = qScopeGuard([&]()
    {
        std::vector<PresentationScheduler::Item> cancelled;
        scheduler.shutdown(cancelled);
        for (std::thread& producer : producers)
        {
            if (producer.joinable())
            {
                producer.join();
            }
        }
    });
    // The single slot holds one frame; every further worker waits for FIFO credit.
    QVERIFY(submitWorker(scheduler, frameFor(0U), PresentationScheduler::Mode::ExplicitOrdered)
                .submission.admitted());
    for (int index = 1; index <= waiterCount; ++index)
    {
        producers.emplace_back([&, index]()
        {
            const auto result = submitWorker(scheduler,
                frameFor(static_cast<std::uint64_t>(index)),
                PresentationScheduler::Mode::ExplicitOrdered);
            if (result.submission.status == GraphicsSubmitStatus::ShuttingDown)
            {
                refused.fetch_add(1);
            }
            returned.fetch_add(1);
        });
    }
    QVERIFY(waitUntil([&]() { return scheduler.waitingTicketCount() == std::size_t(waiterCount); }));
    QCOMPARE(returned.load(), 0);

    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.shutdown(cancelled);
    // Surface a missing wake as an assertion here instead of hanging in join().
    QVERIFY(waitUntil([&]() { return returned.load() == waiterCount; }));
    for (std::thread& producer : producers)
    {
        producer.join();
    }

    QCOMPARE(refused.load(), waiterCount);
    QCOMPARE(cancelled.size(), std::size_t(1U));
    QCOMPARE(scheduler.stats().cancelled, std::uint64_t(1U + waiterCount)); // slot + capacity waiters
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
    QVERIFY(scheduler.isShuttingDown());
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
        QVERIFY(scheduler.setConfig(configFor(policy, 1, 128)));
        QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 8U * kMiB),
            PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
        std::atomic<bool> admitted{false};
        std::thread waiter([&]()
        {
            admitted.store(submitWorker(scheduler, sizedFrame(2U, {}, 8U * kMiB),
                PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
        });
        const bool ticketWaiting = waitUntil(
            [&]() { return scheduler.waitingTicketCount() == 1U; });

        const auto gui = submitGui(scheduler, sizedFrame(3U, {}, 8U * kMiB),
            PresentationScheduler::Mode::Configured);
        waiter.join();
        QVERIFY(ticketWaiting);
        QCOMPARE(gui.submission.status, GraphicsSubmitStatus::Accepted);
        QCOMPARE(gui.applyNow.size(), std::size_t(2U));
        QCOMPARE(gui.applyNow[0].request.frame.metadata().frameIndex, std::uint64_t(1U));
        QCOMPARE(gui.applyNow[1].request.frame.metadata().frameIndex, std::uint64_t(3U));
        // The waiting worker takes the freed credit after the GUI frame.
        QVERIFY(admitted.load());
        const auto next = scheduler.take(PresentationScheduler::WakeClass::Fifo);
        QVERIFY(next.has_value());
        QCOMPARE(next->request.frame.metadata().frameIndex, std::uint64_t(2U));
        QVERIFY(next->admissionSequence > gui.submission.ticket->admissionSequence);
        QCOMPARE(scheduler.stats().rejectedCapacity, std::uint64_t(0U));
    }
}

void PresentationSchedulerTests::parityGuiRejectPausedFull()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));

    scheduler.pause();
    const auto first = submitGui(scheduler,
        frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(first.submission.admitted());
    QVERIFY(first.deferred);
    QCOMPARE(scheduler.stats().input, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    const auto second = submitGui(scheduler,
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(!second.submission.admitted());
    QCOMPARE(std::string(second.reason), std::string("gui-ordered-slot-full"));
    QCOMPARE(scheduler.stats().input, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    scheduler.resume();
    QCOMPARE(harness.wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(1U));
    const auto item = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(item.has_value());
    QCOMPARE(item->request.frame.metadata().frameIndex, std::uint64_t(1U));
}

void PresentationSchedulerTests::parityLatestCoalesceKeepsOrder()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);

    QVERIFY(submitWorker(scheduler,
        frameFor(1U, "a"), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    QVERIFY(submitWorker(scheduler,
        frameFor(2U, "b"), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    auto last = submitWorker(scheduler,
        frameFor(3U, "a"), PresentationScheduler::Mode::ExplicitLatest);
    QVERIFY(last.submission.admitted());
    QVERIFY(last.replaced.has_value());
    QCOMPARE(last.replaced->request.frame.metadata().frameIndex, std::uint64_t(1U));

    const auto stats = scheduler.stats();
    QCOMPARE(stats.input, std::uint64_t(3U));
    QCOMPARE(stats.coalesced, std::uint64_t(1U));
    QCOMPARE(stats.queueDepth, std::uint64_t(2U));

    const auto sourceA = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(sourceA.has_value());
    QCOMPARE(sourceA->request.frame.metadata().frameIndex, std::uint64_t(3U));
    scheduler.rearm();
    const auto sourceB = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(sourceB.has_value());
    QCOMPARE(sourceB->request.frame.metadata().frameIndex, std::uint64_t(2U));
    // The coalesced source kept its original pending position and age; the
    // replacement itself is a newer admission with a fresh sequence.
    QVERIFY(sourceA->admittedAt <= sourceB->admittedAt);
    QVERIFY(sourceA->admissionSequence > sourceB->admissionSequence);
    QCOMPARE(sourceA->admissionSequence, last.submission.ticket->admissionSequence);
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::parityAlternation()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    auto& wakes = harness.wakes;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a"}, cancelled);

    scheduler.pause();
    QVERIFY(submitGui(scheduler,
        frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    QVERIFY(submitGui(scheduler,
        frameFor(11U, "a"), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    scheduler.resume();
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(1U));
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Latest), std::size_t(0U));

    const auto orderedFirst = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(orderedFirst.has_value());
    QCOMPARE(orderedFirst->request.frame.metadata().frameIndex, std::uint64_t(1U));

    // Taking the FIFO item moves the preference to Latest. Queue another FIFO
    // frame while paused, then resume with both classes pending.
    scheduler.pause();
    QVERIFY(submitGui(scheduler,
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    scheduler.resume();
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Latest), std::size_t(1U));

    const auto latest = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(latest.has_value());
    QCOMPARE(latest->request.frame.metadata().frameIndex, std::uint64_t(11U));

    // Latest is now empty; the remaining FIFO frame must still receive a wake.
    scheduler.rearm();
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(2U));
    const auto orderedSecond = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(orderedSecond.has_value());
    QCOMPARE(orderedSecond->request.frame.metadata().frameIndex, std::uint64_t(2U));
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

    QVERIFY(submitWorker(scheduler,
        frameFor(1U), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    QVERIFY(submitWorker(scheduler,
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
    TestFrame guarded = frameFor(3U);
    guarded.onApplied = [probe]() {};
    probe.reset();
    scheduler.pause();
    QVERIFY(submitGui(scheduler,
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
    registerSources(scheduler, std::move(sources), cancelled);

    std::atomic<bool> allAdmitted{true};
    std::thread producer([&]()
    {
        for (int index = 0; index < 10000; ++index)
        {
            if (!submitWorker(scheduler,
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
        firstOrderedAdmitted.store(submitWorker(scheduler,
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
    QTRY_VERIFY_WITH_TIMEOUT(firstOrderedReturned.load(), graphics_test::hangLimitMs);
    firstOrdered.join();
    QVERIFY(firstOrderedAdmitted.load());
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(1U));

    std::atomic<bool> blockedReturned{false};
    std::atomic<bool> blockedAdmitted{true};
    std::thread blocked([&]()
    {
        blockedAdmitted.store(submitWorker(scheduler,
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
    QTRY_VERIFY_WITH_TIMEOUT(blockedReturned.load(), graphics_test::hangLimitMs);
    blocked.join();
    QVERIFY(!blockedAdmitted.load());
    QCOMPARE(shutdownItems.size(), std::size_t(10001U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().cancelled, std::uint64_t(10002U));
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
        TestFrame frame = frameFor(index);
        frame.onApplied = [probe]() {};
        return frame;
    };

    scheduler.pause();
    QVERIFY(submitGui(scheduler,
        probingFrame(1U), PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    QVERIFY(submitGui(scheduler,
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
    QVERIFY(submitGui(scheduler,
        probingFrame(3U), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    auto replacement = submitGui(scheduler,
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

    const auto valid = [](std::uint32_t frames, std::uint64_t bytes) {
        GraphicsPresentationConfig config;
        config.maxPendingFrames = frames;
        config.maxPendingBytes = bytes;
        return config.isValid();
    };
    QVERIFY(valid(1U, 64ull << 20));
    QVERIFY(valid(10U, 16ull << 30));
    QVERIFY(!valid(0U, 1ull << 30));
    QVERIFY(!valid(11U, 1ull << 30));
    QVERIFY(!valid(2U,  (64ull << 20) - 1U));
    QVERIFY(!valid(2U,  (16ull << 30) + 1U));
}

void PresentationSchedulerTests::capsCountAndBytes()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 32U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, {}, 24U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    auto stats = scheduler.stats();
    QCOMPARE(stats.queueDepth, std::uint64_t(2U));
    QCOMPARE(stats.pendingBytes, 56U * kMiB);

    const auto third = submitGui(scheduler, sizedFrame(3U, {}, 16U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered);
    QCOMPARE(third.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    const auto big = submitGui(scheduler, sizedFrame(4U, {}, 80U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered);
    QCOMPARE(big.submission.status, GraphicsSubmitStatus::Oversize);
    stats = scheduler.stats();
    QCOMPARE(stats.input, std::uint64_t(4U));
    QCOMPARE(stats.rejectedCapacity, std::uint64_t(1U));
    QCOMPARE(stats.oversize, std::uint64_t(1U));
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
        const auto submission = submitWorker(scheduler,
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
    registerSources(scheduler, {"a"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96)));
    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());

    TestFrame replacement = sizedFrame(2U, "a", shared);
    {
        GraphicsFrameAssembler builder;
        builder.revise(replacement.payload);
        addSizedImage(builder, "extra", makeSizedSpan(20U * kMiB));
        replacement.payload = std::move(builder).publish().value();
    }
    auto result = submitWorker(scheduler, std::move(replacement),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(result.submission.status, GraphicsSubmitStatus::ReplacedPending);
    QVERIFY(result.replaced.has_value());
    QCOMPARE(result.replaced->request.frame.metadata().frameIndex, std::uint64_t(1U));
    const auto stats = scheduler.stats();
    QCOMPARE(stats.coalesced, std::uint64_t(1U));
    QCOMPARE(stats.pendingBytes, 80U * kMiB);
}

void PresentationSchedulerTests::latestReplaceGrowthRejectedKeepsOld()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 1024)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", 121U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, "b", 121U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto before = scheduler.stats().pendingBytes;

    const auto rejected = submitWorker(scheduler, sizedFrame(3U, "a", 950U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(scheduler.stats().pendingBytes, before);
    QCOMPARE(scheduler.stats().coalesced, std::uint64_t(0U));

    const auto kept = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(kept.has_value());
    QCOMPARE(kept->request.frame.metadata().frameIndex, std::uint64_t(1U));
}

void PresentationSchedulerTests::latestReplaceTransientPeakRecorded()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 1024)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", 100U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, "a", 150U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().peakTransientPendingBytes, 250U * kMiB);
    QCOMPARE(scheduler.stats().pendingBytes, 150U * kMiB);
}

void PresentationSchedulerTests::newcomerNeverEvicts()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 200)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", 120U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto rejected = submitWorker(scheduler, sizedFrame(2U, "b", 120U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
    const auto kept = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(kept.has_value());
    QCOMPARE(kept->request.frame.metadata().frameIndex, std::uint64_t(1U));
}

void PresentationSchedulerTests::admissionMatchesFrameBands()
{
    // The settings panel previews with graphicsFrameAdmissionBand(); it must
    // predict the scheduler's real admission for each band and policy.
    const GraphicsPresentationConfig config =
        configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64);
    const struct
    {
        std::uint64_t mib;
        GraphicsFrameAdmissionBand band;
    } rows[] = {
        {32U, GraphicsFrameAdmissionBand::Normal},
        {64U, GraphicsFrameAdmissionBand::Normal},
        {100U, GraphicsFrameAdmissionBand::Exclusive},
        {128U, GraphicsFrameAdmissionBand::Exclusive},
        {129U, GraphicsFrameAdmissionBand::Exclusive},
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
            registerSources(empty.scheduler, {"a", "other"}, emptyCancelled);
            QVERIFY(empty.scheduler.setConfig(rowConfig));
            const auto alone = submitWorker(empty.scheduler, sizedFrame(1U, "a", bytes),
                PresentationScheduler::Mode::Configured);
            QVERIFY2(alone.submission.admitted(),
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
                const auto same = submitWorker(empty.scheduler, sizedFrame(3U, "a", bytes),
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
            registerSources(busy.scheduler, {"a", "other"}, busyCancelled);
            QVERIFY(busy.scheduler.setConfig(rowConfig));
            QVERIFY(submitWorker(busy.scheduler, sizedFrame(1U, "other", 8U * kMiB),
                PresentationScheduler::Mode::Configured).submission.admitted());
            const auto shared = submitWorker(busy.scheduler, sizedFrame(2U, "a", bytes),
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
    constexpr std::uint64_t largeBytes = (5ull << 30) + 1U;
    GraphicsPresentationConfig config;
    QVERIFY(config.isValid());
    QCOMPARE(graphicsFrameAdmissionBand(config, largeBytes), GraphicsFrameAdmissionBand::Exclusive);
    QCOMPARE(graphicsEffectiveDepth(config, largeBytes), 1U);
    QCOMPARE(graphicsWorstCaseRetainedBytes(config, largeBytes), 3U * largeBytes);
    {
        SchedulerHarness defaultSource;
        // An empty source ID remains valid without source registration.
        QVERIFY(submitWorker(defaultSource.scheduler, sizedFrame(1U, {}, largeBytes),
            PresentationScheduler::Mode::Configured).submission.admitted());
    }

    for (const auto policy : {GraphicsDisplayQueuePolicy::LatestOnly, GraphicsDisplayQueuePolicy::Ordered})
    {
        for (const bool gui : {false, true})
        {
            SchedulerHarness harness;
            auto& scheduler = harness.scheduler;
            std::vector<PresentationScheduler::Item> cancelled;
            registerSources(scheduler, {"a", "b"}, cancelled);
            config.policy = policy;
            QVERIFY(scheduler.setConfig(config));
            // Pausing makes GUI admission use the pending queue too.
            scheduler.pause();
            const auto submit = [&](const char* source) {
                auto frame = sizedFrame(1U, source, largeBytes);
                return gui ? submitGui(scheduler, std::move(frame), PresentationScheduler::Mode::Configured).submission
                           : submitWorker(scheduler, std::move(frame), PresentationScheduler::Mode::Configured).submission;
            };
            // Paused GUI Ordered retains its existing soft-cap rejection;
            // removing the hard ceiling must not change that fence policy.
            if (gui && policy == GraphicsDisplayQueuePolicy::Ordered)
            {
                QCOMPARE(submit("a").status, GraphicsSubmitStatus::RejectedCapacity);
                scheduler.resume();
                auto direct = submitGui(scheduler, sizedFrame(1U, "a", largeBytes),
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
        }
    }
}

void PresentationSchedulerTests::oversizeExclusiveWhenEmpty()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64)));
    const auto accepted = submitWorker(scheduler, sizedFrame(1U, {}, 80U * kMiB),
        PresentationScheduler::Mode::Configured);
    QVERIFY(accepted.submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 80U * kMiB);
    // Above the pending cap but within the ceiling: admitted alone, depth 1.
    QCOMPARE(scheduler.configState().effectiveDepthForLastFrame, std::uint32_t(1U));

}

void PresentationSchedulerTests::oversizeRejectedWhenNotEmpty()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 32U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    const auto rejected = submitWorker(scheduler, sizedFrame(2U, {}, 80U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::Oversize);
    QCOMPARE(scheduler.stats().oversize, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));
}

void PresentationSchedulerTests::paintCountersStayStableAndReset()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a"}, cancelled);
    auto* first = harness.counters->sourcePaintCounter("a");
    first->fetch_add(1, std::memory_order_relaxed);
    std::set<std::string> sources;
    for (int i = 0; i < 100; ++i) sources.insert("s" + std::to_string(i));
    registerSources(scheduler, std::move(sources), cancelled);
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
    registerSources(scheduler, ids, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 1, 64)));
    GraphicsFrameAssembler builder;
    const auto shared = builder.adopt(std::vector<std::uint8_t>(64U)).value();
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto frame = sizedFrame(i, "source-" + std::to_string(i), shared);
        QVERIFY(submitWorker(scheduler, std::move(frame), PresentationScheduler::Mode::Configured).submission.admitted());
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
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64)));
    GraphicsFrameAssembler builder;
    const auto allocation = builder.adopt(std::vector<std::uint8_t>(1024U * 1024U)).value();
    const auto first = GraphicsFrameAssembler::slice<std::uint8_t>(allocation, 0U, 16U).value();
    const auto second = GraphicsFrameAssembler::slice<std::uint8_t>(allocation, 16U, 16U).value();
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", first), PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);
    QCOMPARE(scheduler.stats().retainedBytes, 1U * kMiB);
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, "a", second), PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1));
    GraphicsFrameAssembler largeBuilder;
    const auto large = largeBuilder.adopt(std::vector<std::uint8_t>(65U * kMiB)).value();
    const auto admission = submitWorker(scheduler, sizedFrame(3U, "b", large), PresentationScheduler::Mode::ExplicitLatest);
    QVERIFY(!admission.submission.admitted());
}

void PresentationSchedulerTests::sharedStorageCountedOnce()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96)));
    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, "b", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 60U * kMiB);
    QCOMPARE(scheduler.stats().peakPendingBytes, 60U * kMiB);
}

void PresentationSchedulerTests::capabilityBackingAccountingRetainsDistinctWrappers()
{
    using graphics::storage::BrokerBackingIdentity;
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b", "c"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 3, 64)));

    auto owner = std::make_shared<const std::vector<std::uint8_t>>(60U * kMiB, 0x42);
    const BrokerBackingIdentity identity{123, 1, 7, 9, 60U * kMiB, 0, 60U * kMiB, 1};
    auto first = fixtureBackingSpan(owner, identity, 0);
    auto second = fixtureBackingSpan(owner, identity, 16);
    auto third = fixtureBackingSpan(owner, identity, 32);
    QVERIFY(first.allocation().get() != second.allocation().get());
    QVERIFY(second.allocation().get() != third.allocation().get());
    const auto firstLife = first.allocation()->life();
    const auto secondLife = second.allocation()->life();
    const auto thirdLife = third.allocation()->life();

    QVERIFY(submitWorker(scheduler, sizedFrame(1, "a", first),
        PresentationScheduler::Mode::Configured).submission.admitted());
    first = {};
    auto applied = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(applied.has_value());
    scheduler.markApplied(*applied);
    applied.reset();
    QCOMPARE(scheduler.stats().retainedBytes, 60U * kMiB);
    QVERIFY(firstLife.alive());

    GraphicsFrameAssembler unrelatedBuilder;
    const auto unrelated = unrelatedBuilder.adopt(std::vector<std::uint8_t>(20U * kMiB)).value();
    QVERIFY(submitWorker(scheduler, sizedFrame(2, "b", unrelated),
        PresentationScheduler::Mode::Configured).submission.admitted());

    auto same = sizedFrame(3, "c", second);
    {
        GraphicsFrameAssembler builder;
        builder.revise(same.payload);
        addSizedImage(builder, "another", third);
        same.payload = std::move(builder).publish().value();
    }
    second = {};
    third = {};
    QVERIFY(submitWorker(scheduler, std::move(same),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 20U * kMiB);
    QCOMPARE(scheduler.stats().retainedBytes, 60U * kMiB);
    QCOMPARE(scheduler.stats().physicalBytes, 80U * kMiB);
    QVERIFY(secondLife.alive() && thirdLife.alive());

    // The current root releases, but both pending wrapper owners survive.
    scheduler.releaseCurrent();
    QVERIFY(!firstLife.alive());
    QVERIFY(secondLife.alive() && thirdLife.alive());
    QCOMPARE(scheduler.stats().pendingBytes, 80U * kMiB);
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0));
    auto unrelatedItem = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(unrelatedItem.has_value());
    scheduler.releaseInFlight(*unrelatedItem);
    unrelatedItem.reset();
    auto sameItem = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(sameItem.has_value());
    scheduler.markApplied(*sameItem);
    sameItem.reset();
    QCOMPARE(scheduler.stats().retainedBytes, 60U * kMiB);
    QVERIFY(secondLife.alive() && thirdLife.alive());
    scheduler.releaseCurrent();
    QVERIFY(!secondLife.alive() && !thirdLife.alive());
    QCOMPARE(scheduler.stats().physicalBytes, std::uint64_t(0));

    // A full document collects the backing once for the transaction, then
    // each committed source owns its own wrapper. Repeated analysis retains
    // the exact storage and does not duplicate the physical count.
    auto rootA = fixtureBackingSpan(owner, identity, 0);
    auto rootB = fixtureBackingSpan(owner, identity, 16);
    const auto rootLifeA = rootA.allocation()->life();
    const auto rootLifeB = rootB.allocation()->life();
    PresentationScheduler::Request document;
    document.source = scheduler.bindingForSlot(0);
    document.document.push_back({*scheduler.bindingForId("a"), sizedFrame(6, "a", rootA).payload});
    document.document.push_back({*scheduler.bindingForId("b"), sizedFrame(6, "b", rootB).payload});
    rootA = {};
    rootB = {};
    QVERIFY(scheduler.submitWorker(std::move(document), PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 60U * kMiB);
    auto documentItem = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(documentItem.has_value());
    auto& analysisRoot = documentItem->request.document.front().frame;
    scheduler.retainAnalysis(analysisRoot, documentItem->admissionSequence);
    scheduler.retainAnalysis(analysisRoot, documentItem->admissionSequence);
    QCOMPARE(scheduler.stats().physicalBytes, 60U * kMiB);
    scheduler.markApplied(*documentItem);
    QCOMPARE(scheduler.stats().retainedBytes, 60U * kMiB);
    scheduler.releaseAnalysis(analysisRoot);
    scheduler.releaseAnalysis(analysisRoot);
    documentItem.reset();
    QVERIFY(rootLifeA.alive() && rootLifeB.alive());
    scheduler.releaseCurrent();
    QVERIFY(!rootLifeA.alive() && !rootLifeB.alive());
    QCOMPARE(scheduler.stats().physicalBytes, std::uint64_t(0));

    // Same raw address and shared owner without a trusted capability do
    // not prove that two externally borrowed wrappers share accounting.
    const auto ordinary = std::make_shared<const std::vector<std::uint8_t>>(64, 0);
    const auto ordinaryOwner = std::shared_ptr<const std::uint8_t>(ordinary, ordinary->data());
    auto ordinaryA = sizedFrame(7, "a", makeSizedSpan(64, ordinaryOwner));
    auto ordinaryB = sizedFrame(7, "b", makeSizedSpan(64, ordinaryOwner));
    scheduler.retainAnalysis(ordinaryA.payload);
    scheduler.retainAnalysis(ordinaryB.payload);
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(128));
    scheduler.releaseAnalysis(ordinaryA.payload);
    scheduler.releaseAnalysis(ordinaryB.payload);
    QCOMPARE(scheduler.stats().physicalBytes, std::uint64_t(0));

    // Different domains, brokers, backings, generations and layout
    // witnesses must never coalesce. These are capability-boundary controls,
    // not a simulation of concurrently live generations of a real slot.
    auto smallOwner = std::make_shared<const std::vector<std::uint8_t>>(64, 0);
    const BrokerBackingIdentity base{123, 1, 1, 1, 64, 0, 64, 1};
    auto original = fixtureBackingSpan(smallOwner, base, 0);
    for (auto distinctKey : {BrokerBackingIdentity{124, 1, 1, 1, 64, 0, 64, 1},
                            BrokerBackingIdentity{123, 2, 1, 1, 64, 0, 64, 1},
                            BrokerBackingIdentity{123, 1, 2, 1, 64, 0, 64, 1},
                            BrokerBackingIdentity{123, 1, 1, 2, 64, 0, 64, 1},
                            BrokerBackingIdentity{123, 1, 1, 1, 128, 64, 64, 1}}) {
        auto independent = std::make_shared<const std::vector<std::uint8_t>>(64, 0x44);
        auto distinct = fixtureBackingSpan(independent, distinctKey, 0);
        auto originalFrame = sizedFrame(4, "a", original);
        auto distinctFrame = sizedFrame(5, "b", distinct);
        scheduler.retainAnalysis(originalFrame.payload);
        scheduler.retainAnalysis(distinctFrame.payload);
        QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(128));
        scheduler.releaseAnalysis(originalFrame.payload);
        scheduler.releaseAnalysis(distinctFrame.payload);
        QCOMPARE(scheduler.stats().physicalBytes, std::uint64_t(0));
    }
}

void PresentationSchedulerTests::nativeBrokerBackingAccountingRetainsDistinctPins()
{
    constexpr auto bytes = 60U * kMiB;
    constexpr GraphicsPeerId peer = 101;
    constexpr GraphicsConnectionEpoch epoch = 9601;
    GraphicsEngine engine({128U * kMiB});
    auto producer = engine.registerProducer({"presentation-broker", 0U, 128U * kMiB}).value();
    GraphicsSharedBroker broker(engine);
    QVERIFY(broker.registerPeer(peer, epoch, producer, {}).hasValue());
    auto returned = std::make_shared<std::vector<GraphicsBufferSetReturnedSlot>>();
    returned->reserve(2);
    auto reg = broker.setFixedSlotReturnedCallback({
        returned, [](void* context, GraphicsBufferSetReturnedSlot slot) noexcept {
            static_cast<std::vector<GraphicsBufferSetReturnedSlot>*>(context)->push_back(slot);
        }});
    QVERIFY(reg.hasValue());
    GraphicsResourceEvidence evidence;
    const auto created = broker.createBufferSet(peer, epoch, {bytes, 4096U, 1U}, &evidence);
    QVERIFY2(created.hasValue(), qPrintable(QStringLiteral("fixed setup lease=%1 cause=%2")
        .arg(static_cast<unsigned>(created.error())).arg(static_cast<unsigned>(evidence.cause))));
    const auto& set = created.value();
    const auto grant = set.grants.front().grant;
    {
        const auto writable = broker.writableView(grant.leaseId, grant.generation, peer, epoch);
        QVERIFY(writable.hasValue());
        std::fill_n(writable.value().data, 64, std::byte{0x42});
    }
    QVERIFY(broker.publish(grant.leaseId, grant.generation, peer, epoch).hasValue());
    auto a = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
    auto b = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
    auto c = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
    QVERIFY(a.get() != b.get() && b.get() != c.get() && a.get() != c.get());
    const auto aliveA = a->life();
    const auto aliveB = b->life();
    const auto aliveC = c->life();
    QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, peer, epoch).hasValue());

    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b", "c"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 3, 64)));

    auto first = GraphicsSharedAllocation::importReadOnlyBytes(a, 0, 16).value();
    QVERIFY(submitWorker(scheduler, sizedFrame(1, "a", first),
        PresentationScheduler::Mode::Configured).submission.admitted());
    a = {};
    first = {};
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);
    current.reset();
    QCOMPARE(scheduler.stats().retainedBytes, bytes);

    GraphicsFrameAssembler unrelatedBuilder;
    auto unrelated = unrelatedBuilder.adopt(std::vector<std::uint8_t>(20U * kMiB)).value();
    QVERIFY(submitWorker(scheduler, sizedFrame(2, "b", unrelated),
        PresentationScheduler::Mode::Configured).submission.admitted());
    unrelated = {};

    auto second = GraphicsSharedAllocation::importReadOnlyBytes(b, 16, 16).value();
    auto third = GraphicsSharedAllocation::importReadOnlyBytes(c, 32, 16).value();
    auto same = sizedFrame(3, "c", second);
    {
        GraphicsFrameAssembler builder;
        builder.revise(same.payload);
        addSizedImage(builder, "another", third);
        same.payload = std::move(builder).publish().value();
    }
    b = {};
    c = {};
    second = {};
    third = {};
    QVERIFY(submitWorker(scheduler, std::move(same),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().retainedBytes, bytes);
    QCOMPARE(scheduler.stats().pendingBytes, 20U * kMiB);
    QCOMPARE(scheduler.stats().physicalBytes, 80U * kMiB);
    QCOMPARE(returned->size(), std::size_t(0));

    scheduler.releaseCurrent();
    QVERIFY(!aliveA.alive());
    QVERIFY(aliveB.alive() && aliveC.alive());
    QCOMPARE(returned->size(), std::size_t(0));
    QCOMPARE(scheduler.stats().pendingBytes, 80U * kMiB);
    auto other = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(other.has_value());
    scheduler.releaseInFlight(*other);
    other.reset();
    auto next = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(next.has_value());
    scheduler.markApplied(*next);
    next.reset();
    QCOMPARE(scheduler.stats().retainedBytes, bytes);
    QVERIFY(aliveB.alive() && aliveC.alive());
    QCOMPARE(returned->size(), std::size_t(0));
    scheduler.releaseCurrent();
    QVERIFY(!aliveB.alive() && !aliveC.alive());
    QCOMPARE(scheduler.stats().physicalBytes, std::uint64_t(0));
    QCOMPARE(returned->size(), std::size_t(1));
    QCOMPARE(returned->front().allocationId, grant.allocationId);

    const auto regrant = broker.regrantBufferSetSlot(set.setId, 0, peer, epoch);
    QVERIFY(regrant.hasValue());
    QCOMPARE(regrant.value().allocationId, grant.allocationId);
    QCOMPARE(regrant.value().generation, grant.generation + 1U);
    QVERIFY(broker.releaseLease(regrant.value().leaseId, regrant.value().generation, peer, epoch).hasValue());
    QVERIFY(broker.releaseBufferSet(set.setId, peer, epoch).hasValue());
    reg.value().unregister();
}

void PresentationSchedulerTests::nativeBrokerBackingNamespacesStayDistinct()
{
    constexpr GraphicsPeerId peer = 101;
    constexpr GraphicsConnectionEpoch epoch = 9601;
    GraphicsEngine engine({64U * 1024U});
    GraphicsEngine foreignEngine({64U * 1024U});
    auto producer = engine.registerProducer({"local", 0U, 64U * 1024U}).value();
    auto foreignProducer = foreignEngine.registerProducer({"foreign", 0U, 64U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    GraphicsSharedBroker sameArenaBroker(engine);
    GraphicsSharedBroker foreignBroker(foreignEngine);
    QVERIFY(broker.registerPeer(peer, epoch, producer, {}).hasValue());
    QVERIFY(sameArenaBroker.registerPeer(peer, epoch, producer, {}).hasValue());
    QVERIFY(foreignBroker.registerPeer(peer, epoch, foreignProducer, {}).hasValue());

    auto firstGrant = broker.grantWriterExact(peer, epoch, 512, 64);
    auto secondGrant = broker.grantWriterExact(peer, epoch, 512, 64);
    auto sameArenaGrant = sameArenaBroker.grantWriterExact(peer, epoch, 512, 64);
    auto foreignGrant = foreignBroker.grantWriterExact(peer, epoch, 512, 64);
    QVERIFY(firstGrant && secondGrant && sameArenaGrant && foreignGrant);
    // Independent brokers start their allocation ID counters independently.
    QCOMPARE(firstGrant.value().allocationId, foreignGrant.value().allocationId);
    QCOMPARE(firstGrant.value().generation, foreignGrant.value().generation);

    auto makeFrame = [&](GraphicsSharedBroker& owner, const GraphicsWriterGrant& grant)
        -> std::optional<TestFrame> {
        {
            auto writable = owner.writableView(grant.leaseId, grant.generation, peer, epoch);
            if (!writable) return std::nullopt;
            std::fill_n(writable.value().data, 16, std::byte{0x31});
        }
        if (!owner.publish(grant.leaseId, grant.generation, peer, epoch)) return std::nullopt;
        auto view = owner.createLocalReaderView(grant.allocationId, grant.generation);
        if (!view) return std::nullopt;
        if (!owner.releaseLease(grant.leaseId, grant.generation, peer, epoch)) return std::nullopt;
        auto span = GraphicsSharedAllocation::importReadOnlyBytes(view.value(), 0, 16);
        if (!span) return std::nullopt;
        return sizedFrame(1, {}, span.value());
    };
    auto first = makeFrame(broker, firstGrant.value());
    auto second = makeFrame(broker, secondGrant.value());
    auto sameArena = makeFrame(sameArenaBroker, sameArenaGrant.value());
    auto foreign = makeFrame(foreignBroker, foreignGrant.value());
    QVERIFY(first && second && sameArena && foreign);

    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    for (auto* frame : {&*first, &*second, &*sameArena, &*foreign})
        scheduler.retainAnalysis(frame->payload);
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(4 * 512));
    for (auto* frame : {&*first, &*second, &*sameArena, &*foreign})
        scheduler.releaseAnalysis(frame->payload);
    QCOMPARE(scheduler.stats().physicalBytes, std::uint64_t(0));
}

void PresentationSchedulerTests::sharedStoragePendingAndCurrentNotDoubleSubtracted()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96)));
    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().retainedBytes, 60U * kMiB);

    TestFrame next = sizedFrame(2U, "b", shared);
    {
        GraphicsFrameAssembler builder;
        builder.revise(next.payload);
        addSizedImage(builder, "extra", makeSizedSpan(20U * kMiB));
        next.payload = std::move(builder).publish().value();
    }
    QVERIFY(submitWorker(scheduler, std::move(next),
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
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 16U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());

    std::atomic<bool> aReturned{false};
    std::atomic<bool> aAccepted{false};
    std::thread a([&]()
    {
        aAccepted.store(submitWorker(scheduler, sizedFrame(2U, {}, 16U * kMiB),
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
        TestFrame frame = sizedFrame(3U, {}, 16U * kMiB);
        frame.routeToken = GraphicsPresentationRouteToken{route, generation};
        cStatus.store(submitWorker(scheduler, std::move(frame),
            PresentationScheduler::Mode::Configured).submission.status);
        cReturned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 3U; }));

    std::atomic<bool> bReturned{false};
    std::atomic<bool> bAccepted{false};
    std::thread b([&]()
    {
        bAccepted.store(submitWorker(scheduler, sizedFrame(4U, {}, 16U * kMiB),
            PresentationScheduler::Mode::Configured).submission.admitted());
        bReturned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 4U; }));

    (void)route->advanceGeneration();
    QVERIFY(waitUntil([&]() { return cReturned.load(); }));
    c.join();
    QCOMPARE(cStatus.load(), GraphicsSubmitStatus::StaleRoute);

    const auto first = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(first.has_value());
    QCOMPARE(first->request.frame.metadata().frameIndex, std::uint64_t(1U));
    QVERIFY(waitUntil([&]() { return aReturned.load(); }));
    a.join();
    QVERIFY(aAccepted.load());

    const auto second = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(second.has_value());
    QCOMPARE(second->request.frame.metadata().frameIndex, std::uint64_t(2U));
    QVERIFY(waitUntil([&]() { return bReturned.load(); }));
    b.join();
    QVERIFY(bAccepted.load());
    const auto third = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(third.has_value());
    QCOMPARE(third->request.frame.metadata().frameIndex, std::uint64_t(4U));
    QCOMPARE(scheduler.stats().staleDiscarded, std::uint64_t(1U));
}

void PresentationSchedulerTests::configEpochAdmissionImmediate()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    const auto first = submitWorker(scheduler, sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured);
    QVERIFY(first.submission.admitted());
    QCOMPARE(first.submission.configEpoch, scheduler.configState().configEpoch);
    QVERIFY(!scheduler.configState().pending);

    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    const auto state = scheduler.configState();
    QVERIFY(state.pending);
    QCOMPARE(state.pendingReason, std::string("latest-drain"));
    const auto second = submitWorker(scheduler, sizedFrame(2U, "a", 8U * kMiB),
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
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, {}, 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    QCOMPARE(scheduler.configState().pendingReason, std::string("ordered-drain"));
    QVERIFY(submitWorker(scheduler, sizedFrame(3U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(4U, "b", 8U * kMiB),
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
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, "b", 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    QCOMPARE(scheduler.configState().pendingReason, std::string("latest-drain"));
    QVERIFY(submitWorker(scheduler, sizedFrame(3U, {}, 8U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(4U, {}, 8U * kMiB),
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
    registerSources(scheduler, {"a"}, cancelled);
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered).submission.admitted());
    QVERIFY(submitGui(scheduler, sizedFrame(2U, "a", 8U * kMiB),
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
    registerSources(scheduler, {"a"}, cancelled);
    // Latest slot first, then an Ordered frame, then a Latest replacement in
    // the same epoch. The replacement is newer than the Ordered frame, so it
    // must not be applied before it.
    QVERIFY(submitGui(scheduler, sizedFrame(1U, "a", 8U * kMiB),
        PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    const auto ordered = submitWorker(scheduler, sizedFrame(2U, "a", 8U * kMiB),
        PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(ordered.submission.admitted());
    const auto replaced = submitGui(scheduler, sizedFrame(3U, "a", 8U * kMiB),
        PresentationScheduler::Mode::ExplicitLatest);
    QCOMPARE(replaced.submission.status, GraphicsSubmitStatus::ReplacedPending);
    QVERIFY(replaced.submission.ticket->admissionSequence > ordered.submission.ticket->admissionSequence);

    QVERIFY(!scheduler.take(PresentationScheduler::WakeClass::Latest).has_value());
    const auto fifo = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
    QVERIFY(fifo.has_value());
    QCOMPARE(fifo->request.frame.metadata().frameIndex, std::uint64_t(2U));
    const auto latest = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(latest.has_value());
    QCOMPARE(latest->request.frame.metadata().frameIndex, std::uint64_t(3U));
    QVERIFY(latest->admissionSequence > fifo->admissionSequence);
}

void PresentationSchedulerTests::capShrinkNoEviction()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 60U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, {}, 60U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64)));
    const auto state = scheduler.configState();
    QVERIFY(state.pending);
    QCOMPARE(state.effective.maxPendingBytes, 128U * kMiB);
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().pendingBytes, 120U * kMiB);
    const auto rejected = submitGui(scheduler, sizedFrame(3U, {}, 8U * kMiB),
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
    const auto queued = submitWorker(scheduler, frameFor(1U), PresentationScheduler::Mode::Configured);
    QVERIFY(queued.submission.admitted());
    PresentationScheduler::WorkerResult waiting;
    std::thread worker([&] { waiting = submitWorker(scheduler, frameFor(2U), PresentationScheduler::Mode::Configured); });
    const bool blocked = waitUntil([&] { return scheduler.waitingTicketCount() == 1U; });
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.cancelAll("clear", cancelled);
    if (!blocked) scheduler.shutdown(cancelled);
    worker.join();
    QVERIFY(blocked);
    QCOMPARE(cancelled.size(), std::size_t(1));
    QCOMPARE(cancelled.front().admissionSequence, queued.submission.ticket->admissionSequence);
    QVERIFY(waiting.submission.admitted());
    QVERIFY(waiting.submission.ticket->admissionSequence > queued.submission.ticket->admissionSequence);
}

void PresentationSchedulerTests::reregisterCancelsWaitingAfterStatsReset()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a"}, cancelled);
    QVERIFY(useCapacityOne(scheduler));
    QVERIFY(submitWorker(scheduler, frameFor(1U, "a"), PresentationScheduler::Mode::Configured).submission.admitted());
    PresentationScheduler::WorkerResult waiting;
    std::thread worker([&] { waiting = submitWorker(scheduler, frameFor(2U, "a"), PresentationScheduler::Mode::Configured); });
    const bool blocked = waitUntil([&] { return scheduler.waitingTicketCount() == 1U; });
    scheduler.resetStats();
    registerSources(scheduler, {"a", "b"}, cancelled);
    if (!blocked) scheduler.shutdown(cancelled);
    worker.join();
    QVERIFY(blocked);
    QCOMPARE(waiting.submission.status, GraphicsSubmitStatus::StaleBinding);
    QCOMPARE(cancelled.size(), std::size_t(1));
}

void PresentationSchedulerTests::blockedWorkerRechecksIncarnationAfterStatsReset()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a"}, cancelled);
    QVERIFY(useCapacityOne(scheduler));
    const auto oldBinding = scheduler.bindingForId("a");
    QVERIFY(oldBinding.has_value());
    QVERIFY(submitWorker(scheduler, frameFor(1U, "a"), PresentationScheduler::Mode::Configured).submission.admitted());
    PresentationScheduler::WorkerResult waiting;
    std::thread worker([&] { waiting = submitWorker(scheduler, frameFor(2U, "a"), PresentationScheduler::Mode::Configured); });
    const bool blocked = waitUntil([&] { return scheduler.waitingTicketCount() == 1U; });
    // Reset the source statistics while the same-source waiter sleeps, then register the identical
    // ID again: the waiter must wake, see the new incarnation and refuse exactly once.
    scheduler.resetStats();
    registerSources(scheduler, {"a"}, cancelled);
    if (!blocked) scheduler.shutdown(cancelled);
    worker.join();
    QVERIFY(blocked);
    QCOMPARE(waiting.submission.status, GraphicsSubmitStatus::StaleBinding);
    QVERIFY(!waiting.submission.ticket.has_value());
    // Only the frame queued before the re-registration is cancelled; the waiter was never admitted.
    QCOMPARE(cancelled.size(), std::size_t(1));
    QCOMPARE(scheduler.waitingTicketCount(), std::size_t(0));

    const auto freshBinding = scheduler.bindingForId("a");
    QVERIFY(freshBinding.has_value());
    QCOMPARE(freshBinding->slot, oldBinding->slot);
    QVERIFY(freshBinding->incarnation != oldBinding->incarnation);
    // The old binding is refused; the new one is admitted into the emptied queue.
    PresentationScheduler::Request stale;
    stale.frame = frameFor(3U).payload;
    stale.source = *oldBinding;
    QCOMPARE(scheduler.submitWorker(std::move(stale), PresentationScheduler::Mode::Configured).submission.status,
             GraphicsSubmitStatus::StaleBinding);
    QVERIFY(submitWorker(scheduler, frameFor(4U, "a"), PresentationScheduler::Mode::Configured).submission.admitted());
}

void PresentationSchedulerTests::exclusiveOversizeRejectsZeroCreditOccupant()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64)));
    GraphicsFrameAssembler builder;
    const auto allocation = builder.adopt(std::vector<std::uint8_t>(1024U * 1024U)).value();
    const auto first = GraphicsFrameAssembler::slice<std::uint8_t>(allocation, 0U, 16U).value();
    const auto second = GraphicsFrameAssembler::slice<std::uint8_t>(allocation, 16U, 16U).value();
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", first), PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);
    // The pending entry shares the retained backing: zero incremental bytes, but it occupies a slot.
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, "a", second), PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1));

    GraphicsFrameAssembler largeBuilder;
    const auto large = largeBuilder.adopt(std::vector<std::uint8_t>(65U * kMiB)).value();
    // A frame above the soft cap needs exclusive pending occupancy: the zero-credit occupant refuses it
    // as Oversize, admits nothing and leaves the occupant untouched.
    const auto refused = submitWorker(scheduler, sizedFrame(3U, "b", large), PresentationScheduler::Mode::ExplicitLatest);
    QCOMPARE(refused.submission.status, GraphicsSubmitStatus::Oversize);
    QVERIFY(!refused.submission.ticket.has_value());
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1));

    // Once the occupant is applied the queue is empty and the same frame is admitted exclusively.
    auto occupant = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(occupant.has_value());
    scheduler.markApplied(*occupant);
    QVERIFY(submitWorker(scheduler, sizedFrame(4U, "b", large), PresentationScheduler::Mode::ExplicitLatest).submission.admitted());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1));
}

void PresentationSchedulerTests::currentSourcesReleaseSharedBackingExactlyOnce()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    const auto applyFrame = [&](const char* source, const std::uint64_t index, const GraphicsSpan<std::uint8_t>& span)
    {
        const bool admitted = submitWorker(scheduler, sizedFrame(index, source, span),
                                           PresentationScheduler::Mode::Configured).submission.admitted();
        auto item = scheduler.take(PresentationScheduler::WakeClass::Latest);
        if (admitted && item.has_value()) scheduler.markApplied(*item);
        return admitted && item.has_value();
    };
    const auto shared = makeSizedSpan(4U * kMiB);
    QVERIFY(applyFrame("a", 1U, shared));
    QVERIFY(applyFrame("b", 2U, shared));
    // Two current sources over one backing count it once.
    QCOMPARE(scheduler.stats().retainedBytes, 4U * kMiB);
    // Replacing one source keeps the backing alive for the other.
    QVERIFY(applyFrame("a", 3U, makeSizedSpan(2U * kMiB)));
    QCOMPARE(scheduler.stats().retainedBytes, 6U * kMiB);
    // Replacing the last holder releases the shared backing exactly once.
    QVERIFY(applyFrame("b", 4U, makeSizedSpan(1U * kMiB)));
    QCOMPARE(scheduler.stats().retainedBytes, 3U * kMiB);
    scheduler.releaseCurrent();
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0));
}

void PresentationSchedulerTests::currentSourcesRetainSharedBacking()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    const auto shared = makeSizedSpan(4U * kMiB);
    for (const auto* source : {"a", "b"})
    {
        QVERIFY(submitWorker(scheduler, sizedFrame(1U, source, shared), PresentationScheduler::Mode::Configured).submission.admitted());
        auto item = scheduler.take(PresentationScheduler::WakeClass::Latest);
        QVERIFY(item.has_value());
        scheduler.markApplied(*item);
    }
    QCOMPARE(scheduler.stats().retainedBytes, 4U * kMiB);
    QVERIFY(submitWorker(scheduler, sizedFrame(2U, "a", 2U * kMiB), PresentationScheduler::Mode::Configured).submission.admitted());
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
    registerSources(scheduler, {"current", "a", "b", "c"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96)));
    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(submitWorker(scheduler, sizedFrame(1, "current", shared), PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);
    auto pending = sizedFrame(2, "a", shared);
    GraphicsFrameAssembler builder;
    builder.revise(pending.payload);
    addSizedImage(builder, "extra", makeSizedSpan(20U * kMiB));
    pending.payload = std::move(builder).publish().value();
    QVERIFY(submitWorker(scheduler, std::move(pending), PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(3, "b", 40U * kMiB), PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().physicalBytes, 120U * kMiB);
    scheduler.releaseCurrent();
    QCOMPARE(scheduler.stats().pendingBytes, 120U * kMiB);
    QCOMPARE(scheduler.stats().physicalBytes, 120U * kMiB);
    QVERIFY(scheduler.stats().pendingOverCap);
    QCOMPARE(submitWorker(scheduler, sizedFrame(4, "c", 1U * kMiB), PresentationScheduler::Mode::Configured).submission.status, GraphicsSubmitStatus::RejectedCapacity);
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
    const auto result = submitWorker(scheduler, frameFor(1U), PresentationScheduler::Mode::Configured);
    QCOMPARE(result.submission.status, GraphicsSubmitStatus::WrongStorageDomain);
    QCOMPARE(scheduler.stats().wrongStorageDomain, std::uint64_t(1));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0));
    std::vector<PresentationScheduler::Item> cancelled;
    scheduler.shutdown(cancelled);
}

void PresentationSchedulerTests::targetReceiptEnqueueDoesNotAllocate()
{
    using Tracker = graphics::SourceContributionTracker;
    bool called = false;
    auto& dispatcher = PresentationTargetDispatcher::instance();
    auto completed = dispatcher.makeObserver(1U, [&](auto) { called = true; });
    completed.front().result = Tracker::TargetState::Cancelled;
    allocationCount = 0;
    countAllocations = true;
    dispatcher.enqueue(std::move(completed));
    countAllocations = false;
    QCOMPARE(allocationCount, std::size_t(0));
    QTRY_VERIFY(called);
    called = false;
    allocationCount = 0;
    countAllocations = true;
    auto reused = dispatcher.makeObserver(2U, [&](auto) { called = true; });
    reused.front().result = Tracker::TargetState::Cancelled;
    dispatcher.enqueue(std::move(reused));
    countAllocations = false;
    QCOMPARE(allocationCount, std::size_t(0));
    QTRY_VERIFY(called);
}

void PresentationSchedulerTests::targetRevisionTracksExactPaint()
{
    graphics::SourceContributionTracker target;
    using State = graphics::SourceContributionTracker::TargetState;
    const auto first = target.allocateRevision();
    const auto second = target.allocateRevision();
    target.submitConversion(first, graphics::PresentationPaintCounters::kInvalidSlotIndex);
    QCOMPARE(target.targetState(first), State::Pending);
    target.installRevision(first);
    target.submitConversion(second, graphics::PresentationPaintCounters::kInvalidSlotIndex);
    target.installRevision(second);
    QCOMPARE(target.targetState(first), State::Superseded);
    QCOMPARE(target.targetState(second), State::Pending);
    target.beginPaintOrRender();
    target.completePaint(nullptr, true);
    QCOMPARE(target.targetState(second), State::Painted2D);
    QCOMPARE(target.targetState(first), State::StaleTarget);
}

void PresentationSchedulerTests::targetSettlePreservesRevisionAndContribution()
{
    using Tracker = graphics::SourceContributionTracker;
    using State = Tracker::TargetState;
    graphics::PresentationPaintCounters counters;
    const std::size_t slot = counters.ensureSlot("source");
    Tracker tracker;
    tracker.reserveSlots(1);
    const auto slotSnapshot = [&]() {
        std::vector<graphics::PresentationPaintCounters::SourceSnapshot> snap;
        counters.snapshotSources(snap);
        return snap.at(slot);
    };
    const auto observe = [&](const std::uint64_t revision) {
        Tracker::ObserverBatch batch;
        batch.push_back(Tracker::Observer{revision, State::Pending, [](State) {}});
        tracker.observe(std::move(batch));
    };

    // A pending revision settled without drawing stays pending for a later
    // draw, which still completes its contribution exactly once.
    const auto first = tracker.allocateRevision();
    tracker.submitConversion(first, slot, &counters);
    tracker.installRevision(first, &counters);
    observe(first);
    QCOMPARE(tracker.settlePendingObservers(State::SkippedHidden), std::size_t{1});
    QCOMPARE(tracker.targetState(first), State::Pending);
    auto firstCompleted = tracker.takeCompleted();
    QVERIFY(!firstCompleted.empty());
    QCOMPARE(firstCompleted.front().result, State::SkippedHidden);
    tracker.beginPaintOrRender();
    tracker.completeRender(&counters, true);
    QCOMPARE(tracker.targetState(first), State::Rendered3D);
    QCOMPARE(slotSnapshot().rendered, std::uint64_t{1});

    // A painting revision whose submission never happens is requeued before
    // its observers settle.
    const auto second = tracker.allocateRevision();
    tracker.submitConversion(second, slot, &counters);
    tracker.installRevision(second, &counters);
    observe(second);
    tracker.beginPaintOrRender();
    tracker.requeuePaintingRevision(&counters);
    QCOMPARE(tracker.settlePendingObservers(State::Cancelled), std::size_t{1});
    auto secondCompleted = tracker.takeCompleted();
    QVERIFY(!secondCompleted.empty());
    QCOMPARE(secondCompleted.front().result, State::Cancelled);
    QCOMPARE(tracker.targetState(second), State::Pending);
    QCOMPARE(slotSnapshot().rendered, std::uint64_t{1});
    tracker.beginPaintOrRender();
    tracker.completeRender(&counters, true);
    QCOMPARE(tracker.targetState(second), State::Rendered3D);
    QCOMPARE(slotSnapshot().rendered, std::uint64_t{2});

    // A painting revision superseded by a newer pending revision settles as
    // Superseded (slots noted once); the newer revision stays pending.
    const auto third = tracker.allocateRevision();
    const auto fourth = tracker.allocateRevision();
    tracker.submitConversion(third, slot, &counters);
    tracker.installRevision(third, &counters);
    observe(third);
    tracker.beginPaintOrRender();
    tracker.submitConversion(fourth, slot, &counters);
    tracker.installRevision(fourth, &counters);
    observe(fourth);
    tracker.requeuePaintingRevision(&counters);
    QCOMPARE(tracker.settlePendingObservers(State::SkippedHidden), std::size_t{1});
    QCOMPARE(tracker.targetState(third), State::Superseded);
    std::vector<std::pair<std::uint64_t, State>> settled;
    auto supersededBatch = tracker.takeCompleted();
    supersededBatch.forEach([&](const Tracker::Observer& observer) {
        settled.emplace_back(observer.revision, observer.result);
    });
    QCOMPARE(settled.size(), std::size_t{2});
    QVERIFY(settled[0] == std::make_pair(third, State::Superseded));
    QVERIFY(settled[1] == std::make_pair(fourth, State::SkippedHidden));
    QCOMPARE(tracker.targetState(fourth), State::Pending);
    QCOMPARE(slotSnapshot().superseded, std::uint64_t{1});
    tracker.beginPaintOrRender();
    tracker.completeRender(&counters, true);
    QCOMPARE(slotSnapshot().rendered, std::uint64_t{3});

    // Settling and requeueing stay allocation-free on the warmed path.
    const auto fifth = tracker.allocateRevision();
    tracker.submitConversion(fifth, slot, &counters);
    tracker.installRevision(fifth, &counters);
    observe(fifth);
    allocationCount = 0;
    countAllocations = true;
    tracker.requeuePaintingRevision(&counters);
    const auto settledCount = tracker.settlePendingObservers(State::Cancelled);
    auto settledBatch = tracker.takeCompleted();
    countAllocations = false;
    QCOMPARE(settledCount, std::size_t{1});
    QCOMPARE(allocationCount, std::size_t{0});
    QVERIFY(!settledBatch.empty());
}

void PresentationSchedulerTests::waiterWakesOnClear()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(useCapacityOne(scheduler));
    QVERIFY(submitWorker(scheduler, frameFor(1U), PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> admitted{false};
    std::thread waiter([&] { admitted = submitWorker(scheduler, frameFor(2U), PresentationScheduler::Mode::Configured).submission.admitted(); });
    QElapsedTimer deadline;
    deadline.start();
    while (scheduler.waitingTicketCount() != 1U && deadline.elapsed() < graphics_test::hangLimitMs) std::this_thread::yield();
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
    QCOMPARE(item->request.frame.metadata().frameIndex, std::uint64_t(2));
}

// Run 2 makes the requested settings effective once old queued work drains (#662).
void PresentationSchedulerTests::guiDrainCompletesConfigSwitch()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    QVERIFY(submitWorker(scheduler, frameFor(1U), PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    QVERIFY(scheduler.configState().pending);
    auto result = submitGui(scheduler, frameFor(2U), PresentationScheduler::Mode::Configured);
    QVERIFY(result.submission.admitted());
    for (const auto& item : result.applyNow) scheduler.releaseInFlight(item);
    QVERIFY(!scheduler.configState().pending);
}

void PresentationSchedulerTests::waiterReevaluatesOnConfigEpoch()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 64)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 20U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> returned{false};
    std::atomic<bool> admitted{false};
    std::atomic<std::uint64_t> epoch{0};
    std::thread waiter([&]()
    {
        const auto result = submitWorker(scheduler, sizedFrame(2U, {}, 20U * kMiB),
            PresentationScheduler::Mode::Configured);
        admitted.store(result.submission.admitted());
        epoch.store(result.submission.configEpoch);
        returned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64)));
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
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 128)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 20U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> returned{false};
    GraphicsSubmitResult submitted;
    std::thread waiter([&]()
    {
        submitted = submitWorker(scheduler, sizedFrame(2U, {}, 20U * kMiB),
            PresentationScheduler::Mode::Configured).submission;
        returned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QVERIFY(!returned.load());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 1, 128)));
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
    QCOMPARE(old->request.frame.metadata().frameIndex, std::uint64_t(1U));
    const auto latest = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(latest.has_value());
    QCOMPARE(latest->request.frame.metadata().frameIndex, std::uint64_t(2U));
    QCOMPARE(latest->admittedAs, GraphicsDisplayQueuePolicy::LatestOnly);
}

void PresentationSchedulerTests::explicitLatestUsesByteLedger()
{
    // Explicit LatestOnly counts its bytes like every other mode: it shares
    // the pending cap, and an above-cap frame is admitted only exclusively.
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 64)));
    constexpr auto explicitLatest = PresentationScheduler::Mode::ExplicitLatest;
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "a", 40U * kMiB), explicitLatest)
                .submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 40U * kMiB);
    QCOMPARE(scheduler.configState().lastFrameBytes, 40U * kMiB);
    // 40 + 40 MiB exceeds the 64 MiB cap: a second source is rejected for capacity.
    const auto second = submitWorker(scheduler, sizedFrame(2U, "b", 40U * kMiB), explicitLatest);
    QCOMPARE(second.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    // An above-cap frame from another source is oversize while "a" is pending.
    const auto large = submitWorker(scheduler, sizedFrame(3U, "b", 100U * kMiB), explicitLatest);
    QCOMPARE(large.submission.status, GraphicsSubmitStatus::Oversize);
    // ... but may replace "a"'s only slot exclusively, up to the ceiling.
    const auto replace = submitWorker(scheduler, sizedFrame(4U, "a", 100U * kMiB), explicitLatest);
    QCOMPARE(replace.submission.status, GraphicsSubmitStatus::ReplacedPending);
    QCOMPARE(scheduler.stats().pendingBytes, 100U * kMiB);
    QCOMPARE(scheduler.stats().oversize, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().rejectedCapacity, std::uint64_t(1U));
}

void PresentationSchedulerTests::waiterOversizeAfterByteCapShrink()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 128)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 20U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    std::atomic<bool> returned{false};
    std::atomic<GraphicsSubmitStatus> status{GraphicsSubmitStatus::Accepted};
    std::thread waiter([&]()
    {
        status.store(submitWorker(scheduler, sizedFrame(2U, {}, 80U * kMiB),
            PresentationScheduler::Mode::Configured).submission.status);
        returned.store(true);
    });
    QVERIFY(waitUntil([&]() { return scheduler.stats().input == 2U; }));
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 1, 64)));
    QVERIFY(waitUntil([&]() { return returned.load(); }));
    waiter.join();
    QCOMPARE(status.load(), GraphicsSubmitStatus::Oversize);
    QCOMPARE(scheduler.stats().oversize, std::uint64_t(1U));
}

void PresentationSchedulerTests::readbackPendingUntilBarrierClears()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, {}, 20U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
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
    registerSources(scheduler, {"a", "b", "c", "d"}, cancelled);
    QCOMPARE(scheduler.configState().worstCaseProducerLeases, std::uint32_t(2U + 5U + 2U));
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::Ordered, 2, 128)));
    QCOMPARE(scheduler.configState().worstCaseProducerLeases, std::uint32_t(2U + 2U));
}

void PresentationSchedulerTests::invalidPayloadRejectedNoSlot()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    const auto rejected = submitWorker(scheduler, TestFrame{},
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
    registerSources(scheduler, {"a"}, cancelled);
    for (const auto policy : {GraphicsDisplayQueuePolicy::LatestOnly, GraphicsDisplayQueuePolicy::Ordered})
    {
        QVERIFY(scheduler.setConfig(configFor(policy, 2, 128)));
        const auto worker = submitWorker(scheduler, sizedFrame(1U, "missing", 1U * kMiB),
            PresentationScheduler::Mode::Configured);
        QCOMPARE(worker.submission.status, GraphicsSubmitStatus::UnregisteredSource);
        QVERIFY(!worker.submission.admitted());
        const auto gui = submitGui(scheduler, sizedFrame(2U, "missing", 1U * kMiB),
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
    registerSources(scheduler, {"a"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));
    for (std::uint64_t index = 1U; index <= 100U; ++index)
    {
        const auto result = submitWorker(scheduler, sizedFrame(index, "a", 1U * kMiB),
            PresentationScheduler::Mode::Configured);
        QVERIFY(result.submission.admitted());
    }
    const auto stats = scheduler.stats();
    QCOMPARE(stats.coalesced, std::uint64_t(99U));
    QCOMPARE(stats.queueDepth, std::uint64_t(1U));
    const auto newest = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Latest);
    QVERIFY(newest.has_value());
    QCOMPARE(newest->request.frame.metadata().frameIndex, std::uint64_t(100U));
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
            if (submitWorker(scheduler, sizedFrame(index, {}, 1U * kMiB),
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
    while (applied.size() < 100U && timer.elapsed() < graphics_test::hangLimitMs)
    {
        auto item = takeAndRelease(scheduler, PresentationScheduler::WakeClass::Fifo);
        if (item)
        {
            applied.push_back(item->request.frame.metadata().frameIndex.value());
        }
        else
        {
            QTest::qWait(1);
        }
    }
    // The consumer takes the 100th frame as soon as it is admitted, which can be before the producer
    // thread runs its `done.store(true)` after the last submit returned; join first, then assert.
    // A stalled burst fails here, and the cleanup guard shuts the scheduler down and joins.
    QCOMPARE(applied.size(), std::size_t(100U));
    producer.join();
    QVERIFY(done.load());
    QCOMPARE(admitted.load(), 100);
    QCOMPARE(applied.size(), std::size_t(100U));
    for (std::size_t index = 0; index < applied.size(); ++index)
    {
        QCOMPARE(applied[index], static_cast<std::uint64_t>(index + 1U));
    }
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
    registerSources(scheduler, std::move(sources), cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));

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
                records.push_back({std::to_string(item->request.source.slot), item->admissionSequence, item->configEpoch});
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
            scheduler.setConfig(configFor(policy, 2, 128));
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
                const auto result = submitWorker(scheduler,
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
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64)));

    const auto makeRangeFrame = [](const std::uint64_t index, std::string source,
                                   const int width, const int height)
    {
        GraphicsFrameAssembler builder;
        RangeSamples range;
        range.width = width;
        range.height = height;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.zValues.assign(static_cast<std::size_t>(width) * height, 1.0F);
        range.addTo(builder, "range", "Range");
        builder.content().metadata.frameIndex = index;
        TestFrame frame;
        frame.payload = std::move(builder).publish().value();
        frame.sourceId = std::move(source);
        return frame;
    };

    // Apply a 60 MiB range frame, release the test's own handle and current,
    // then create and submit a new 60 MiB frame. Because the ledger holds a
    // GraphicsAllocationRef while counting current, frame 1's allocation
    // cannot be freed or reused (no ABA), and frame 2 counts as new pending storage.
    QVERIFY(submitWorker(scheduler, makeRangeFrame(1U, "a", 4096, 3840),
        PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    QVERIFY(current->request.frame.ranges().size() == 1U);
    scheduler.markApplied(*current);
    current.reset();

    TestFrame nextA = makeRangeFrame(2U, "a", 4096, 3840);

    QVERIFY(submitWorker(scheduler, makeRangeFrame(3U, "b", 4096, 2560),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 40U * kMiB);

    const auto rejected = submitWorker(scheduler, std::move(nextA),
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
    registerSources(scheduler, {"current", "a", "b"}, cancelled);
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 96)));

    const auto shared = makeSizedSpan(60U * kMiB);
    QVERIFY(submitWorker(scheduler, sizedFrame(1U, "current", shared),
        PresentationScheduler::Mode::Configured).submission.admitted());
    auto current = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(current.has_value());
    scheduler.markApplied(*current);

    TestFrame pendingA = sizedFrame(2U, "a", shared);
    {
        GraphicsFrameAssembler builder;
        builder.revise(pendingA.payload);
        addSizedImage(builder, "extra", makeSizedSpan(20U * kMiB));
        pendingA.payload = std::move(builder).publish().value();
    }
    QVERIFY(submitWorker(scheduler, std::move(pendingA),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QVERIFY(submitWorker(scheduler, sizedFrame(3U, "b", 40U * kMiB),
        PresentationScheduler::Mode::Configured).submission.admitted());
    QCOMPARE(scheduler.stats().pendingBytes, 60U * kMiB);

    // Replacing a with X(90) must count the 20 MiB that a actually holds in
    // pending, not subtract the 60 MiB shared with current. Correct result:
    // 60 - 20 + 90 = 130 > 96, so the old frame stays.
    const auto rejected = submitWorker(scheduler, sizedFrame(4U, "a", 90U * kMiB),
        PresentationScheduler::Mode::Configured);
    QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(scheduler.stats().pendingBytes, 60U * kMiB);
    QCOMPARE(scheduler.stats().coalesced, std::uint64_t(0U));
}


void PresentationSchedulerTests::analysisRetainReleaseBalances()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    GraphicsFrameAssembler builder;
    RangeSamples range;
    range.width = range.height = 1024;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.zValues.assign(1024U * 1024U, 1.0F);
    range.addTo(builder, "range", "Range");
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
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64)));

    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a", "b"}, cancelled);
    QVERIFY(submitWorker(scheduler, sizedFrame(0U, "a", 1U * kMiB), PresentationScheduler::Mode::Configured).submission.admitted());
    std::weak_ptr<const std::uint8_t> weak;
    {
        auto owner = makeStorage();
        weak = owner;
        const TestFrame frame = sizedFrame(
            1U, "b", makeSizedSpan(std::uint64_t(4096) * 4100U * sizeof(float), std::move(owner)));
        for (int index = 0; index < 20; ++index)
        {
            const auto rejected = submitWorker(scheduler, TestFrame(frame),
                PresentationScheduler::Mode::Configured);
            QCOMPARE(rejected.submission.status, GraphicsSubmitStatus::Oversize);
        }
    }
    scheduler.cancelAll("test", cancelled);
    QVERIFY(weak.expired());
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));
}


void PresentationSchedulerTests::countedAllocationRetainsOwnerUntilReleased()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 128)));

    // 1. Pending -> in-flight -> current retains the borrowed owner across
    //    destruction of all external handles until releaseCurrent() runs.
    std::weak_ptr<const std::uint8_t> weak;
    {
        auto storage = makeStorage();
        weak = storage;
        QVERIFY(submitWorker(scheduler,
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
        QVERIFY(submitWorker(scheduler,
            sizedFrame(2U, {}, 60U * kMiB, std::move(oldStorage)),
            PresentationScheduler::Mode::Configured).submission.admitted());
    }
    auto first = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(first.has_value());
    scheduler.markApplied(*first);
    first.reset();
    QVERIFY(!weakOld.expired());

    QVERIFY(submitWorker(scheduler,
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
    QVERIFY(scheduler.setConfig(configFor(GraphicsDisplayQueuePolicy::LatestOnly, 2, 64)));

    GraphicsFrameAssembler builder;
    RangeSamples range;
    range.width = range.height = 1024;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.zValues.assign(1024U * 1024U, 1.0F);
    range.addTo(builder, "range", "Range");
    builder.content().metadata.frameIndex = 1U;
    TestFrame frame;
    frame.payload = std::move(builder).publish().value();
    QVERIFY(submitWorker(scheduler, std::move(frame),
        PresentationScheduler::Mode::Configured).submission.admitted());

    auto item = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(item.has_value());
    QCOMPARE(scheduler.stats().pendingBytes, std::uint64_t(0U));
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));

    // The in-flight frame already keeps its allocation alive. Live
    // retention must not double-count or leak retained bytes.
    scheduler.retainAnalysis(item->request.frame, item->admissionSequence);
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));
    scheduler.releaseAnalysis(item->request.frame);

    scheduler.markApplied(*item);
    QCOMPARE(scheduler.stats().retainedBytes, 4U * kMiB);
    scheduler.releaseCurrent();
    QCOMPARE(scheduler.stats().retainedBytes, std::uint64_t(0U));
}

void PresentationSchedulerTests::unusedObservationSlotsDoNotCreateRows()
{
    SchedulerHarness harness;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(harness.scheduler, {"camA", "camB"}, cancelled);
    QCOMPARE(harness.scheduler.stats().perSource.size(), std::size_t(0));
    harness.scheduler.resetStats();
    QCOMPARE(harness.scheduler.stats().perSource.size(), std::size_t(0));
    registerSources(harness.scheduler, {"camC"}, cancelled);
    QCOMPARE(harness.scheduler.stats().perSource.size(), std::size_t(0));
    harness.counters->sourcePaintCounter("camC")->fetch_add(1);
    QCOMPARE(harness.scheduler.stats().perSource.size(), std::size_t(1));
}

void PresentationSchedulerTests::removedSourcesKeepBoundedCounts()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    const auto row = [&scheduler](const std::string& id) -> std::optional<GraphicsSourcePresentationStats>
    {
        const auto stats = scheduler.stats();
        const auto it = std::find_if(stats.perSource.begin(), stats.perSource.end(),
                                     [&id](const auto& source) { return source.sourceId == id; });
        return it == stats.perSource.end() ? std::nullopt : std::optional(*it);
    };
    const auto live = scheduler.addRegisteredSource("live");
    QVERIFY(live.has_value());
    harness.counters->sourcePaintCounter("live")->fetch_add(5);
    for (int i = 0; i < 1000; ++i)
    {
        const std::string id = "src-" + std::to_string(i);
        const auto binding = scheduler.addRegisteredSource(id);
        QVERIFY(binding.has_value());
        // A reused slot must not show the counts of the source that had it before.
        QVERIFY(!row(id).has_value());
        harness.counters->sourcePaintCounter(id)->fetch_add(1);
        QVERIFY(scheduler.removeRegisteredSource(*binding, cancelled));
    }
    // One live source, the 64 newest removed ones, and one slot that was free for the next source.
    QCOMPARE(harness.counters->slotCount(), std::size_t(66));
    QCOMPARE(scheduler.stats().perSource.size(), std::size_t(65));
    QCOMPARE(row("live")->painted, std::uint64_t(5));
    QCOMPARE(row("src-999")->painted, std::uint64_t(1));
    QVERIFY(row("src-936").has_value());
    QVERIFY(!row("src-935").has_value());

    // A source that returns under its ID continues its counts, and no later removal forgets it.
    QVERIFY(scheduler.addRegisteredSource("src-936").has_value());
    harness.counters->sourcePaintCounter("src-936")->fetch_add(1);
    for (int i = 0; i < 100; ++i)
    {
        const auto binding = scheduler.addRegisteredSource("again-" + std::to_string(i));
        QVERIFY(scheduler.removeRegisteredSource(*binding, cancelled));
    }
    QCOMPARE(row("src-936")->painted, std::uint64_t(2));
}

void PresentationSchedulerTests::replacedSourcesDoNotLendTheirSlotsToTheReplacement()
{
    SchedulerHarness harness;
    std::vector<PresentationScheduler::Item> cancelled;
    std::set<std::string> first, second;
    for (int i = 0; i < 200; ++i)
    {
        first.insert("first-" + std::to_string(i));
        second.insert("second-" + std::to_string(i));
    }
    registerSources(harness.scheduler, first, cancelled);
    std::vector<std::size_t> old;
    for (const auto& id : first) old.push_back(harness.counters->ensureSlot(id));
    registerSources(harness.scheduler, second, cancelled);
    // The views settle the replaced conversions only now.
    for (const std::size_t slot : old) harness.counters->noteSourceCancelled(slot);
    for (const auto& source : harness.scheduler.stats().perSource)
        QVERIFY2(source.sourceId.rfind("second-", 0) != 0, source.sourceId.c_str());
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
    registerSources(scheduler, initial, cancelled);
    auto* ptr0 = harness.counters->sourcePaintCounter("src-0");
    auto* ptr199 = harness.counters->sourcePaintCounter("src-199");

    std::set<std::string> expanded = std::move(initial);
    for (int i = 200; i < 320; ++i)
    {
        expanded.insert("src-" + std::to_string(i));
    }
    registerSources(scheduler, expanded, cancelled);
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

void PresentationSchedulerTests::warmedGuiAdmissionAllocationIsSteadyAndSourceIndependent()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    std::vector<PresentationScheduler::Item> cancelled;
    registerSources(scheduler, {"a"}, cancelled);
    constexpr std::size_t kFailed = (std::numeric_limits<std::size_t>::max)();
    // One GUI admit + apply cycle with the request prepared outside the counted window. The probe
    // proves the warmed path is steady and that neither the source binding nor a pointer-sized
    // terminal observer adds an allocation over the implicit source with no observer.
    const auto cycle = [&](const std::string& source, const bool withObserver, const std::uint64_t index) -> std::size_t
    {
        auto request = toRequest(scheduler, frameFor(index, source));
        int sink = 0;
        if (withObserver)
        {
            int* target = &sink;
            request.onOutcome = [target](const GraphicsFrameEvent&) { ++*target; };
        }
        allocationCount = 0;
        countAllocations = true;
        auto result = scheduler.submitGui(std::move(request), PresentationScheduler::Mode::Configured);
        const bool admitted = result.submission.admitted();
        const std::size_t applyNow = result.applyNow.size();
        for (auto& item : result.applyNow) scheduler.markApplied(item);
        countAllocations = false;
        const std::size_t counted = allocationCount;
        return (admitted && applyNow == 1U) ? counted : kFailed;
    };
    // Warm the per-source tables, then measure repeated cycles.
    QVERIFY(cycle({}, false, 1U) != kFailed);
    QVERIFY(cycle("a", false, 2U) != kFailed);
    const std::size_t implicitFirst = cycle({}, false, 3U);
    const std::size_t implicitSecond = cycle({}, false, 4U);
    const std::size_t named = cycle("a", false, 5U);
    const std::size_t namedObserved = cycle("a", true, 6U);
    QVERIFY(implicitFirst != kFailed);
    QVERIFY(named != kFailed);
    QVERIFY(namedObserved != kFailed);
    QCOMPARE(implicitSecond, implicitFirst);
    QCOMPARE(named, implicitFirst);
    QCOMPARE(namedObserved, implicitFirst);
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
