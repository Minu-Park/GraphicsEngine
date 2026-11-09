#include "engine/presentation/PresentationScheduler.h"

#include <QElapsedTimer>
#include <QtTest/QtTest>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using graphics::presentation::PresentationScheduler;

namespace
{
GraphicsPresentationFrame frameFor(const std::uint64_t index, std::string source = {})
{
    GraphicsPresentationFrame frame;
    frame.payload.metadata.frameIndex = index;
    frame.sourceId = std::move(source);
    return frame;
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

/** Owns one scheduler and tears it down through its required shutdown path. */
class SchedulerHarness final
{
public:
    SchedulerHarness()
        : scheduler([this](const PresentationScheduler::WakeClass cls) { wakes.record(cls); })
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
    PresentationScheduler scheduler;
};

class PresentationSchedulerTests final : public QObject
{
    Q_OBJECT

private slots:
    void parityOrderedWorkerCapacityOne();
    void parityGuiDrainFifo();
    void parityGuiRejectPausedFull();
    void parityStrictSharesSlot();
    void parityLatestCoalesceKeepsOrder();
    void parityAlternation();
    void noCallbackUnderLock();
    void onePostedWakePerClassUnderStall();
    void shutdownWakesAllWaiters();
    void cancelledItemsDestroyedOutsideLock();
};

void PresentationSchedulerTests::parityOrderedWorkerCapacityOne()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;
    auto& wakes = harness.wakes;

    std::atomic<bool> firstReturned{false};
    std::thread first([&]()
    {
        firstReturned.store(scheduler.submitWorker(
            frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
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
            frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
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
    QCOMPARE(firstItem->frame.payload.metadata.frameIndex, std::uint64_t(1U));
    QTRY_VERIFY_WITH_TIMEOUT(secondReturned.load(), 2000);
    second.join();
    QVERIFY(secondAdmitted.load());
    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));

    scheduler.rearm();
    const auto secondItem = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(secondItem.has_value());
    QCOMPARE(secondItem->frame.payload.metadata.frameIndex, std::uint64_t(2U));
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
            frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
    });
    worker.join();
    QVERIFY(workerAdmitted.load());
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    const auto drained = scheduler.submitGui(
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(drained.admitted);
    QVERIFY(!drained.deferred);
    QVERIFY(!drained.strictClaim.has_value());
    QCOMPARE(drained.applyNow.size(), std::size_t(2U));
    QCOMPARE(drained.applyNow[0].frame.payload.metadata.frameIndex, std::uint64_t(1U));
    QCOMPARE(drained.applyNow[1].frame.payload.metadata.frameIndex, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().input, std::uint64_t(2U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(0U));
}

void PresentationSchedulerTests::parityGuiRejectPausedFull()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;

    scheduler.pause();
    const auto first = scheduler.submitGui(
        frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(first.admitted);
    QVERIFY(first.deferred);
    QCOMPARE(scheduler.stats().input, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    const auto second = scheduler.submitGui(
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered);
    QVERIFY(!second.admitted);
    QCOMPARE(std::string(second.reason), std::string("gui-ordered-slot-full"));
    QCOMPARE(scheduler.stats().input, std::uint64_t(1U));
    QCOMPARE(scheduler.stats().queueDepth, std::uint64_t(1U));

    scheduler.resume();
    QCOMPARE(harness.wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(1U));
    const auto item = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(item.has_value());
    QCOMPARE(item->frame.payload.metadata.frameIndex, std::uint64_t(1U));
}

void PresentationSchedulerTests::parityStrictSharesSlot()
{
    SchedulerHarness harness;
    auto& scheduler = harness.scheduler;

    std::atomic<bool> strictReturned{false};
    std::atomic<bool> strictAdmitted{false};
    std::thread strict([&]()
    {
        strictAdmitted.store(scheduler.submitWorker(
            frameFor(1U), PresentationScheduler::Mode::ExplicitStrict).admitted);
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
            frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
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
    QCOMPARE(first->frame.payload.metadata.frameIndex, std::uint64_t(1U));
    first->waiter->complete(true);
    QTRY_VERIFY_WITH_TIMEOUT(strictReturned.load(), 2000);
    strict.join();
    QVERIFY(strictAdmitted.load());

    QVERIFY(waitUntil([&]() { return scheduler.stats().queueDepth == 1U; }));
    scheduler.rearm();
    const auto second = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(second.has_value());
    QCOMPARE(second->frame.payload.metadata.frameIndex, std::uint64_t(2U));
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
        frameFor(1U, "a"), PresentationScheduler::Mode::ExplicitLatest).admitted);
    QVERIFY(scheduler.submitWorker(
        frameFor(2U, "b"), PresentationScheduler::Mode::ExplicitLatest).admitted);
    auto last = scheduler.submitWorker(
        frameFor(3U, "a"), PresentationScheduler::Mode::ExplicitLatest);
    QVERIFY(last.admitted);
    QVERIFY(last.replaced.has_value());
    QCOMPARE(last.replaced->frame.payload.metadata.frameIndex, std::uint64_t(1U));

    const auto stats = scheduler.stats();
    QCOMPARE(stats.input, std::uint64_t(3U));
    QCOMPARE(stats.coalesced, std::uint64_t(1U));
    QCOMPARE(stats.queueDepth, std::uint64_t(2U));

    const auto sourceA = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(sourceA.has_value());
    QCOMPARE(sourceA->frame.payload.metadata.frameIndex, std::uint64_t(3U));
    scheduler.rearm();
    const auto sourceB = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(sourceB.has_value());
    QCOMPARE(sourceB->frame.payload.metadata.frameIndex, std::uint64_t(2U));
    // The coalesced source kept its original pending position and metadata.
    QVERIFY(sourceA->admissionSequence < sourceB->admissionSequence);
    QVERIFY(sourceA->admittedAt <= sourceB->admittedAt);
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
        frameFor(1U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
    QVERIFY(scheduler.submitGui(
        frameFor(11U, "a"), PresentationScheduler::Mode::ExplicitLatest).admitted);
    scheduler.resume();
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(1U));
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Latest), std::size_t(0U));

    const auto orderedFirst = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(orderedFirst.has_value());
    QCOMPARE(orderedFirst->frame.payload.metadata.frameIndex, std::uint64_t(1U));

    // Taking the FIFO item moves the preference to Latest. Queue another FIFO
    // frame while paused, then resume with both classes pending.
    scheduler.pause();
    QVERIFY(scheduler.submitGui(
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
    scheduler.resume();
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Latest), std::size_t(1U));

    const auto latest = scheduler.take(PresentationScheduler::WakeClass::Latest);
    QVERIFY(latest.has_value());
    QCOMPARE(latest->frame.payload.metadata.frameIndex, std::uint64_t(11U));

    // Latest is now empty; the remaining FIFO frame must still receive a wake.
    scheduler.rearm();
    QCOMPARE(wakes.count(PresentationScheduler::WakeClass::Fifo), std::size_t(2U));
    const auto orderedSecond = scheduler.take(PresentationScheduler::WakeClass::Fifo);
    QVERIFY(orderedSecond.has_value());
    QCOMPARE(orderedSecond->frame.payload.metadata.frameIndex, std::uint64_t(2U));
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
        frameFor(1U), PresentationScheduler::Mode::ExplicitLatest).admitted);
    QVERIFY(scheduler.submitWorker(
        frameFor(2U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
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
        std::move(guarded), PresentationScheduler::Mode::ExplicitOrdered).admitted);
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
                    PresentationScheduler::Mode::ExplicitLatest).admitted)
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
            frameFor(10000U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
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
            frameFor(10001U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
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
            if (scheduler.submitWorker(
                frameFor(static_cast<std::uint64_t>(index)),
                PresentationScheduler::Mode::ExplicitStrict).admitted)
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
    // matching GraphicsEngine's m_livePresentationWork. Freeing the slot admits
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
        probingFrame(1U), PresentationScheduler::Mode::ExplicitOrdered).admitted);
    QVERIFY(scheduler.submitGui(
        probingFrame(2U), PresentationScheduler::Mode::ExplicitLatest).admitted);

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
        probingFrame(3U), PresentationScheduler::Mode::ExplicitLatest).admitted);
    auto replacement = scheduler.submitGui(
        probingFrame(4U), PresentationScheduler::Mode::ExplicitLatest);
    QVERIFY(replacement.admitted);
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

}

QTEST_GUILESS_MAIN(PresentationSchedulerTests)

#include "PresentationSchedulerTests.moc"
