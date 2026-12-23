#include "engine/presentation/DerivedBuildPipeline.h"

#include "engine/GraphicsFrameBuilder.h"
#include "engine/range/GraphicsViewerPreparedRange.h"
#include "engine/range/RangeFrameGeometryBuilder.h"

#include <QDebug>
#include <QPointer>
#include <QtConcurrent>

#include <type_traits>
#include <variant>

namespace graphics::presentation
{

DerivedBuildRequest::~DerivedBuildRequest() = default;
DerivedBuildResult::~DerivedBuildResult() = default;
DerivedBuildFinished::~DerivedBuildFinished() = default;

DerivedBuildResult buildDerivedGeometry(const DerivedBuildRequest& request, const std::atomic<bool>* cancelled,
                                        const GraphicsFrameContext& context)
{
    DerivedBuildResult result;
    result.kind = request.kind;
    if (request.kind == DerivedBuildKind::Surface)
    {
        auto surface = GraphicsViewerPreparedRange::build(*request.source, request.topology, cancelled);
        if (surface)
        {
            auto prepared = std::make_shared<GraphicsViewerPreparedRange>(std::move(*surface));
            // Null unless the configured backend packs on this worker.
            result.drawPayload = packSurfaceForConfiguredBackend(
                *prepared, request.source, request.colors, cancelled);
            result.surface = std::move(prepared);
        }
    }
    else if (!request.direct.isEmpty())
    {
        std::visit(
            [&](const auto& geometry)
            {
                if constexpr (!std::is_same_v<std::decay_t<decltype(geometry)>, std::monostate>)
                {
                    if (geometry) result.drawPayload = packDirectForConfiguredBackend(*geometry, request.colors, cancelled);
                }
            },
            request.direct.value);
    }
    else
    {
        auto builderContext = context;
        GraphicsFrameBuilder builder(builderContext);
        auto cloud = RangeFrameGeometryBuilder::buildPointCloud(
            builder, *request.source, true, &result.rowPointStarts, cancelled);
        if (cloud)
        {
            builder.addPointCloud("derived", std::move(cloud).value(), "Derived Point Cloud");
            auto published = std::move(builder).publish();
            if (published)
            {
                result.cloud = published.value().pointClouds().front().payload;
                // Null unless the configured backend packs on this worker.
                result.drawPayload = packPointCloudForConfiguredBackend(
                    result.cloud, request.source, std::move(result.rowPointStarts), request.colors, cancelled);
            }
            else
            {
                result.cloudError = published.error();
                result.rowPointStarts.clear();
            }
        }
        else
        {
            result.cloudError = cloud.error();
        }
    }
    result.source = request.source;
    result.direct = request.direct;
    result.generation = request.generation;
    result.conversionRevision = request.conversionRevision;
    result.fence = request.fence;
    return result;
}

DerivedBuildPipeline::DerivedBuildPipeline(Callbacks callbacks, QObject* parent)
    : QObject(parent)
    , m_callbacks(std::move(callbacks))
{
    // One worker keeps at most one derived build running.
    m_pool.setMaxThreadCount(1);
    connect(&m_watcher, &QFutureWatcher<DerivedBuildResult>::finished, this,
            &DerivedBuildPipeline::onBuildFinished);
}

DerivedBuildPipeline::~DerivedBuildPipeline()
{
    // Destruction order: stop flag set, watcher disconnected, pool joined,
    // and nothing delivered afterwards. Pending requests and parked
    // completions drop silently with the members; the owner settles what
    // still matters from its own teardown path before this destructor runs.
    if (m_stop)
    {
        m_stop->store(true, std::memory_order_relaxed);
    }
    disconnect(&m_watcher, nullptr, this, nullptr);
    m_pool.waitForDone();
}

bool DerivedBuildPipeline::submit(DerivedBuildRequest request)
{
    const std::uint64_t generation = ++m_generation;
    request.generation = generation;
    m_submittedGeneration = generation;
    const QPointer<DerivedBuildPipeline> self(this);
    if (m_callbacks.longTask)
    {
        auto longTask = m_callbacks.longTask;
        longTask(true, request.kind);
        if (!self)
        {
            return false;
        }
        if (generation != m_generation)
        {
            refuseOutdated(request);
            return false;
        }
    }
    // A pending build is replaced also when none runs: that is a submit from
    // a callback of onBuildFinished(), before the pending build started.
    if (!supersedePending() && !self)
    {
        return false;
    }
    if (generation != m_generation)
    {
        refuseOutdated(request);
        return false;
    }
    if (m_running)
    {
        m_pending = std::move(request);
        return true;
    }
    startBuild(std::move(request));
    return true;
}

bool DerivedBuildPipeline::supersedePending()
{
    if (!m_pending)
    {
        return true;
    }
    const auto replaced = std::move(*m_pending);
    m_pending.reset();
    const std::uint64_t generation = m_generation;
    const QPointer<DerivedBuildPipeline> self(this);
    if (m_callbacks.discardConversion)
    {
        auto discard = m_callbacks.discardConversion;
        discard(replaced.conversionRevision, DerivedBuildDiscardOutcome::Superseded);
    }
    return self && generation == m_generation;
}

void DerivedBuildPipeline::refuseOutdated(const DerivedBuildRequest& request)
{
    const QPointer<DerivedBuildPipeline> self(this);
    if (m_callbacks.discardConversion)
    {
        auto discard = m_callbacks.discardConversion;
        discard(request.conversionRevision,
                request.generation == m_submittedGeneration ? DerivedBuildDiscardOutcome::Cancelled
                                                            : DerivedBuildDiscardOutcome::Superseded);
        if (!self)
        {
            return;
        }
    }
    // With a build in flight its finish ends the indicator; otherwise nothing would.
    if (!inFlight() && m_callbacks.longTask)
    {
        auto longTask = m_callbacks.longTask;
        longTask(false, request.kind);
    }
}

void DerivedBuildPipeline::cancel()
{
    if (m_running)
    {
        m_cancelled = true;
    }
    if (m_stop)
    {
        m_stop->store(true, std::memory_order_relaxed);
    }
    ++m_generation;
    if (!m_pending)
    {
        return;
    }
    auto discarded = std::move(*m_pending);
    m_pending.reset();
    const QPointer<DerivedBuildPipeline> self(this);
    if (m_callbacks.discardConversion)
    {
        auto discard = m_callbacks.discardConversion;
        discard(discarded.conversionRevision, DerivedBuildDiscardOutcome::Cancelled);
        if (!self)
        {
            return;
        }
    }
    qInfo() << "[GraphicsEngine] outcome=cancelled stage=derived-geometry reason=clear-mode-change-or-shutdown generation="
        << discarded.generation;
}

bool DerivedBuildPipeline::deferWhileHidden()
{
    if (!inFlight())
    {
        return false;
    }
    if (m_running)
    {
        m_cancelled = true;
        if (m_stop)
        {
            m_stop->store(true, std::memory_order_relaxed);
        }
    }
    ++m_generation;
    if (m_pending)
    {
        auto discarded = std::move(*m_pending);
        m_pending.reset();
        const QPointer<DerivedBuildPipeline> self(this);
        if (m_callbacks.discardConversion)
        {
            auto discard = m_callbacks.discardConversion;
            discard(discarded.conversionRevision, DerivedBuildDiscardOutcome::Cancelled);
            if (!self)
            {
                return true;
            }
        }
        qInfo() << "[GraphicsEngine] outcome=cancelled stage=derived-geometry reason=viewer-hidden generation="
            << discarded.generation;
    }
    return true;
}

void DerivedBuildPipeline::parkCompletion(std::function<void()> completion)
{
    m_completions.push_back(std::move(completion));
}

void DerivedBuildPipeline::startBuild(DerivedBuildRequest request)
{
    // Cleared only by onBuildFinished(): QFuture reports "finished" before
    // the queued signal reaches the GUI thread.
    m_running = true;
    m_cancelled = false;
    m_runningKind = request.kind;
    m_stop = std::make_shared<std::atomic<bool>>(false);
    auto stop = m_stop;
    auto build = m_callbacks.build;
    // The worker captures shared source/topology data and its stop flag, never the owner.
    m_watcher.setFuture(QtConcurrent::run(
        &m_pool,
        [request = std::move(request), build, stop]() mutable
        {
            DerivedBuildResult result;
            try
            {
                if (build)
                {
                    result = build(request, *stop);
                }
                else
                {
                    result.workerFailed = true;
                }
            }
            catch (...)
            {
                // A throwing worker (for example bad_alloc while building
                // geometry) must not lose the build: settle its revision
                // once as a failed, empty result instead of never.
                result = DerivedBuildResult{};
                result.workerFailed = true;
            }
            result.kind = request.kind;
            result.source = request.source;
            result.direct = request.direct;
            result.generation = request.generation;
            result.conversionRevision = request.conversionRevision;
            result.fence = request.fence;
            return result;
        }));
}

void DerivedBuildPipeline::onBuildFinished()
{
    const bool cancelledRunning = m_cancelled;
    m_cancelled = false;
    m_running = false;
    m_stop.reset();
    // Move the result out: result() would copy cloud arrays on the GUI thread.
    QFuture<DerivedBuildResult> future = m_watcher.future();
    DerivedBuildResult result = future.isValid() && future.resultCount() > 0
        ? future.takeResult()
        : DerivedBuildResult{};
    const std::uint64_t generation = result.generation;
    const std::uint64_t conversionRevision = result.conversionRevision;
    const DerivedBuildKind kind = result.kind;

    DerivedBuildDelivery delivery;
    {
        const QPointer<DerivedBuildPipeline> self(this);
        if (m_callbacks.deliverFinished)
        {
            auto deliver = m_callbacks.deliverFinished;
            delivery = deliver(DerivedBuildFinished{std::move(result), cancelledRunning});
        }
        if (!self)
        {
            return;
        }
    }

    if (!delivery.settled)
    {
        const QPointer<DerivedBuildPipeline> self(this);
        if (m_callbacks.discardConversion)
        {
            auto discard = m_callbacks.discardConversion;
            discard(conversionRevision,
                    cancelledRunning ? DerivedBuildDiscardOutcome::Cancelled
                                     : DerivedBuildDiscardOutcome::StaleDiscarded);
            if (!self)
            {
                return;
            }
        }
        qInfo() << "[GraphicsEngine] outcome=stale-discarded stage=derived-geometry reason=generation-mode-or-source-changed generation="
            << generation << "currentGeneration=" << m_generation;
    }

    // Every callback may submit or cancel again. A build started that way owns
    // the rest: its finish starts the pending build, ends the indicator and
    // releases the completions.
    const QPointer<DerivedBuildPipeline> self(this);
    bool refresh = delivery.current;
    while (m_pending && !m_running)
    {
        // The request stays pending while the owner decides, so that a submit
        // or cancel from the callback settles it like any other pending one.
        const std::uint64_t pendingGeneration = m_pending->generation;
        DerivedBuildPreparation preparation;
        preparation.forActiveTab = true;
        if (m_callbacks.prepareNext)
        {
            auto prepare = m_callbacks.prepareNext;
            const DerivedBuildFence fence = m_pending->fence;
            preparation = prepare(fence, m_pending->kind);
            if (!self)
            {
                return;
            }
            if (!m_pending || m_pending->generation != pendingGeneration)
            {
                continue;
            }
        }
        auto next = std::move(*m_pending);
        m_pending.reset();
        if (preparation.forActiveTab)
        {
            if (next.kind == DerivedBuildKind::Surface)
            {
                next.topology = std::move(preparation.topology);
            }
            startBuild(std::move(next));
            // A superseded result that the owner still displayed ends the
            // indicator and refreshes the status now: in a continuous stream
            // the pipeline may never become idle.
            if (delivery.current && m_callbacks.longTask)
            {
                auto longTask = m_callbacks.longTask;
                longTask(false, kind);
            }
            if (self && delivery.current && m_callbacks.refreshStatus)
            {
                auto refreshStatus = m_callbacks.refreshStatus;
                refreshStatus();
            }
            return;
        }
        refresh = false;
        if (m_callbacks.discardConversion)
        {
            auto discard = m_callbacks.discardConversion;
            discard(next.conversionRevision, DerivedBuildDiscardOutcome::Cancelled);
            if (!self)
            {
                return;
            }
        }
    }
    if (m_running)
    {
        return;
    }

    if (m_callbacks.longTask)
    {
        auto longTask = m_callbacks.longTask;
        longTask(false, kind);
        if (!self || m_running)
        {
            return;
        }
    }
    releaseCompletions();
    // A completion may start a new build. The result applied above is still what is displayed then,
    // so the status refresh stays valid.
    if (self && refresh && m_callbacks.refreshStatus)
    {
        auto refreshStatus = m_callbacks.refreshStatus;
        refreshStatus();
    }
}

void DerivedBuildPipeline::releaseCompletions()
{
    auto completions = std::move(m_completions);
    m_completions.clear();
    const QPointer<DerivedBuildPipeline> self(this);
    for (auto& completion : completions)
    {
        if (!self)
        {
            return;
        }
        // Routed again by the owner: each completion captures the exact
        // target that is current now. A completion may destroy this
        // pipeline; the guard stops the loop without touching it again.
        completion();
    }
}

} // namespace graphics::presentation
