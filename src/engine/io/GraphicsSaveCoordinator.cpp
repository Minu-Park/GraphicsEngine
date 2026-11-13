#include "GraphicsSaveCoordinator.h"

#include "GraphicsSaveProfiler.h"

#include <QCoreApplication>
#include <QDebug>
#include <QFutureWatcher>
#include <QtConcurrent>

#include <exception>
#include <utility>

GraphicsSaveCoordinator::GraphicsSaveCoordinator(QObject* parent)
    : QObject(parent)
{
    // One save at a time: encoding dominates a large export and must not
    // compete with a second save or multiply peak conversion memory.
    m_pool.setMaxThreadCount(1);
    m_pool.setExpiryTimeout(-1);
}

GraphicsSaveCoordinator::~GraphicsSaveCoordinator()
{
    shutdown();
}

GraphicsSaveCoordinator::Submission GraphicsSaveCoordinator::submit(
    GraphicsSaveFormatPlan::Request request)
{
    if (m_shuttingDown.load(std::memory_order_acquire))
    {
        return {0, SubmitStatus::ShuttingDown};
    }

    bool expected = false;
    if (!m_busy.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return {0, SubmitStatus::Busy};
    }

    const quint64 jobId = m_nextJobId.fetch_add(1, std::memory_order_relaxed) + 1U;
    auto owned = std::make_shared<const GraphicsSaveFormatPlan::Request>(std::move(request));
    m_activeRequest = owned;

    auto* watcher = new QFutureWatcher<GraphicsFileSaveResult>(this);
    connect(watcher, &QFutureWatcher<GraphicsFileSaveResult>::finished, this,
        [this, watcher, jobId]()
        {
            GraphicsFileSaveResult result;
            try
            {
                result = watcher->result();
            }
            catch (const std::exception& exception)
            {
                qWarning() << "Graphics save completion failed:" << exception.what();
                result.error = QCoreApplication::translate(
                    "GraphicsEngine", "The save operation failed unexpectedly.");
            }
            catch (...)
            {
                result.error = QCoreApplication::translate(
                    "GraphicsEngine", "The save operation failed unexpectedly.");
            }
            watcher->deleteLater();
            // Release shared source owners on the submitting thread before
            // notifying consumers that the job has finished.
            m_activeRequest.reset();
            m_busy.store(false, std::memory_order_release);
            if (m_shuttingDown.load(std::memory_order_acquire))
            {
                return;
            }
            emit finished(jobId, result.filePath, result.success, result.error);
        });

    watcher->setFuture(QtConcurrent::run(&m_pool, [owned]()
    {
        GraphicsSaveProfiler::Session session(
            QStringLiteral("GraphicsSaveCoordinator::execute"), owned->destination);
        try
        {
            return GraphicsSaveFormatPlan::execute(*owned);
        }
        catch (const std::exception& exception)
        {
            qWarning() << "Graphics save worker failed:" << exception.what();
        }
        catch (...)
        {
            qWarning() << "Graphics save worker failed with an unknown exception.";
        }
        GraphicsFileSaveResult result;
        result.error = QCoreApplication::translate(
            "GraphicsEngine", "The save operation failed unexpectedly.");
        return result;
    }));

    return {jobId, SubmitStatus::Accepted};
}

bool GraphicsSaveCoordinator::isBusy() const noexcept
{
    return m_busy.load(std::memory_order_acquire);
}

void GraphicsSaveCoordinator::shutdown()
{
    m_shuttingDown.store(true, std::memory_order_release);
    m_pool.waitForDone();
    m_activeRequest.reset();
    m_busy.store(false, std::memory_order_release);
}
