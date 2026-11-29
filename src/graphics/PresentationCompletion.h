#pragma once

#include <utility>

/**
 * @brief Completes the current waiter batch in order on the presentation thread.
 * @note Clears the source before callbacks so reentrant registrations wait for
 *       the next batch. Empty callbacks are ignored; exceptions propagate.
 */
template <typename Waiters>
void drainPresentationCompletions(Waiters& waiters)
{
    if (waiters.empty())
    {
        return;
    }
    auto completions = std::move(waiters);
    waiters.clear();
    for (auto& completion : completions)
    {
        if (completion)
        {
            completion();
        }
    }
}

#include "graphics/PresentationPaintCounters.h"
#include <QCoreApplication>
#include <QAbstractEventDispatcher>
#include <QPointer>
#include <atomic>
#include <new>

/**
 * Delivers target receipts on the GUI thread at the next event-loop pass, in every pumping mode.
 *
 * Delivery guarantee: `enqueue()` arms one coalesced wake, a posted event, when none is pending.
 * The event is delivered by `exec()`, a nested loop, `processEvents()` and `QTest::qWait`/`QTRY_*`
 * alike, never inside a paint or render callback, so a receipt waits at most for the events already
 * queued ahead of it, and an event loop that never blocks cannot delay it indefinitely. The wake is
 * armed once per batch; receipts enqueued while a batch is delivered arm the next wake.
 *
 * Allocation: the wake event lives in static storage, is rebuilt with placement new and ignores
 * `delete` (class-specific no-op `operator delete`), so arming allocates nothing. Qt's own post-event
 * list grows only above its capacity; the constructor posts and delivers a few events once so the
 * list has capacity before the first receipt. Observer nodes are intrusive and recycled through
 * `m_free`, so `makeObserver` and `enqueue` allocate only when no recycled node exists.
 */
class PresentationTargetDispatcher final : public QObject
{
public:
    static PresentationTargetDispatcher& instance()
    {
        static PresentationTargetDispatcher* dispatcher = new PresentationTargetDispatcher(QCoreApplication::instance());
        return *dispatcher;
    }

    [[nodiscard]] graphics::SourceContributionTracker::ObserverBatch makeObserver(
        std::uint64_t revision, graphics::SourceContributionTracker::TargetObserver observer)
    {
        using Tracker = graphics::SourceContributionTracker;
        Tracker::Observer* node = nullptr;
        if (m_free.empty())
        {
            node = new Tracker::Observer{revision, Tracker::TargetState::Pending, std::move(observer)};
        }
        else
        {
            node = m_free.popFront();
            node->revision = revision;
            node->result = Tracker::TargetState::Pending;
            node->callback = std::move(observer);
        }
        Tracker::ObserverBatch batch;
        batch.appendNode(node);
        return batch;
    }

    void enqueue(graphics::SourceContributionTracker::ObserverBatch&& completed) noexcept
    {
        m_completed.splice(completed);
        if (!m_completed.empty()) armWake();
    }

protected:
    bool event(QEvent* event) override
    {
        if (event != nullptr && event->type() == wakeType())
        {
            // Re-armable before the batch is delivered: callbacks may enqueue again.
            m_wakePosted.store(false, std::memory_order_release);
            deliver();
            return true;
        }
        return QObject::event(event);
    }

private:
    static QEvent::Type wakeType()
    {
        static const QEvent::Type type = static_cast<QEvent::Type>(QEvent::registerEventType());
        return type;
    }

    /** Posted wake. Its storage is reused, so `delete` must not free it. */
    class WakeEvent final : public QEvent
    {
    public:
        WakeEvent() : QEvent(wakeType()) {}
        static void operator delete(void*) noexcept {}
        static void operator delete(void*, void*) noexcept {}
    };

    explicit PresentationTargetDispatcher(QObject* parent) : QObject(parent)
    {
        (void)wakeType();
        // Cold path: give Qt's post-event list capacity so arming a wake never grows it.
        constexpr int kWarmEvents = 16;
        for (int index = 0; index < kWarmEvents; ++index)
            QCoreApplication::postEvent(this, new QEvent(static_cast<QEvent::Type>(QEvent::User + 1)));
        QCoreApplication::sendPostedEvents(this, QEvent::User + 1);
    }

    void armWake() noexcept
    {
        if (m_wakePosted.exchange(true, std::memory_order_acq_rel)) return;
        // Two slots: the wake being delivered is never rebuilt while Qt still owns it.
        m_slot ^= 1U;
        auto* wake = new (&m_wakeStorage[m_slot]) WakeEvent();
        QCoreApplication::postEvent(this, wake);
    }

    void deliver()
    {
        QPointer<PresentationTargetDispatcher> self(this);
        while (!m_completed.empty())
        {
            graphics::SourceContributionTracker::ObserverBatch batch;
            batch.splice(m_completed);
            while (!batch.empty())
            {
                graphics::SourceContributionTracker::Observer* node = batch.popFront();
                auto callback = std::move(node->callback);
                node->callback = nullptr;
                const auto result = node->result;
                m_free.appendNode(node);
                if (callback) callback(result);
                if (!self) return;
            }
        }
    }

    graphics::SourceContributionTracker::ObserverBatch m_completed;
    graphics::SourceContributionTracker::ObserverBatch m_free;
    std::atomic<bool> m_wakePosted{false};
    unsigned m_slot = 0U;
    alignas(WakeEvent) unsigned char m_wakeStorage[2][sizeof(WakeEvent)];
};
