#pragma once

/**
 * @file GraphicsViewerFileOperations.h
 * @brief GUI-thread owner of the Open and Save operations of one GraphicsViewer.
 *
 * Open: at most one file decodes on a worker and at most one newer request waits.
 * A newer Open, or a scene reset, makes an older decode obsolete. Save: at most one
 * accepted request runs; its data is captured before the dialog opens.
 *
 * The class is internal. It knows files, dialogs and the two workers, but no sources,
 * tabs or presentation work: the owner commits a decoded scene and captures the data to
 * save through the callbacks fixed at construction.
 *
 * Dialogs and callbacks can destroy the owner, and with it this object.
 */

#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsViewerTypes.h"
#include "engine/io/GraphicsSaveCoordinator.h"

#include <QObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <optional>

class QWidget;
struct GraphicsSaveSnapshot;
struct GraphicsSceneFileLoadResult;
struct GraphicsViewerFileService;

class GraphicsViewerFileOperations final : public QObject
{
    Q_OBJECT

public:
    /** Callbacks into the owning viewer, fixed at construction. */
    struct Callbacks
    {
        /** A decode starts or ends its loading indicator. */
        std::function<void()> beginLoading;
        std::function<void()> endLoading;
        /** Submits a decoded scene; true when the scene's terminal event ends the loading indicator. */
        std::function<bool(GraphicsSceneFileLoadResult&& scene, bool offerRangeProjection)> submitScene;
        /** Captures the data to save, before the dialog opens. */
        std::function<GraphicsSaveSnapshot(bool currentImageOnly)> captureSave;
        std::function<GraphicsDisplayMode()> displayMode;
        /** Reports an accepted save and its result. */
        std::function<void(quint64 jobId, const QString& filePath)> saveStarted;
        std::function<void(quint64 jobId, const QString& filePath, bool success, const QString& error)> saveFinished;
        /** Shows a short marker after the failure dialog closed. */
        std::function<void(const QString& message)> showSaveError;
    };

    /** Without a file service every operation is refused. `dialogParent` owns this object. */
    GraphicsViewerFileOperations(const GraphicsViewerFileService* files, GraphicsFrameContext context,
                                 Callbacks callbacks, QWidget& dialogParent);

    GraphicsViewerFileOperations(const GraphicsViewerFileOperations&) = delete;
    GraphicsViewerFileOperations& operator=(const GraphicsViewerFileOperations&) = delete;
    GraphicsViewerFileOperations(GraphicsViewerFileOperations&&) = delete;
    GraphicsViewerFileOperations& operator=(GraphicsViewerFileOperations&&) = delete;

    [[nodiscard]] bool isAvailable() const noexcept { return m_files != nullptr; }

    /** Opens one file; an unsupported one is refused without touching the scene. */
    void open(const QString& filePath, bool offerRangeProjection);
    /** Lets the user choose the file, and offers a range projection for its geometry. */
    void openFromDialog();
    [[nodiscard]] bool isDecoding() const noexcept { return m_decoding; }

    /**
     * Serial of the newest Open or scene reset. An Open requested under an older serial is discarded.
     * A document commit resets the scene as its own step: it restores the serial it started with, so
     * that an Open requested meanwhile stays the newest one.
     */
    [[nodiscard]] std::uint64_t openSerial() const noexcept { return m_openSerial; }
    std::uint64_t obsoleteOpens() noexcept { return ++m_openSerial; }
    void restoreOpenSerial(const std::uint64_t serial) noexcept { m_openSerial = serial; }

    /** Saves the scene or view, or only the current image, through the save dialog. */
    void save(bool currentImageOnly);
    [[nodiscard]] bool isSaving() const noexcept { return m_saveCoordinator.isBusy(); }
    /** Progress text of the accepted save, or empty. */
    [[nodiscard]] const QString& saveProgressText() const noexcept { return m_saveProgressText; }
    /** Refuses new saves and waits until the accepted one has written its file; delivers no completion. */
    void shutdown() { m_saveCoordinator.shutdown(); }

private:
    struct PendingOpen
    {
        QString path;
        bool offerRangeProjection = false;
        /** Serial of this request; a clear or a newer request obsoletes it while it waits. */
        std::uint64_t serial = 0;
    };

    void beginDecode(const QString& filePath, bool offerRangeProjection);
    void finishSave(quint64 jobId, const QString& filePath, bool success, const QString& error);

    const GraphicsViewerFileService* const m_files;
    GraphicsFrameContext m_context;
    Callbacks m_callbacks;
    QWidget& m_dialogParent;
    std::uint64_t m_openSerial = 0;
    std::optional<PendingOpen> m_pendingOpen;
    bool m_decoding = false;
    QString m_saveResultSummary;
    QString m_saveDestination;
    QString m_saveProgressText;
    GraphicsSaveCoordinator m_saveCoordinator;
};
