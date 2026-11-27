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

/** Batches target receipts at the existing GUI event-loop idle boundary. */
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
        graphics::SourceContributionTracker::ObserverBatch node;
        if (m_free.empty())
            node.push_back({revision, graphics::SourceContributionTracker::TargetState::Pending, std::move(observer)});
        else
        {
            node.splice(node.end(), m_free, m_free.begin());
            node.front().revision = revision;
            node.front().result = graphics::SourceContributionTracker::TargetState::Pending;
            node.front().callback = std::move(observer);
        }
        return node;
    }

    void enqueue(graphics::SourceContributionTracker::ObserverBatch completed) noexcept
    {
        m_completed.splice(m_completed.end(), completed);
    }

private:
    explicit PresentationTargetDispatcher(QObject* parent) : QObject(parent)
    {
        QObject::connect(QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock, this, [this] {
            QPointer<PresentationTargetDispatcher> self(this);
            while (!m_completed.empty())
            {
                graphics::SourceContributionTracker::ObserverBatch completed;
                completed.splice(completed.end(), m_completed);
                while (!completed.empty())
                {
                    auto callback = std::move(completed.front().callback);
                    const auto result = completed.front().result;
                    m_free.splice(m_free.end(), completed, completed.begin());
                    if (callback) callback(result);
                    if (!self) return;
                }
            }
        });
    }
    graphics::SourceContributionTracker::ObserverBatch m_completed;
    graphics::SourceContributionTracker::ObserverBatch m_free;
};
