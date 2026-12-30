#pragma once

/**
 * @file LivePresentationCycle.h
 * @brief GUI-thread owner of one Live presentation cycle for GraphicsViewer.
 *
 * A cycle takes one admitted item, pauses presentation ingress, runs the
 * caller's calculation on a single-worker pool, arms a post-commit barrier
 * over the committed display targets, waits for those targets to settle,
 * holds an adaptive UI-slack interval, and resumes ingress exactly once.
 *
 * The cycle is internal. It knows scheduler items and opaque barrier keys,
 * but no viewer widgets, tabs, slots, pages, plots or backends. Everything
 * it needs from GraphicsViewer arrives through the callbacks fixed at
 * construction. The calculation job type stays opaque to the cycle: work
 * and its finished result cross the pool boundary as `std::any`.
 *
 * Threading: the cycle and all of its Qt objects are affine to the GUI
 * thread that constructs it. Only the dispatched calculation itself runs on
 * the pool, and it must be self-contained: captured by value, touching no
 * widget or engine state.
 */

#include "engine/GraphicsDiagnostics.h"
#include "engine/presentation/PresentationScheduler.h"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QObject>
#include <QThreadPool>

#include <any>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <vector>

class QTimer;

namespace graphics::presentation
{

class LivePresentationCycle final : public QObject
{
    Q_OBJECT

public:
    /** Callbacks into the owning viewer, fixed at construction. */
    struct Callbacks
    {
        /** Pauses scheduler ingress (runs under the viewer's ingress mutex). */
        std::function<void()> pauseIngress;
        /** Resumes scheduler ingress; runs exactly once per finished cycle. */
        std::function<void()> resumeIngress;
        /** True while any Live binding remains on a participating host. */
        std::function<bool()> anyLiveBindingRemains;
        /** Delivers a finished calculation result on the GUI thread. */
        std::function<void(std::any)> calculationFinished;
        /** Current diagnostic capture state of the owner. */
        std::function<bool()> diagnosticsEnabled;
        /** Current diagnostic epoch of the owner. */
        std::function<quint64()> diagnosticEpoch;
    };

    /**
     * One pending barrier target. The tab identity is opaque to the cycle;
     * which host currently owns a tab is resolved by the owner at settle
     * time through the predicate of settleBarrierTargetsMatching(), never
     * stamped onto the key when the barrier is armed.
     */
    struct BarrierKey
    {
        QString tabId;
        std::uint64_t tabGeneration = 0;
        std::uint64_t hostBindingGeneration = 0;
        QString targetIdentity;

        [[nodiscard]] friend bool operator==(const BarrierKey& left, const BarrierKey& right)
        {
            return left.tabId == right.tabId && left.tabGeneration == right.tabGeneration
                && left.hostBindingGeneration == right.hostBindingGeneration
                && left.targetIdentity == right.targetIdentity;
        }
        [[nodiscard]] friend bool operator<(const BarrierKey& left, const BarrierKey& right)
        {
            if (left.tabId != right.tabId) return left.tabId < right.tabId;
            if (left.tabGeneration != right.tabGeneration) return left.tabGeneration < right.tabGeneration;
            if (left.hostBindingGeneration != right.hostBindingGeneration)
                return left.hostBindingGeneration < right.hostBindingGeneration;
            return left.targetIdentity < right.targetIdentity;
        }
    };

    /** The admitted item and its retained root, taken out of the active cycle. */
    struct ActiveItem
    {
        PresentationItem item;
        std::shared_ptr<GraphicsFrame> root;
        std::uint64_t serial = 0;
        /** Cycle epoch captured when this item began. */
        std::uint64_t epoch = 0;
    };

    explicit LivePresentationCycle(Callbacks callbacks, QObject* parent = nullptr);
    ~LivePresentationCycle() override;

    LivePresentationCycle(const LivePresentationCycle&) = delete;
    LivePresentationCycle& operator=(const LivePresentationCycle&) = delete;
    LivePresentationCycle(LivePresentationCycle&&) = delete;
    LivePresentationCycle& operator=(LivePresentationCycle&&) = delete;

    /** True while a cycle is active (begun and not yet finished or taken down). */
    [[nodiscard]] bool isActive() const noexcept { return m_activeWork.has_value(); }
    /** Serial of the active cycle, or 0 when none is active. */
    [[nodiscard]] std::uint64_t activeSerial() const noexcept
    {
        return m_activeWork ? m_activeWork->serial : 0;
    }
    /** True when `serial` still names the active cycle. */
    [[nodiscard]] bool isCurrent(const std::uint64_t serial) const noexcept
    {
        return m_activeWork && m_activeWork->serial == serial;
    }
    /** Current clear/topology epoch counter. */
    [[nodiscard]] std::uint64_t epoch() const noexcept { return m_epoch; }
    /** Epoch captured by the active cycle, or 0 when none is active. */
    [[nodiscard]] std::uint64_t activeEpoch() const noexcept
    {
        return m_activeWork ? m_activeWork->epoch : 0;
    }
    /** Current request-edit revision counter. */
    [[nodiscard]] std::uint64_t requestRevision() const noexcept { return m_requestRevision; }
    /** Request revision captured for the active cycle's calculation. */
    [[nodiscard]] std::uint64_t activeRequestRevision() const noexcept
    {
        return m_activeWork ? m_activeWork->revision : 0;
    }
    /** True between beginCommit() and endCommit(). */
    [[nodiscard]] bool isCommitting() const noexcept { return m_committing; }
    /** True once the active cycle's item has been applied. */
    [[nodiscard]] bool isApplied() const noexcept
    {
        return m_activeWork && m_activeWork->applied;
    }
    /** True when the active cycle has an armed barrier. */
    [[nodiscard]] bool hasBarrier() const noexcept
    {
        return m_activeWork && m_activeWork->barrier;
    }
    /** True when the armed barrier still has pending targets. */
    [[nodiscard]] bool hasPendingBarrierTargets() const noexcept
    {
        return m_activeWork && m_activeWork->barrier && !m_activeWork->barrier->pending.empty();
    }
    /**
     * Active item, read-only. Valid only until the next cycle operation or
     * owner callback: callers must copy what they need (serial, epoch,
     * source) and re-check the serial before touching the cycle again.
     */
    [[nodiscard]] const PresentationItem& activeItem() const
    {
        return m_activeWork->item;
    }
    /** Retained root of the active cycle, read-only; a copy, safe to hold briefly. */
    [[nodiscard]] std::shared_ptr<const GraphicsFrame> activeRoot() const
    {
        return m_activeWork ? m_activeWork->root : nullptr;
    }
    /** Source binding of the active cycle's item. */
    [[nodiscard]] GraphicsSourceBinding activeSource() const
    {
        return m_activeWork ? m_activeWork->item.request.source : GraphicsSourceBinding{};
    }

    /**
     * Begins a cycle over `item` and its retained `root`: stamps serial,
     * epoch and diagnostic epoch, starts the elapsed timer, then pauses
     * ingress through the callback. Returns false without touching `item`
     * when a cycle is already active or `root` is null. The caller retains
     * the root for analysis before calling and releases it exactly once
     * when the commit outcome is decided.
     */
    bool beginCycle(PresentationItem& item, std::shared_ptr<GraphicsFrame> root);
    /** Captures the current request revision for the active cycle. */
    void captureRequestRevision();
    /**
     * Runs `calculation` on the analysis pool. The result is delivered to
     * the calculationFinished callback on the GUI thread; the job type is
     * erased into `std::any` by the caller. A calculation that throws
     * delivers an empty result. Returns false when no cycle is active or
     * `calculation` is empty.
     */
    bool dispatchCalculation(std::function<std::any()> calculation);
    /** Bumps the request revision: a request edit obsoletes captured work. */
    void invalidateForRequestEdit() noexcept { ++m_requestRevision; }
    /** Bumps the epoch: a clear or topology change obsoletes the active cycle. */
    void invalidateForClearOrTopology() noexcept { ++m_epoch; }
    /** Marks the owner as committing the active item (fences stay put). */
    void beginCommit() noexcept { m_committing = true; }
    /** Clears the committing mark after the commit returns. */
    void endCommit() noexcept { m_committing = false; }
    /** Marks the active cycle applied; no-op unless `serial` is current. */
    void markApplied(const std::uint64_t serial);
    /**
     * Moves the active item and root out of the cycle for the commit
     * orchestration. The cycle shell (serial, epoch, barrier) stays active
     * until finishAndResumeIngress(), so serial re-checks keep their
     * meaning across callbacks. Transient: the returned item is owned by
     * the caller from here on.
     */
    std::optional<ActiveItem> takeActiveItem();

    /** Arms the post-commit barrier for the current cycle with `keys`. */
    bool armBarrier(const std::uint64_t serial, std::vector<BarrierKey> keys);
    /** Opens the registration gate; resumes when the barrier has drained. */
    void completeBarrierRegistration(const std::uint64_t serial);
    /** Settles one pending target; idempotent and ignored for stale serials. */
    void settleBarrierTarget(const std::uint64_t serial, const BarrierKey& key);
    /** Settles every pending target of one opaque tab identity. */
    void settleBarrierTargetsForTab(const QString& tabId);
    /**
     * Settles every pending target for which `matches(key)` holds. The
     * owner supplies the predicate and resolves current host ownership of
     * each key's tab inside it, at settle time. With
     * `immediateResumeOnEmpty`, a drained barrier finishes at once instead
     * of taking the adaptive slack (the hide/teardown path). Does nothing
     * when the predicate matches no pending target.
     */
    void settleBarrierTargetsMatching(const std::function<bool(const BarrierKey&)>& matches,
                                      bool immediateResumeOnEmpty);

    /**
     * Finishes the active cycle and resumes ingress exactly once: stops the
     * resume timer, drops the active work, then runs the resume callback.
     * Returns false when no cycle is active.
     */
    bool finishAndResumeIngress();

    /**
     * Teardown: stops the timer, disconnects the watcher, joins the pool
     * and takes the active item out without invoking any callback. The
     * caller releases the analysis retention and delivers the terminal
     * outcome. Idempotent; also run by the destructor.
     */
    std::optional<ActiveItem> stopForTeardown();

    /** Configured cycle-rate cap in Hz (0 = adaptive pacing only). */
    [[nodiscard]] int maxHz() const noexcept { return m_maxHz; }
    /** Sets the cycle-rate cap, clamped to the Live analysis limits. */
    void setMaxHz(int maxHz);
    /** Measured processing cost of the last settled cycle, in microseconds. */
    [[nodiscard]] qint64 lastCostUs() const noexcept { return m_lastCostUs; }
    /** Slack decided for the last settled cycle, in milliseconds. */
    [[nodiscard]] int resumeDelayMs() const noexcept { return m_resumeDelayMs; }
    /** True while the adaptive-slack resume timer runs. */
    [[nodiscard]] bool resumeTimerActive() const;
#ifdef GRAPHICSENGINE_TESTING
    /** Test-only: the resume timer, for inspection of its state. */
    [[nodiscard]] QTimer* resumeTimer() const noexcept { return m_resumeTimer; }
    /** Test-only: an ordinary timer observation on a deterministic cycle clock. */
    void resumeTimeoutAtElapsedForTest(qint64 elapsedNs) { onResumeTimeoutAtElapsed(elapsedNs); }
    /** Test-only: the single-threaded analysis pool, for worker gating. */
    [[nodiscard]] QThreadPool& analysisPool() noexcept { return m_analysisPool; }
    /** Test-only: the calculation watcher, for inspection of its state. */
    [[nodiscard]] QFutureWatcher<std::any>& analysisWatcher() noexcept { return m_analysisWatcher; }
#endif
    /** The cycle diagnostic timing distribution. */
    [[nodiscard]] const GraphicsDiagnosticTiming& diagnosticTiming() const noexcept
    {
        return m_diagnosticTiming;
    }
    /** Capped timer notifications received before their cycle deadline, in this diagnostic epoch. */
    [[nodiscard]] quint64 diagnosticEarlyResumeWakes() const noexcept { return m_diagnosticEarlyResumeWakes; }
    /** Greatest remaining time at such a notification, in nanoseconds. */
    [[nodiscard]] quint64 diagnosticEarlyResumeMaxNs() const noexcept { return m_diagnosticEarlyResumeMaxNs; }
    /** Drops every recorded cycle timing sample and early notification count. */
    void resetDiagnosticTiming()
    {
        m_diagnosticTiming = {};
        m_diagnosticEarlyResumeWakes = 0;
        m_diagnosticEarlyResumeMaxNs = 0;
    }

    /**
     * Slack after a settled cycle: 25% of the measured processing wall time,
     * rounded up to whole milliseconds with a 2 ms minimum, widened so the
     * complete cycle period meets `maxHz` when a cap is set.
     */
    [[nodiscard]] static int decideSlackDelayMs(qint64 costUs, int maxHz);

private:
    /** Registration-complete gate over the pending post-commit targets. */
    struct BarrierState
    {
        bool registrationComplete = false;
        bool settled = false;
        std::set<BarrierKey> pending;
    };

    struct Work
    {
        PresentationItem item;
        std::shared_ptr<GraphicsFrame> root;
        std::uint64_t epoch = 0;
        std::uint64_t revision = 0;
        std::uint64_t serial = 0;
        quint64 diagnosticEpoch = 0;
        QElapsedTimer elapsed;
        qint64 resumeNotBeforeNs = 0; // minimum cycle elapsed time, captured when capped slack is planned
        bool applied = false;
        bool hadLiveAnalysis = false;
        std::shared_ptr<BarrierState> barrier;
    };

    void onCalculationFinished();
    void onResumeTimeoutAtElapsed(qint64 elapsedNs);
    void tryResumeAfterBarrier();

    Callbacks m_callbacks;
    std::optional<Work> m_activeWork;
    std::uint64_t m_epoch = 0;
    std::uint64_t m_requestRevision = 0;
    std::uint64_t m_serialCounter = 0;
    bool m_committing = false;
    int m_maxHz = 0;
    qint64 m_lastCostUs = 0;
    int m_resumeDelayMs = 0;
    GraphicsDiagnosticTiming m_diagnosticTiming;
    quint64 m_diagnosticEarlyResumeWakes = 0;
    quint64 m_diagnosticEarlyResumeMaxNs = 0;
    QTimer* m_resumeTimer = nullptr;
    // Declared pool before watcher: the watcher is destroyed first, so no
    // finished signal reaches the owner; the pool destructor then joins.
    QThreadPool m_analysisPool;
    QFutureWatcher<std::any> m_analysisWatcher;
};

} // namespace graphics::presentation
