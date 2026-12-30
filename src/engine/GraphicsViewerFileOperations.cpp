#include "engine/GraphicsViewerFileOperations.h"

#include "engine/GraphicsFileDialog.h"
#include "engine/GraphicsMessageBox.h"
#include "engine/GraphicsViewerFileService.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/io/GraphicsSaveSnapshot.h"

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QPointer>
#include <QtConcurrent>
#include <QWidget>

#include <cmath>
#include <exception>
#include <new>
#include <utility>

namespace
{
struct FileLoadResult
{
    GraphicsSceneFileLoadResult scene;
};

GraphicsSceneFileLoadResult openFailure(const QString& diagnostic)
{
    GraphicsSceneFileLoadResult result;
    result.error = GraphicsSceneFileError::DecodeFailed;
    result.diagnostic = diagnostic;
    return result;
}

/**
 * @brief Result summary shown beside the saved destination; empty when no size is known.
 * @details Scene formats (`.gfd`, `.ply`, `.vtp`, `.vts`, `.vti`) write the scene or
 *          selected resources, not `snapshot.image` (which is the 2D source image and is
 *          never captured in a 3D mode), so its megapixels say nothing about the written file.
 */
QString saveResultSummary(const GraphicsSaveSnapshot& snapshot, const QString& filePath)
{
    const QFileInfo destination(filePath);
    const QString format = destination.suffix().toUpper();
    if (format.isEmpty())
    {
        return {};
    }
    if (!GraphicsImageFileWriter::isSupportedExtension(destination.suffix()))
    {
        return format;
    }
    const QSize size = snapshot.image.size();
    if (!size.isValid() || size.isEmpty())
    {
        return format;
    }
    const double megapixels = double(size.width()) * double(size.height()) / 1000000.0;
    if (megapixels < 1.0)
    {
        return format;
    }
    return QStringLiteral("%1 · %2 MP").arg(format).arg(static_cast<qint64>(std::llround(megapixels)));
}
}

GraphicsViewerFileOperations::GraphicsViewerFileOperations(const GraphicsViewerFileService* const files,
                                                           GraphicsFrameContext context, Callbacks callbacks,
                                                           QWidget& dialogParent)
    : m_files(files)
    , m_context(std::move(context))
    , m_callbacks(std::move(callbacks))
    , m_dialogParent(dialogParent)
    , m_saveCoordinator(files, nullptr)
{
    connect(&m_saveCoordinator, &GraphicsSaveCoordinator::finished, this, &GraphicsViewerFileOperations::finishSave);
}

void GraphicsViewerFileOperations::open(const QString& filePath, const bool offerRangeProjection)
{
    if (!m_files)
    {
        qWarning() << "GraphicsEngine Viewer file operations are not available in this build.";
        return;
    }
    if (!m_files->supportsInput(filePath))
    {
        // The scene is untouched: an unsupported selection never clears anything.
        qWarning() << "GraphicsEngine cannot load the selected file format." << filePath;
        return;
    }
    // A newer Open obsoletes every older decode. At most one decode runs and at
    // most one replaceable request waits; the committed scene stays visible meanwhile.
    const std::uint64_t serial = obsoleteOpens();
    if (m_decoding)
    {
        m_pendingOpen = PendingOpen{filePath, offerRangeProjection, serial};
        return;
    }
    beginDecode(filePath, offerRangeProjection);
}

void GraphicsViewerFileOperations::openFromDialog()
{
    if (!m_files) return;
    const auto patterns = m_files->openPatterns();
    const QString supportedPatterns = patterns.supported.join(QLatin1Char(' '));
    const QString imagePatterns = patterns.images.join(QLatin1Char(' '));
    const QString scenePatterns = patterns.scenes.join(QLatin1Char(' '));
    // The dialog runs a nested event loop in which the viewer can be closed.
    const QPointer<GraphicsViewerFileOperations> self(this);
    const QString fileName = GraphicsEngineFileDialog::openFileName(
        &m_dialogParent,
        tr("Load a file"),
        QDir::currentPath(),
        tr("Supported (%1);;Image (%2);;Scene and range (%3)").arg(supportedPatterns, imagePatterns, scenePatterns));
    if (!self || fileName.isEmpty()) return;
    open(fileName, true);
}

void GraphicsViewerFileOperations::beginDecode(const QString& filePath, const bool offerRangeProjection)
{
    m_decoding = true;
    const std::uint64_t openSerial = m_openSerial;
    const QPointer<GraphicsViewerFileOperations> self(this);
    m_callbacks.beginLoading();
    if (!self) return;
    auto* watcher = new QFutureWatcher<FileLoadResult>(this);
    connect(watcher, &QFutureWatcher<FileLoadResult>::finished, this,
            [this, watcher, openSerial, offerRangeProjection]()
    {
        FileLoadResult result;
        try
        {
            result = watcher->result();
        }
        catch (...)
        {
            result.scene = openFailure(QStringLiteral("The file could not be opened."));
        }
        watcher->deleteLater();
        const QPointer<GraphicsViewerFileOperations> self(this);
        // True while this Open's loading indicator has not been handed to its terminal event.
        bool indicatorOpen = true;
        if (openSerial != m_openSerial)
        {
            qInfo() << "GraphicsEngine discarded an Open that a newer request or a clear obsoleted.";
        }
        else if (!result.scene.succeeded())
        {
            qWarning() << "GraphicsEngine failed to load the selected file; the current scene is kept."
                       << result.scene.diagnostic;
        }
        else
        {
            indicatorOpen = !m_callbacks.submitScene(std::move(result.scene), offerRangeProjection);
        }
        if (!self) return;
        if (indicatorOpen) m_callbacks.endLoading();
        if (!self) return;
        // Until here an Open requested by a callback above waits, and replaces an older waiting one.
        m_decoding = false;
        const std::optional<PendingOpen> next = std::exchange(m_pendingOpen, std::nullopt);
        if (next.has_value() && next->serial == m_openSerial)
        {
            beginDecode(next->path, next->offerRangeProjection);
        }
    });
    watcher->setFuture(QtConcurrent::run([filePath, load = m_files->load, context = m_context]() mutable
    {
        // Classified here: QFuture replaces the type of an exception that leaves the worker.
        try
        {
            return FileLoadResult{load(filePath, context)};
        }
        catch (const std::bad_alloc&)
        {
            return FileLoadResult{openFailure(QStringLiteral("Not enough memory to open the file."))};
        }
        catch (const std::exception& exception)
        {
            return FileLoadResult{openFailure(
                QStringLiteral("The file could not be opened: %1").arg(QString::fromUtf8(exception.what())))};
        }
    }));
}

void GraphicsViewerFileOperations::save(const bool currentImageOnly)
{
    // Do not capture a snapshot or open the Save dialog just to discover that
    // the single coordinator slot is occupied. A reentrant submission between
    // this check and submit() is still rejected by the coordinator below.
    if (!m_files || m_saveCoordinator.isBusy()) return;

    GraphicsSaveProfiler::Session saveProfile(currentImageOnly
        ? QStringLiteral("GraphicsEngine::saveCurrentImage")
        : QStringLiteral("GraphicsEngine::saveCurrentData"));
    GraphicsSaveSnapshot snapshot = m_callbacks.captureSave(currentImageOnly);
    if (!snapshot.captureError.isEmpty())
    {
        qWarning().noquote() << QStringLiteral("[GraphicsEngine] Save failed to capture data: %1").arg(snapshot.captureError);
        m_callbacks.showSaveError(tr("Save failed: %1").arg(snapshot.captureError));
        return;
    }
    if (!snapshot.hasFrame() && !snapshot.image.isValid()) return;

    GraphicsSaveFormatPlan::Prepared prepared;
    {
        GraphicsSaveProfiler::StageTimer stage("prepare.plan");
        prepared = currentImageOnly
            ? m_files->prepareSave(
                  GraphicsDisplayMode::Image2D, GraphicsSaveFormatPlan::Action::CurrentImage, snapshot)
            : m_files->prepareSave(
                  m_callbacks.displayMode(), GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
    }

    QString selectedFilter;
    QString selectedPath;
    // The dialog runs a nested event loop in which the viewer can be closed;
    // the captured snapshot is then dropped without touching the engine.
    const QPointer<GraphicsViewerFileOperations> self(this);
    {
        GraphicsSaveProfiler::StageTimer stage("dialog");
        selectedPath = GraphicsEngineFileDialog::saveFileName(
            &m_dialogParent,
            currentImageOnly ? tr("Save current image") : tr("Save data"),
            QDir::current().filePath(QStringLiteral("untitled.%1").arg(prepared.defaultExtension)),
            prepared.filters.join(QStringLiteral(";;")),
            &selectedFilter);
    }
    if (!self || selectedPath.isEmpty()) return;
    // The dialog asked only about the name as typed; the added suffix can name another existing file.
    const QString destination = GraphicsSaveFormatPlan::resolvedDestination(prepared, selectedPath, selectedFilter);
    if (destination != selectedPath && QFileInfo(destination).isFile())
    {
        const bool replace = GraphicsEngineMessageBox::confirmReplace(&m_dialogParent, destination);
        if (!self || !replace) return;
    }
    saveProfile.setDestination(destination);
    const QString resultSummary = saveResultSummary(snapshot, destination);

    GraphicsSaveFormatPlan::Request request;
    request.plan = std::move(prepared);
    request.snapshot = std::move(snapshot);
    request.destination = destination;
    request.selectedFilter = selectedFilter;

    GraphicsSaveCoordinator::Submission submission;
    {
        GraphicsSaveProfiler::StageTimer stage("write.submit");
        submission = m_saveCoordinator.submit(std::move(request));
    }
    // The UI cannot start a second save; a programmatic re-entry simply returns.
    if (submission.status != GraphicsSaveCoordinator::SubmitStatus::Accepted) return;
    // A save is not a long task: the viewer stays interactive, and the
    // snapshot is immutable, so clearing or replacing the frame from here
    // on does not change what the worker writes.
    m_saveResultSummary = resultSummary;
    m_saveDestination = destination;
    m_saveProgressText = tr("Saving %1…").arg(QFileInfo(destination).fileName());
    m_callbacks.saveStarted(submission.jobId, destination);
}

void GraphicsViewerFileOperations::finishSave(const quint64 jobId, const QString& filePath, const bool success,
                                              const QString& error)
{
    // Report the result before presenting it. A saveFinished consumer may close
    // the viewer, so this object is not used after the callback.
    const QPointer<GraphicsViewerFileOperations> self(this);
    m_saveProgressText.clear();
    const QString summary = std::exchange(m_saveResultSummary, {});
    // Validation failures finish without a published path; the message and log
    // still name the destination the user chose in the dialog.
    const QString chosen = std::exchange(m_saveDestination, {});
    const QString destination = filePath.isEmpty() ? chosen : filePath;
    if (success)
    {
        qInfo().noquote() << QStringLiteral("[GraphicsEngine] Data saved: %1%2")
            .arg(destination, summary.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(summary));
    }
    else
    {
        qWarning().noquote() << QStringLiteral("[GraphicsEngine] Save failed: %1 (%2)")
            .arg(destination, error);
    }
    m_callbacks.saveFinished(jobId, filePath, success, error);
    if (!self || success) return;
    GraphicsEngineMessageBox::saveFailed(&m_dialogParent, destination, error);
    if (!self) return;
    // Keep a short error marker in the viewport bubble after the dialog.
    m_callbacks.showSaveError(tr("Save failed: %1").arg(QFileInfo(destination).fileName()));
}
