#pragma once

/**
 * @file GraphicsSaveCoordinator.h
 * @brief Runs one immutable save request at a time on a dedicated worker.
 */

#include "GraphicsEngineExport.h"
#include "engine/io/GraphicsSaveFormatPlan.h"

#include <QObject>
#include <QString>
#include <QThreadPool>

#include <atomic>
#include <memory>

struct GraphicsViewerFileService;

/**
 * @brief Single-job admission and completion for file saves.
 *
 * @details The GUI thread captures the immutable request, submits it here, and
 *          returns to its event loop. One dedicated worker executes
 *          `GraphicsSaveFormatPlan::execute`, including rendered conversion,
 *          format encoding and staged file publication. The coordinator keeps
 *          the accepted request alive on the submitting thread until completion,
 *          so shared source owners are released on that thread.
 *
 *          A second submission is rejected with `Busy` until the current job's
 *          completion has been delivered. Destruction and `shutdown()` reject
 *          new work and wait for the current job, so no worker touches a
 *          destroyed consumer.
 */
class GRAPHICSENGINE_EXPORT GraphicsSaveCoordinator final : public QObject
{
    Q_OBJECT

public:
    /** Outcome of one submission attempt. */
    enum class SubmitStatus
    {
        Accepted,
        Busy,
        ShuttingDown,
        Unavailable
    };

    struct Submission
    {
        quint64 jobId = 0;
        SubmitStatus status = SubmitStatus::ShuttingDown;
    };

    explicit GraphicsSaveCoordinator(QObject* parent = nullptr);
    GraphicsSaveCoordinator(const GraphicsViewerFileService* files, QObject* parent);
    ~GraphicsSaveCoordinator() override;

    GraphicsSaveCoordinator(const GraphicsSaveCoordinator&) = delete;
    GraphicsSaveCoordinator& operator=(const GraphicsSaveCoordinator&) = delete;

    /**
     * @brief Accepts one immutable request for asynchronous execution.
     * @param request Complete prepared request; ownership moves to the coordinator.
     * @return `Accepted` with a job id, `Busy` while another job is active,
     *         `Unavailable` without a provider, or `ShuttingDown` after `shutdown()`.
     * @note Call on the coordinator's thread; only that thread admits work and
     *       delivers completion.
     */
    Submission submit(GraphicsSaveFormatPlan::Request request);

    /** Reports whether an accepted job has not delivered its completion yet. */
    [[nodiscard]] bool isBusy() const noexcept;

    /**
     * @brief Rejects new work and waits for the active job.
     * @note Blocks the calling thread until the worker finishes. Call on the
     *       coordinator's owning thread before destroying the consumer.
     */
    void shutdown();

signals:
    /** Delivered on the coordinator's thread after the worker finishes. */
    void finished(quint64 jobId, const QString& filePath, bool success, const QString& error);

private:
    const GraphicsViewerFileService* const m_files;
    QThreadPool m_pool;
    std::atomic_bool m_busy{false};
    std::atomic_bool m_shuttingDown{false};
    std::atomic<quint64> m_nextJobId{0};
    // Retained on the submitting thread so source owners release here rather
    // than on the save worker after a live frame has already been replaced.
    std::shared_ptr<const GraphicsSaveFormatPlan::Request> m_activeRequest;
};
