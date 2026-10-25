#include "engine/backends/NativeTileScheduler.h"

#include "engine/backends/NativeImageConversion.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/color/ColorLayerCatalog.h"

#include <QObject>
#include <QStringList>
#include <QtConcurrent/QtConcurrentRun>

#include <utility>

namespace
{
/** One conversion at a time; the pending slot holds the next. */
constexpr int kNativeTileConcurrentJobs = 1;
/** 0 lets the one tile conversion use the default OpenMP team. */
constexpr int kNativeTileOpenMpThreadLimit = 0;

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
                                         std::function<void()> idle)
    : m_accept(std::move(accept))
    , m_shown(std::move(shown))
    , m_idle(std::move(idle))
{
    m_pool.setMaxThreadCount(kNativeTileConcurrentJobs);
    QObject::connect(&m_watcher, &QFutureWatcher<Result>::finished, context, [this]()
    {
        handleFinished();
    });
}

bool NativeTileScheduler::covers(const Job& job, const Job& candidate, const QRect& visibleRect)
{
    return job.generation == candidate.generation
        && job.request.sourceSerial == candidate.request.sourceSerial
        && ColorLayerCatalog::sameView(job.request.colorView, candidate.request.colorView)
        && job.request.monoSourceBits == candidate.request.monoSourceBits
        && job.request.capturePixelValues == candidate.request.capturePixelValues
        && job.request.sourceRect.contains(visibleRect)
        && sameScale(job.request.sourceRect, job.request.presentationSize,
                     candidate.request.sourceRect, candidate.request.presentationSize);
}

void NativeTileScheduler::request(Request request, const QRect& visibleRect, const bool forceRender)
{
    Job job{std::move(request), m_generation};
    if (!forceRender && m_displayed.has_value() && covers(*m_displayed, job, visibleRect))
    {
        return;
    }
    if (!forceRender && m_pending.has_value() && covers(*m_pending, job, visibleRect))
    {
        return;
    }
    if (m_active)
    {
        m_pending = std::move(job);
        return;
    }
    start(std::move(job));
}

void NativeTileScheduler::invalidate()
{
    ++m_generation;
    m_pending.reset();
}

void NativeTileScheduler::dropPending()
{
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

void NativeTileScheduler::start(Job job)
{
    m_active = true;
    // The worker converts its own copy of the request and never touches this object.
    m_watcher.setFuture(QtConcurrent::run(&m_pool, [job = std::move(job)]() mutable
    {
        Result result;
        result.image = NativeImageConversion::convertNativeTile(
            job.request.source,
            job.request.sourceRect,
            job.request.presentationSize,
            job.request.colorView,
            job.request.monoSourceBits,
            kNativeTileOpenMpThreadLimit);
        if (job.request.capturePixelValues && !result.image.isNull())
        {
            const QRect rect = job.request.sourceRect;
            QStringList values;
            values.reserve(rect.width() * rect.height());
            for (int y = rect.top(); y <= rect.bottom(); ++y)
                for (int x = rect.left(); x <= rect.right(); ++x)
                    values.push_back(ImageHoverSampler::nativePixelValueText(job.request.source, QPoint(x, y)));
            result.pixelValues = [rect, values = std::move(values)](const QPoint& pixel)
            {
                return rect.contains(pixel)
                    ? values[(pixel.y() - rect.top()) * rect.width() + pixel.x() - rect.left()]
                    : QString();
            };
        }
        // The result keeps no reference to the source frame's storage.
        job.request.source = {};
        result.job = std::move(job);
        return result;
    }));
}

void NativeTileScheduler::handleFinished()
{
    Result result = m_watcher.result();
    if (result.job.generation == m_generation
        && !result.image.isNull()
        && m_accept(result.image, result.job.request.sourceRect, std::move(result.pixelValues)))
    {
        m_displayed = std::move(result.job);
        m_shown();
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
