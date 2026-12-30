#include "engine/presentation/LivePresentationCycle.h"

#include "engine/GraphicsSceneTypes.h"

#include <QDebug>
#include <QTimer>
#include <QtConcurrent>

#include <algorithm>
#include <limits>
#include <utility>

namespace graphics::presentation
{
namespace
{
constexpr qint64 kNanosecondsPerMillisecond = 1'000'000;

int minimumCyclePeriodMs(const int maxHz) noexcept
{
    return maxHz > 0 ? (1000 + maxHz - 1) / maxHz : 0;
}
}

LivePresentationCycle::LivePresentationCycle(Callbacks callbacks, QObject* parent)
    : QObject(parent)
    , m_callbacks(std::move(callbacks))
{
    // One worker keeps at most one Live calculation running.
    m_analysisPool.setMaxThreadCount(1);
    m_resumeTimer = new QTimer(this);
    m_resumeTimer->setSingleShot(true);
    m_resumeTimer->setTimerType(Qt::PreciseTimer);
    connect(m_resumeTimer, &QTimer::timeout, this, [this]() {
        if (m_activeWork)
            onResumeTimeoutAtElapsed(m_activeWork->elapsed.nsecsElapsed());
    });
    connect(&m_analysisWatcher, &QFutureWatcher<std::any>::finished, this,
            &LivePresentationCycle::onCalculationFinished);
}

LivePresentationCycle::~LivePresentationCycle()
{
    // No callback may reach the owner from teardown: the timer is stopped
    // and disconnected, the watcher disconnected and the pool joined before
    // members die. GraphicsViewer declares its scheduler last, so that
    // member is already destroyed when this member's turn comes; the
    // callbacks are never invoked from here in any case.
    (void)stopForTeardown();
}

bool LivePresentationCycle::beginCycle(PresentationItem& item, std::shared_ptr<GraphicsFrame> root)
{
    if (m_activeWork || !root)
    {
        return false;
    }
    Work work;
    work.root = std::move(root);
    work.item = std::move(item);
    work.hadLiveAnalysis = true;
    work.epoch = m_epoch;
    work.serial = ++m_serialCounter;
    work.diagnosticEpoch = (m_callbacks.diagnosticsEnabled && m_callbacks.diagnosticsEnabled()
                            && m_callbacks.diagnosticEpoch)
        ? m_callbacks.diagnosticEpoch()
        : 0;
    work.elapsed.start();
    if (m_callbacks.pauseIngress)
    {
        m_callbacks.pauseIngress();
    }
    m_activeWork = std::move(work);
    return true;
}

void LivePresentationCycle::captureRequestRevision()
{
    if (m_activeWork)
    {
        m_activeWork->revision = m_requestRevision;
    }
}

bool LivePresentationCycle::dispatchCalculation(std::function<std::any()> calculation)
{
    if (!m_activeWork || !calculation)
    {
        return false;
    }
    m_activeWork->hadLiveAnalysis = true;
    m_analysisWatcher.setFuture(
        QtConcurrent::run(&m_analysisPool, std::move(calculation)));
    return true;
}

void LivePresentationCycle::markApplied(const std::uint64_t serial)
{
    if (isCurrent(serial))
    {
        m_activeWork->applied = true;
    }
}

std::optional<LivePresentationCycle::ActiveItem> LivePresentationCycle::takeActiveItem()
{
    if (!m_activeWork)
    {
        return std::nullopt;
    }
    ActiveItem taken;
    taken.item = std::move(m_activeWork->item);
    taken.root = m_activeWork->root;
    taken.serial = m_activeWork->serial;
    taken.epoch = m_activeWork->epoch;
    return taken;
}

bool LivePresentationCycle::armBarrier(const std::uint64_t serial, std::vector<BarrierKey> keys)
{
    if (!isCurrent(serial))
    {
        return false;
    }
    auto barrier = std::make_shared<BarrierState>();
    for (BarrierKey& key : keys)
    {
        barrier->pending.insert(std::move(key));
    }
    m_activeWork->barrier = std::move(barrier);
    return true;
}

void LivePresentationCycle::completeBarrierRegistration(const std::uint64_t serial)
{
    if (!isCurrent(serial) || !m_activeWork->barrier)
    {
        return;
    }
    m_activeWork->barrier->registrationComplete = true;
    tryResumeAfterBarrier();
}

void LivePresentationCycle::settleBarrierTarget(const std::uint64_t serial, const BarrierKey& key)
{
    if (!isCurrent(serial) || !m_activeWork->barrier)
    {
        return;
    }
    m_activeWork->barrier->pending.erase(key);
    tryResumeAfterBarrier();
}

void LivePresentationCycle::settleBarrierTargetsForTab(const QString& tabId)
{
    if (!m_activeWork || !m_activeWork->barrier || tabId.isEmpty())
    {
        return;
    }
    std::vector<BarrierKey> affected;
    for (const BarrierKey& key : m_activeWork->barrier->pending)
    {
        if (key.tabId == tabId)
        {
            affected.push_back(key);
        }
    }
    if (affected.empty())
    {
        return;
    }
    for (const BarrierKey& key : affected)
    {
        m_activeWork->barrier->pending.erase(key);
    }
    tryResumeAfterBarrier();
}

void LivePresentationCycle::settleBarrierTargetsMatching(
    const std::function<bool(const BarrierKey&)>& matches, const bool immediateResumeOnEmpty)
{
    if (!m_activeWork || !m_activeWork->barrier || !matches)
    {
        return;
    }
    const auto barrier = m_activeWork->barrier;
    const std::uint64_t serial = m_activeWork->serial;
    std::vector<BarrierKey> affected;
    for (const BarrierKey& key : barrier->pending)
    {
        if (matches(key))
        {
            affected.push_back(key);
        }
    }
    for (const BarrierKey& key : affected)
    {
        barrier->pending.erase(key);
    }
    if (affected.empty())
    {
        return;
    }
    if (immediateResumeOnEmpty && barrier->registrationComplete && barrier->pending.empty()
        && !barrier->settled && isCurrent(serial))
    {
        barrier->settled = true;
        finishAndResumeIngress();
        return;
    }
    tryResumeAfterBarrier();
}

bool LivePresentationCycle::finishAndResumeIngress()
{
    if (!m_activeWork)
    {
        return false;
    }
    if (m_resumeTimer)
    {
        m_resumeTimer->stop();
    }
    m_activeWork.reset();
    // The work is dropped before the callback, so a reentrant finish from
    // inside it cannot resume ingress a second time.
    if (m_callbacks.resumeIngress)
    {
        m_callbacks.resumeIngress();
    }
    return true;
}

std::optional<LivePresentationCycle::ActiveItem> LivePresentationCycle::stopForTeardown()
{
    if (m_resumeTimer)
    {
        m_resumeTimer->stop();
        disconnect(m_resumeTimer, nullptr, this, nullptr);
    }
    disconnect(&m_analysisWatcher, nullptr, this, nullptr);
    m_analysisPool.waitForDone();
    if (!m_activeWork)
    {
        return std::nullopt;
    }
    ActiveItem taken;
    taken.item = std::move(m_activeWork->item);
    taken.root = m_activeWork->root;
    taken.serial = m_activeWork->serial;
    taken.epoch = m_activeWork->epoch;
    m_activeWork.reset();
    return taken;
}

void LivePresentationCycle::setMaxHz(const int maxHz)
{
    m_maxHz = std::clamp(maxHz, GraphicsLiveAnalysisLimits::kMinimumHz,
                         GraphicsLiveAnalysisLimits::kMaximumHz);
}

void LivePresentationCycle::onResumeTimeoutAtElapsed(const qint64 elapsedNs)
{
    if (!m_activeWork)
        return;
    // The timer is a wake-up, not a clock. Its notification cannot shorten
    // the configured minimum period of this already-settled cycle.
    const qint64 remainingNs = m_activeWork->resumeNotBeforeNs - elapsedNs;
    if (remainingNs > 0)
    {
        if (m_callbacks.diagnosticsEnabled && m_callbacks.diagnosticsEnabled()
            && m_callbacks.diagnosticEpoch && m_activeWork->diagnosticEpoch == m_callbacks.diagnosticEpoch())
        {
            ++m_diagnosticEarlyResumeWakes;
            m_diagnosticEarlyResumeMaxNs = std::max(m_diagnosticEarlyResumeMaxNs,
                                                    static_cast<quint64>(remainingNs));
        }
        m_resumeTimer->start(static_cast<int>((remainingNs + kNanosecondsPerMillisecond - 1)
                                               / kNanosecondsPerMillisecond));
        return;
    }
    finishAndResumeIngress();
}

bool LivePresentationCycle::resumeTimerActive() const
{
    return m_resumeTimer && m_resumeTimer->isActive();
}

int LivePresentationCycle::decideSlackDelayMs(const qint64 costUs, const int maxHz)
{
    // Leave 25% of the measured processing time, and at least 2 ms, for GUI work.
    int delayMs = static_cast<int>(std::min<qint64>(
        std::numeric_limits<int>::max(), std::max<qint64>(2, (costUs + 3999) / 4000)));
    if (maxHz > 0)
    {
        delayMs = std::max(delayMs,
                           minimumCyclePeriodMs(maxHz) - static_cast<int>(costUs / 1000));
    }
    return delayMs;
}

void LivePresentationCycle::onCalculationFinished()
{
    std::any result;
    // result() rethrows an exception that escaped the calculation. The owner
    // still receives a completion, so the cycle ends and ingress resumes.
    try
    {
        result = m_analysisWatcher.result();
    }
    catch (...)
    {
        qWarning() << "GraphicsEngine Live calculation failed.";
    }
    if (m_callbacks.calculationFinished)
    {
        m_callbacks.calculationFinished(std::move(result));
    }
}

void LivePresentationCycle::tryResumeAfterBarrier()
{
    if (!m_activeWork || !m_activeWork->barrier)
    {
        return;
    }
    BarrierState& barrier = *m_activeWork->barrier;
    if (!barrier.registrationComplete || !barrier.pending.empty() || barrier.settled)
    {
        return;
    }
    const std::uint64_t serial = m_activeWork->serial;
    barrier.settled = true;
    if (!m_activeWork->hadLiveAnalysis)
    {
        finishAndResumeIngress();
        return;
    }
    m_lastCostUs = m_activeWork->elapsed.nsecsElapsed() / 1000;
    if (m_callbacks.diagnosticsEnabled && m_callbacks.diagnosticsEnabled()
        && m_callbacks.diagnosticEpoch && m_activeWork->diagnosticEpoch == m_callbacks.diagnosticEpoch())
    {
        m_diagnosticTiming.add(static_cast<quint64>(m_lastCostUs));
    }
    const bool anyLive = m_callbacks.anyLiveBindingRemains
        ? m_callbacks.anyLiveBindingRemains()
        : false;
    // The callback above may have finished or replaced this cycle.
    if (!isCurrent(serial))
    {
        return;
    }
    if (!anyLive)
    {
        m_resumeDelayMs = 0;
        finishAndResumeIngress();
        return;
    }
    m_resumeDelayMs = decideSlackDelayMs(m_lastCostUs, m_maxHz);
    // Capture the same cap used to plan slack for this cycle. A zero cap
    // keeps the existing adaptive-only timer behavior. Explicit finishes
    // (for example hiding/clearing) do not go through this timer callback.
    m_activeWork->resumeNotBeforeNs = minimumCyclePeriodMs(m_maxHz) * kNanosecondsPerMillisecond;
    if (m_resumeTimer)
    {
        m_resumeTimer->start(m_resumeDelayMs);
    }
}

} // namespace graphics::presentation
