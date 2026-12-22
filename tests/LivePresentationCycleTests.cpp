#include "engine/presentation/LivePresentationCycle.h"

#include <QCoreApplication>
#include <QHash>
#include <QSemaphore>
#include <QThread>
#include <QtTest/QtTest>

#include <any>
#include <cstdint>
#include <memory>
#include <utility>

using graphics::presentation::LivePresentationCycle;
using graphics::presentation::PresentationItem;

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

} // namespace

class LivePresentationCycleTests final : public QObject
{
    Q_OBJECT

private slots:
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
        QTRY_VERIFY_WITH_TIMEOUT(harness.resumes == 1, 2000);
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
        QTRY_VERIFY_WITH_TIMEOUT(harness.finishedCount == 1, 5000);
        QCOMPARE(std::any_cast<int>(harness.lastResult), 42);
        QVERIFY(harness.finishedOnGuiThread);

        harness.armAndComplete({});
        QVERIFY(harness.cycle.lastCostUs() >= 30000);
        QVERIFY(harness.cycle.resumeDelayMs() >= 8);
        QTRY_VERIFY_WITH_TIMEOUT(harness.resumes == 1, 5000);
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
        QVERIFY(entered->tryAcquire(1, 5000));
        harness.cycle.invalidateForRequestEdit();
        harness.cycle.invalidateForClearOrTopology();
        QVERIFY(harness.cycle.activeEpoch() != harness.cycle.epoch());
        QVERIFY(harness.cycle.activeRequestRevision() != harness.cycle.requestRevision());
        release->release();
        QTRY_VERIFY_WITH_TIMEOUT(harness.finishedCount == 1, 5000);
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
        QVERIFY(entered->tryAcquire(1, 5000));
        release->release();
        // Destroy without returning to the event loop: the queued finish
        // must be discarded, never delivered into the dead owner.
        cycle.reset();
        QCoreApplication::processEvents();
        QCOMPARE(*finished, 0);
        QCOMPARE(*resumes, 0);
    }
};

QTEST_GUILESS_MAIN(LivePresentationCycleTests)

#include "LivePresentationCycleTests.moc"
