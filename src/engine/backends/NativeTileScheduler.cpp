#include "engine/backends/NativeTileScheduler.h"

#include "engine/backends/NativeImageConversion.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/color/ColorLayerCatalog.h"

#include <QDebug>
#include <QObject>
#include <QStringList>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

namespace
{
/** One conversion at a time; the pending slot holds the next. */
constexpr int kNativeTileConcurrentJobs = 1;
/** 0 lets the one tile conversion use the worker pool without a thread limit. */
constexpr int kNativeTileThreadLimit = 0;

[[nodiscard]] bool sameScale(const QRect& leftRect, const QSize& leftSize,
                             const QRect& rightRect, const QSize& rightSize)
{
    return static_cast<qint64>(leftSize.width()) * rightRect.width()
            == static_cast<qint64>(rightSize.width()) * leftRect.width()
        && static_cast<qint64>(leftSize.height()) * rightRect.height()
            == static_cast<qint64>(rightSize.height()) * leftRect.height();
}
}

NativeTileScheduler::NativeTileScheduler(QObject* context,
                                         AcceptTile accept,
                                         std::function<void()> shown,
                                         std::function<void()> idle,
                                         std::function<void(const RangeImageDisplayOptions&)> rangeMapped,
                                         std::function<std::uint64_t()> currentSourceSerial)
    : m_accept(std::move(accept))
    , m_shown(std::move(shown))
    , m_idle(std::move(idle))
    , m_rangeMapped(std::move(rangeMapped))
    , m_currentSourceSerial(std::move(currentSourceSerial))
{
    m_pool.setMaxThreadCount(kNativeTileConcurrentJobs);
    QObject::connect(&m_watcher, &QFutureWatcher<Result>::finished, context, [this]()
    {
        handleFinished();
    });
}

NativeTileScheduler::~NativeTileScheduler()
{
    if (m_activeCancellation) m_activeCancellation->store(true, std::memory_order_relaxed);
}

bool NativeTileScheduler::covers(const Job& job, const Job& candidate, const QRect& visibleRect)
{
    return job.generation == candidate.generation
        && job.request.sourceSerial == candidate.request.sourceSerial
        && job.request.rangeChannel == candidate.request.rangeChannel
        && job.request.rangeEpoch == candidate.request.rangeEpoch
        && job.request.rangeOptions == candidate.request.rangeOptions
        && job.request.lengthUnit == candidate.request.lengthUnit
        && ColorLayerCatalog::sameView(job.request.colorView, candidate.request.colorView)
        && job.request.plan.monoSourceBits == candidate.request.plan.monoSourceBits
        && job.request.capturePixelValues == candidate.request.capturePixelValues
        && job.request.sourceRect.contains(visibleRect)
        && sameScale(job.request.sourceRect, job.request.presentationSize,
                     candidate.request.sourceRect, candidate.request.presentationSize);
}

bool NativeTileScheduler::request(Request request, const QRect& visibleRect, const bool forceRender)
{
    Job job{std::move(request), m_generation};
    if (!forceRender && m_displayed.has_value() && covers(*m_displayed, job, visibleRect))
    {
        return false;
    }
    if (!forceRender && m_pending.has_value() && covers(*m_pending, job, visibleRect))
    {
        return false;
    }
    if (m_active)
    {
        if (m_pending.has_value() && m_dropRevision)
        {
            m_dropRevision(m_pending->request.conversionRevision, DropReason::Superseded);
        }
        m_pending = std::move(job);
        return true;
    }
    start(std::move(job));
    return true;
}

void NativeTileScheduler::invalidate(const DropReason reason)
{
    if (m_activeCancellation) m_activeCancellation->store(true, std::memory_order_relaxed);
    ++m_generation;
    m_invalidationReason = reason;
    if (m_pending.has_value() && m_dropRevision)
    {
        m_dropRevision(m_pending->request.conversionRevision, reason);
    }
    m_pending.reset();
}

void NativeTileScheduler::dropPending(const DropReason reason)
{
    if (m_pending.has_value() && m_dropRevision)
    {
        m_dropRevision(m_pending->request.conversionRevision, reason);
    }
    m_pending.reset();
}

void NativeTileScheduler::forgetDisplayed()
{
    m_displayed.reset();
}

bool NativeTileScheduler::busy() const
{
    return m_active || m_pending.has_value();
}

QRect NativeTileScheduler::displayedRect() const noexcept
{
    return m_displayed.has_value() ? m_displayed->request.sourceRect : QRect();
}

std::optional<std::uint64_t> NativeTileScheduler::displayedSourceSerial() const noexcept
{
    return m_displayed ? std::optional<std::uint64_t>(m_displayed->request.sourceSerial) : std::nullopt;
}

void NativeTileScheduler::setDiagnosticsEnabled(const bool enabled)
{
    if (m_diagnostics->enabled.exchange(enabled, std::memory_order_acq_rel) == enabled)
    {
        return;
    }
    if (enabled)
    {
        std::lock_guard<std::mutex> lock(m_diagnostics->mutex);
        m_diagnostics->conversion = {};
    }
}

GraphicsDiagnosticTiming NativeTileScheduler::diagnosticConversionTiming() const
{
    std::lock_guard<std::mutex> lock(m_diagnostics->mutex);
    return m_diagnostics->conversion;
}

void NativeTileScheduler::start(Job job)
{
    m_active = true;
    // The worker converts its own copy of the request and never touches this object.
    auto diagnostics = m_diagnostics;
    auto rangeState = m_rangeState;
    m_activeCancellation = std::make_shared<std::atomic<bool>>(false);
    auto cancellation = m_activeCancellation;
    m_watcher.setFuture(QtConcurrent::run(&m_pool, [job = std::move(job), diagnostics, rangeState, cancellation,
                                                 beforeConversion = m_beforeConversionForTest]() mutable
    {
        Result result;
        // A failed conversion returns a null image, so the job still settles:
        // its revision is dropped and the pending request starts.
        try
        {
            if (beforeConversion) beforeConversion();
            const auto conversionStarted = std::chrono::steady_clock::now();
            const GraphicsImageReader image(job.request.source);
            if (job.request.plan.decoder == ImageDisplayPlan::Decoder::Range)
            {
                result.convertedRange = true;
                if (rangeState->epoch != job.request.rangeEpoch)
                {
                    rangeState->converter.resetPinnedRange();
                    rangeState->epoch = job.request.rangeEpoch;
                }
                result.image = rangeState->converter.convert(job.request.rangeSource,
                    job.request.rangeChannel, job.request.rangeOptions, job.request.sourceRect,
                    job.request.presentationSize, job.request.sourceSerial, cancellation.get());
                result.rangeOptions = rangeState->converter.resolvedOptions();
                ImageDisplayTransform transform;
                transform.setSourceImage(result.image, job.request.plan);
                result.image = transform.displayImage();
            }
            else result.image = NativeImageConversion::convertNativeTile(
                image,
                job.request.plan,
                job.request.sourceRect,
                job.request.presentationSize,
                job.request.colorView,
                kNativeTileThreadLimit);
            const auto conversionFinished = std::chrono::steady_clock::now();
            if (diagnostics->enabled.load(std::memory_order_acquire))
            {
                const auto us = static_cast<quint64>(std::max<std::int64_t>(0,
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        conversionFinished - conversionStarted).count()));
                std::lock_guard<std::mutex> lock(diagnostics->mutex);
                diagnostics->conversion.add(us);
            }
            if (job.request.capturePixelValues && !result.image.isNull())
            {
                const QRect rect = job.request.sourceRect;
                const auto coverage = ImageHoverSampler::rasterCoverageView(job.request.rasterCoverage);
                const bool showsRange = job.request.plan.hover == ImageDisplayPlan::Hover::Range;
                const auto range = showsRange && job.request.rangeSource
                    ? GraphicsRangeReader(job.request.rangeSource) : GraphicsRangeReader();
                const GraphicsImageReader original(job.request.original);
                QStringList values;
                values.reserve(rect.width() * rect.height());
                for (int y = rect.top(); y <= rect.bottom(); ++y)
                    for (int x = rect.left(); x <= rect.right(); ++x)
                        values.push_back(showsRange
                            ? ImageHoverSampler::rangePixelValueText(range,
                                job.request.rangeChannel, job.request.lengthUnit, QPoint(x, y))
                            : ImageHoverSampler::nativePixelValueText(original, job.request.plan,
                                QPoint(x, y), coverage));
                result.pixelValues = [rect, values = std::move(values)](const QPoint& pixel)
                {
                    return rect.contains(pixel)
                        ? values[(pixel.y() - rect.top()) * rect.width() + pixel.x() - rect.left()]
                        : QString();
                };
            }
        }
        catch (const std::exception& exception)
        {
            qWarning() << "GraphicsEngine could not convert an image tile:" << exception.what();
            result.image = {};
            result.pixelValues = {};
        }
        catch (...)
        {
            qWarning() << "GraphicsEngine could not convert an image tile.";
            result.image = {};
            result.pixelValues = {};
        }
        // The result keeps no reference to the source frame's storage.
        job.request.source = {};
        job.request.original = {};
        job.request.rangeSource.reset();
        result.rasterCoverage = std::move(job.request.rasterCoverage);
        result.job = std::move(job);
        return result;
    }));
}

void NativeTileScheduler::handleFinished()
{
    Result result = m_watcher.result();
    const bool generationMatch = result.job.generation == m_generation;
    const bool sourceMatch =
        !m_currentSourceSerial || result.job.request.sourceSerial == m_currentSourceSerial();
    const bool current = generationMatch && sourceMatch;
    // FirstFrame observation belongs to the source, even if a pan has made
    // this tile too small to show. Export must keep the same observed range.
    if (result.convertedRange && current && !result.image.isNull() && m_rangeMapped)
        m_rangeMapped(result.rangeOptions);
    bool accepted = false;
    if (current && !result.image.isNull())
    {
        m_acceptingRevision = result.job.request.conversionRevision;
        m_acceptingRasterCoverage = std::move(result.rasterCoverage);
        accepted = m_accept(
            result.image, result.job.request.sourceRect, std::move(result.pixelValues));
        m_acceptingRasterCoverage.reset();
        m_acceptingRevision = 0;
    }
    if (accepted)
    {
        m_displayed = std::move(result.job);
        m_shown();
    }
    else if (m_dropRevision)
    {
        DropReason reason = DropReason::StaleDiscarded;
        if (!sourceMatch)
        {
            reason = DropReason::Superseded;
        }
        else if (!generationMatch)
        {
            reason = m_invalidationReason;
        }
        m_dropRevision(result.job.request.conversionRevision, reason);
    }

    // Requests made by accept/shown callbacks belong in the pending slot;
    // replacing the watched future inside those callbacks loses completion order.
    m_active = false;
    if (m_pending.has_value())
    {
        Job next = std::move(*m_pending);
        m_pending.reset();
        start(std::move(next));
    }
    else
    {
        m_idle();
    }
}
