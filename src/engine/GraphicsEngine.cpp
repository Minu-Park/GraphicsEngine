#include "GraphicsEngine.h"

#include "engine/backends/MultiSourceImageBackend.h"
#include "engine/backends/VtkViewBackend.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/color/ColorLayerCatalog.h"
#include "engine/analysis/AnalysisCompatibilityAdapter.h"
#include "engine/analysis/AnalysisDataBuilder.h"
#include "engine/analysis/AnalysisPanelManager.h"
#include "engine/io/GraphicsInputFileLoader.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/GraphicsFileDialog.h"
#include "engine/GraphicsMessageBox.h"
#include "engine/range/RangeFramePointCloudBuilder.h"
#include "engine/settings/GraphicsSettingsPanel.h"
#include "graphics/image/ImageViewWidget.h"
#include "graphics/plot/PlotViewWidget.h"

#include <QCoreApplication>
#include <QDir>
#include <QDebug>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMetaObject>
#include <QPalette>
#include <QStackedLayout>
#include <QStringList>
#include <QSplitter>
#include <QStatusBar>
#include <QSurfaceFormat>
#include <QThread>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <QVTKOpenGLNativeWidget.h>
#include <QtConcurrent>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

struct GraphicsPresentationWaiter
{
    std::mutex mutex;
    std::condition_variable condition;
    bool completed = false;
    bool presented = false;

    void complete(const bool success)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (completed)
            {
                return;
            }
            completed = true;
            presented = success;
        }
        condition.notify_one();
    }

    bool wait()
    {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [this]() { return completed; });
        return presented;
    }
};

namespace
{
constexpr QEvent::Type kLatestPresentationEventType =
    static_cast<QEvent::Type>(QEvent::User + 10);
constexpr QEvent::Type kStrictPresentationEventType =
    static_cast<QEvent::Type>(QEvent::User + 11);
constexpr QEvent::Type kOrderedPresentationEventType =
    static_cast<QEvent::Type>(QEvent::User + 12);
constexpr std::size_t kOrderedPresentationCapacity = 1;

class LatestPresentationEvent final : public QEvent
{
public:
    explicit LatestPresentationEvent(const std::uint64_t generation)
        : QEvent(kLatestPresentationEventType),
          generation(generation) {}

    std::uint64_t generation = 0;
};

class StrictPresentationEvent final : public QEvent
{
public:
    StrictPresentationEvent(
        GraphicsPresentationFrame&& frame,
        std::shared_ptr<GraphicsPresentationWaiter> waiter)
        : QEvent(kStrictPresentationEventType),
          frame(std::move(frame)),
          waiter(std::move(waiter)) {}

    ~StrictPresentationEvent() override
    {
        if (waiter)
        {
            waiter->complete(false);
        }
    }

    GraphicsPresentationFrame frame;
    std::shared_ptr<GraphicsPresentationWaiter> waiter;
};

class OrderedPresentationEvent final : public QEvent
{
public:
    OrderedPresentationEvent()
        : QEvent(kOrderedPresentationEventType) {}
};

enum class FileLoadKind
{
    None,
    Image,
    GocatorCsv,
    RangeScene,
    PG3D
};

struct FileLoadResult
{
    FileLoadKind kind = FileLoadKind::None;
    QImage image;
    std::optional<RangeFrame> rangeFrame;
    GraphicsSceneFileLoadResult sceneResult;
};

[[nodiscard]] bool hasValidImage(const GraphicsSceneState& sceneData) noexcept
{
    return (sceneData.image.has_value() && !sceneData.image->isNull())
        || (sceneData.nativeImage.has_value() && sceneData.nativeImage->isValid());
}

[[nodiscard]] bool hasValidRangeFrame(const GraphicsSceneState& sceneData) noexcept
{
    return sceneData.rangeFrame.has_value() && sceneData.rangeFrame->isValid();
}

[[nodiscard]] bool hasSurfaceMeshData(const std::optional<SurfaceMeshData>& mesh) noexcept
{
    return mesh.has_value();
}

[[nodiscard]] bool rangeFrameHasChannel(const RangeFrame& frame, const RangeFrameChannel channel) noexcept
{
    switch (channel)
    {
    case RangeFrameChannel::Range:
        return frame.isValid();
    case RangeFrameChannel::Intensity:
        return frame.isValid() && !frame.intensity.empty();
    case RangeFrameChannel::Confidence:
        return frame.isValid() && !frame.confidence.empty();
    }

    return false;
}

[[nodiscard]] QString canonicalAnalysisSourceId(const QString& sourceId)
{
    const QString trimmed = sourceId.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("__default__") : trimmed;
}

[[nodiscard]] VtkViewBackend* createVtkBackend(QWidget* parent)
{
    GraphicsEngine::installDefaultSurfaceFormat();
    return new VtkViewBackend(parent);
}

}

void GraphicsEngine::installDefaultSurfaceFormat()
{
    static std::once_flag installOnce;
    std::call_once(installOnce, []()
    {
        QSurfaceFormat surfaceFormat = QVTKOpenGLNativeWidget::defaultFormat();
        surfaceFormat.setSamples(0);
        surfaceFormat.setSwapInterval(0);
        surfaceFormat.setAlphaBufferSize(8);
        QSurfaceFormat::setDefaultFormat(surfaceFormat);
    });
}

GraphicsEngine::GraphicsEngine(QWidget* parent)
    : QWidget(parent)
    , m_rootLayout(new QVBoxLayout(this))
    , m_stackedLayout(new QStackedLayout())
    , m_chrome(new GraphicsEngineChrome(this))
    , m_imageBackend(new MultiSourceImageBackend(this))
    , m_vtkBackend(createVtkBackend(this))
    , m_analysisPanelManager(new AnalysisPanelManager(this, this))
    , m_statusRefreshTimer(new QTimer(this))
{
    m_rootLayout->setSpacing(0);
    m_rootLayout->setContentsMargins(0, 0, 0, 0);

    m_stackedLayout->setContentsMargins(0, 0, 0, 0);
    m_stackedLayout->addWidget(m_imageBackend);
    m_stackedLayout->addWidget(m_vtkBackend);

    auto* backendHost = new QWidget(this);
    backendHost->setLayout(m_stackedLayout);
    // Chrome widgets are composed outside the backends so 2D/3D view modules
    // stay focused on payload rendering and interaction only.
    m_viewSplitter = new QSplitter(Qt::Vertical, this);
    m_viewSplitter->setObjectName(QStringLiteral("GraphicsEngineViewSplitter"));
    m_viewSplitter->addWidget(backendHost);
    m_viewSplitter->addWidget(m_analysisPanelManager->widget());
    m_viewSplitter->setStretchFactor(0, 1);
    m_viewSplitter->setStretchFactor(1, 0);
    m_viewSplitter->setCollapsible(0, false);
    m_viewSplitter->setCollapsible(1, false);

    m_settingsPanel = new GraphicsSettingsPanel(m_displayOptions,
                                                 m_rangeDisplayOptions,
                                                 m_surfaceRenderOptions,
                                                 m_pointCloudRenderOptions,
                                                 this);
    m_settingsPanel->setVisible(false);

    m_contentSplitter = new QSplitter(Qt::Horizontal, this);
    m_contentSplitter->setObjectName(QStringLiteral("GraphicsEngineContentSplitter"));
    m_contentSplitter->addWidget(m_viewSplitter);
    m_contentSplitter->addWidget(m_settingsPanel);
    m_contentSplitter->setStretchFactor(0, 1);
    m_contentSplitter->setStretchFactor(1, 0);
    m_contentSplitter->setCollapsible(0, false);
    m_contentSplitter->setCollapsible(1, true);
    connect(m_contentSplitter, &QSplitter::splitterMoved, this, [this](const int, const int)
    {
        if (!m_settingsPanelRequested || !m_settingsPanel->isVisible())
        {
            return;
        }

        const QList<int> sizes = m_contentSplitter->sizes();
        if (sizes.size() > 1 && sizes.at(1) <= 1)
        {
            setSettingsPanelVisible(false);
        }
    });

    m_rootLayout->addWidget(m_chrome->toolBar());
    m_rootLayout->addWidget(m_contentSplitter, 1);
    m_rootLayout->addWidget(m_imageBackend->sourceControlsWidget());
    m_rootLayout->addWidget(m_chrome->statusBar());

    m_imageBackend->setAnalysisAvailabilityCallback([this]()
    {
        return m_analysisPanelManager->hasAnalysis();
    });

    connect(m_chrome, &GraphicsEngineChrome::openFileRequested, this, &GraphicsEngine::openFileFromDialog);
    connect(m_chrome, &GraphicsEngineChrome::saveImageRequested, this, &GraphicsEngine::saveCurrentData);
    connect(m_chrome, &GraphicsEngineChrome::displayModeRequested, this, &GraphicsEngine::setDisplayMode);
    connect(m_chrome, &GraphicsEngineChrome::colorViewRequested, this, &GraphicsEngine::setColorView);
    connect(m_chrome, &GraphicsEngineChrome::rangeChannelRequested, this, &GraphicsEngine::setActiveChannel);
    connect(m_chrome,
            &GraphicsEngineChrome::settingsPanelVisibilityRequested,
            this,
            &GraphicsEngine::setSettingsPanelVisible);
    connect(m_settingsPanel,
            &GraphicsSettingsPanel::closeRequested,
            this,
            [this]() { setSettingsPanelVisible(false); });
    connect(m_settingsPanel,
            &GraphicsSettingsPanel::settingsApplied,
            this,
            [this](const GraphicsDisplayOptions& displayOptions,
                   const RangeImageDisplayOptions& rangeOptions,
                   const SurfaceRenderOptions& surfaceOptions,
                   const PointCloudRenderOptions& pointCloudOptions)
            {
                setDisplayOptions(displayOptions);
                setRangeDisplayOptions(rangeOptions);
                setSurfaceRenderOptions(surfaceOptions);
                setPointCloudRenderOptions(pointCloudOptions);
            });

    connect(m_imageBackend, &MultiSourceImageBackend::hoverInfoChanged, this, [this](const QString& text)
    {
        if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
        {
            setPointerStatusText(text);
        }
    });
    connect(m_imageBackend, &MultiSourceImageBackend::zoomChanged, this, [this](const qreal)
    {
        if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
        {
            refreshStatusBar();
        }
    });
    connect(m_imageBackend,
            &MultiSourceImageBackend::nativeTileDisplayedChanged,
            this,
            [this](const bool)
            {
                if (m_displayMode == GraphicsDisplayMode::Image2D)
                {
                    refreshStatusBar();
                }
            });
    connect(m_imageBackend, &MultiSourceImageBackend::analysisRequestCreated, this, &GraphicsEngine::showAnalysisFromRequest);
    connect(m_imageBackend,
            &MultiSourceImageBackend::analysisResultsClearRequested,
            this,
            &GraphicsEngine::clearAnalysisResults);
    connect(m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, this, [this]()
    {
        m_cachedFpsText.clear();
        m_lastFpsRefreshMs = -1;
        rebuildToolBar();
        updateModeActions();
        refreshStatusBar();
    });
    connect(m_imageBackend, &MultiSourceImageBackend::activeImagePresented, this, [this]()
    {
        // Latest frames are coalesced and applied by MultiSourceImageBackend
        // on its presentation timer.  Refreshing chrome at enqueue time reads
        // the previous backend view, which hides a first Mono10/12/14 window
        // until a later frame happens to arrive.
        if (m_displayMode == GraphicsDisplayMode::Image2D)
        {
            updateModeActions();
            refreshStatusBar();
        }
    });
    connect(m_imageBackend,
            &MultiSourceImageBackend::multiSourceAvailabilityChanged,
            this,
            [this]()
            {
                QMetaObject::invokeMethod(this, [this]()
                {
                    if (m_displayMode == GraphicsDisplayMode::Image2D)
                    {
                        rebuildToolBar();
                    }
                }, Qt::QueuedConnection);
            });
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::lineProfileLineEdited,
            this,
            [this](PlotViewWidget* const source, const QLine line)
            {
                updateLineProfileFromAnalysis(source, line);
            });
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::histogramBinSettingsRequested,
            this,
            [this](const QUuid& resultId, AnalysisRequest request)
            {
                recalculateHistogramFromPlot(resultId, std::move(request));
            });
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::activeRegionChanged,
            this,
            [this](const AnalysisRegionKey& regionKey)
            {
                m_imageBackend->setActiveAnalysisRegion(regionKey);
            });
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::visibilityChanged,
            this,
            [this](const bool visible)
            {
                m_chrome->setAnalysisPanelVisible(visible);
                if (!visible || m_viewportOnly || m_analysisPanelSizeInitialized)
                {
                    return;
                }

                QMetaObject::invokeMethod(this, [this]()
                {
                    const int splitterHeight = m_viewSplitter->height();
                    if (splitterHeight <= 0)
                    {
                        return;
                    }

                    const QWidget* const analysisPanel = m_analysisPanelManager->widget();
                    const int minimumPanelHeight = std::max(analysisPanel->minimumSizeHint().height(),
                                                            analysisPanel->minimumHeight());
                    const int maximumPanelHeight = std::max(minimumPanelHeight, (splitterHeight * 2) / 5);
                    const int panelHeight = std::min(m_analysisPanelManager->widget()->sizeHint().height(),
                                                     maximumPanelHeight);
                    m_viewSplitter->setSizes({std::max(1, splitterHeight - panelHeight), panelHeight});
                    m_analysisPanelSizeInitialized = true;
                }, Qt::QueuedConnection);
            });
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::hasAnalysisChanged,
            m_chrome,
            &GraphicsEngineChrome::setAnalysisPanelAvailable);
    connect(m_chrome,
            &GraphicsEngineChrome::analysisPanelVisibilityRequested,
            m_analysisPanelManager,
            &AnalysisPanelManager::setPanelVisible);
    connect(m_vtkBackend, &VtkViewBackend::hoverInfoChanged, this, [this](const QString& text)
    {
        if (m_displayMode == GraphicsDisplayMode::Surface3D || m_displayMode == GraphicsDisplayMode::PointCloud3D)
        {
            setPointerStatusText(text);
        }
    });
    connect(m_vtkBackend, &VtkViewBackend::loadingStarted, this, [this](const std::uint64_t token)
    {
        m_activeGeometryLoadToken = token;
        beginLongTask(tr("Loading 3D geometry..."));
    });
    connect(m_vtkBackend, &VtkViewBackend::renderFinished, this, [this]()
    {
        if (m_pendingVtkRenderTasks <= 0)
        {
            return;
        }
        --m_pendingVtkRenderTasks;
        endLongTask();
    });
    connect(m_vtkBackend,
            &VtkViewBackend::loadingFinished,
            this,
            [this](const std::uint64_t token,
                   const VtkViewBackend::GeometryLoadStatus status,
                   const VtkViewBackend::GeometryFileKind kind,
                   const qint64 pointCount,
                   const qint64 cellCount)
            {
                if (!m_activeGeometryLoadToken.has_value()
                    || *m_activeGeometryLoadToken != token)
                {
                    return;
                }
                m_activeGeometryLoadToken.reset();

                if (status == VtkViewBackend::GeometryLoadStatus::Cancelled)
                {
                    endLongTask();
                    return;
                }

                const bool success = status == VtkViewBackend::GeometryLoadStatus::Success;

                m_hasStandaloneSurfaceGeometryData = success && kind == VtkViewBackend::GeometryFileKind::Surface;
                m_hasStandalonePointCloudGeometryData = success && kind == VtkViewBackend::GeometryFileKind::PointCloud;
                m_pointCloudData.reset();
                m_surfaceDisplaySource = m_hasStandaloneSurfaceGeometryData
                    ? SurfaceDisplaySource::StandaloneGeometry
                    : SurfaceDisplaySource::None;
                m_pointCloudPointCount = m_hasStandalonePointCloudGeometryData
                    ? static_cast<std::size_t>(pointCount)
                    : 0U;
                m_surfaceMeshPointCount = m_hasStandaloneSurfaceGeometryData
                    ? static_cast<std::size_t>(pointCount)
                    : 0U;
                m_surfaceMeshTriangleCount = m_hasStandaloneSurfaceGeometryData
                    ? static_cast<std::size_t>(cellCount)
                    : 0U;

                if (success)
                {
                    const GraphicsDisplayMode automaticMode = m_hasStandalonePointCloudGeometryData
                        ? GraphicsDisplayMode::PointCloud3D
                        : GraphicsDisplayMode::Surface3D;
                    m_displayMode = m_displayModePreference.has_value()
                        && sceneSupportsDisplayMode(*m_displayModePreference)
                        ? *m_displayModePreference
                        : automaticMode;
                    noteViewInput();
                }
                else
                {
                    m_displayMode = fallbackDisplayMode();
                }

                refreshVisibleBackend();
                if (success)
                {
                    resetView();
                }

                endLongTask();
            });
    m_statusRefreshTimer->setInterval(500);
    connect(m_statusRefreshTimer, &QTimer::timeout, this, [this]()
    {
        refreshStatusBar();
    });
    m_statusRefreshTimer->start();

    setMinimumSize(300, 200);
    applyLightSurfacePolicy();
    setDisplayOptions(m_displayOptions);
    setRangeDisplayOptions(m_rangeDisplayOptions);
    setSurfaceRenderOptions(m_surfaceRenderOptions);
    setPointCloudRenderOptions(m_pointCloudRenderOptions);
    refreshVisibleBackend();
}

GraphicsEngine::~GraphicsEngine()
{
    beginPresentationShutdown();
}

void GraphicsEngine::setSettingsPanelVisible(const bool visible)
{
    m_settingsPanelRequested = visible;
    if (visible)
    {
        // Opening Settings is an explicit resynchronization point. The user
        // may have browsed another tab while the panel was previously open.
        m_settingsPanel->setActiveDisplayMode(m_displayMode);
        m_lastSettingsPanelDisplayMode = m_displayMode;
    }
    applySettingsPanelVisibility();

    if (!visible || m_viewportOnly)
    {
        return;
    }

    QMetaObject::invokeMethod(this, [this]()
    {
        if (!m_settingsPanel->isVisible() || m_contentSplitter->width() <= 0)
        {
            return;
        }

        const int totalWidth = m_contentSplitter->width();
        const int panelWidth = std::min(m_settingsPanel->sizeHint().width(),
                                        std::max(1, totalWidth / 2));
        if (panelWidth > 0)
        {
            m_contentSplitter->setSizes({std::max(1, totalWidth - panelWidth), panelWidth});
        }
    }, Qt::QueuedConnection);
}

void GraphicsEngine::applySettingsPanelVisibility()
{
    const bool visible = m_settingsPanelRequested && !m_viewportOnly;
    m_settingsPanel->setVisible(visible);
    m_chrome->setSettingsPanelVisible(visible);
}

void GraphicsEngine::setViewportOnly(const bool enabled)
{
    if (m_viewportOnly == enabled)
    {
        return;
    }

    m_viewportOnly = enabled;
    if (m_viewportOnly)
    {
        applyViewportOnlyVisibility();
        return;
    }

    // Rebuild the normal backend layout so source-control visibility follows
    // the current display mode instead of a stale HMI-era widget state.
    refreshVisibleBackend();
}

bool GraphicsEngine::isViewportOnly() const noexcept
{
    return m_viewportOnly;
}

void GraphicsEngine::loadFile(const QString& filePath)
{
    // Loading a new file replaces the current scene instead of merging payloads.
    clearData();
    const std::uint64_t loadSerial = ++m_fileLoadSerial;

    if (QFileInfo(filePath).suffix().compare(QStringLiteral("pg3d"), Qt::CaseInsensitive) == 0)
    {
        beginLongTask(tr("Loading PG3D scene..."));
        auto* watcher = new QFutureWatcher<FileLoadResult>(this);
        connect(watcher, &QFutureWatcher<FileLoadResult>::finished, this, [this, watcher, loadSerial]()
        {
            FileLoadResult result = watcher->result();
            watcher->deleteLater();
            if (loadSerial == m_fileLoadSerial
                && result.kind == FileLoadKind::PG3D
                && result.sceneResult.succeeded())
            {
                const std::optional<GraphicsDisplayMode> savedDisplayMode =
                    result.sceneResult.scene.meta.savedDisplayMode;
                setScene3D(std::move(result.sceneResult.scene));
                if (savedDisplayMode.has_value() && sceneSupportsDisplayMode(*savedDisplayMode))
                {
                    setDisplayModeInternal(*savedDisplayMode, false);
                }
                resetView();
            }
            endLongTask();
        });
        watcher->setFuture(QtConcurrent::run([filePath]()
        {
            FileLoadResult result;
            result.kind = FileLoadKind::PG3D;
            result.sceneResult = GraphicsSceneFileLoader::load(filePath);
            return result;
        }));
        return;
    }

    if (GraphicsInputFileLoader::isImageFile(filePath))
    {
        beginLongTask(tr("Loading image..."));
        auto* watcher = new QFutureWatcher<FileLoadResult>(this);
        connect(watcher, &QFutureWatcher<FileLoadResult>::finished, this, [this, watcher, loadSerial]()
        {
            const FileLoadResult result = watcher->result();
            watcher->deleteLater();

            if (loadSerial == m_fileLoadSerial && result.kind == FileLoadKind::Image)
            {
                setImage(result.image);
                resetView();
            }
            endLongTask();
        });
        watcher->setFuture(QtConcurrent::run([filePath]()
        {
            FileLoadResult result;
            result.kind = FileLoadKind::Image;
            result.image = GraphicsInputFileLoader::loadImage(filePath);
            return result;
        }));
        return;
    }

    if (GraphicsInputFileLoader::isGocatorCsvFile(filePath))
    {
        beginLongTask(tr("Loading range data..."));
        auto* watcher = new QFutureWatcher<FileLoadResult>(this);
        connect(watcher, &QFutureWatcher<FileLoadResult>::finished, this, [this, watcher, loadSerial]()
        {
            FileLoadResult result = watcher->result();
            watcher->deleteLater();

            if (loadSerial == m_fileLoadSerial
                && result.kind == FileLoadKind::GocatorCsv
                && result.rangeFrame.has_value())
            {
                setRangeFrame(std::move(*result.rangeFrame));
                if (m_displayModePreference.has_value()
                    && sceneSupportsDisplayMode(*m_displayModePreference))
                {
                    setDisplayModeInternal(*m_displayModePreference, false);
                }
                else
                {
                    setDisplayModeInternal(GraphicsDisplayMode::Surface3D, false);
                }
                resetView();
            }
            endLongTask();
        });
        watcher->setFuture(QtConcurrent::run([filePath]()
        {
            FileLoadResult result;
            result.kind = FileLoadKind::GocatorCsv;
            result.rangeFrame = GraphicsInputFileLoader::loadGocatorCsv(filePath);
            return result;
        }));
        return;
    }

    const QString extension = QFileInfo(filePath).suffix().toLower();
    if (extension == QStringLiteral("vti") || extension == QStringLiteral("vts"))
    {
        beginLongTask(tr("Loading range data..."));
        auto* watcher = new QFutureWatcher<FileLoadResult>(this);
        connect(watcher, &QFutureWatcher<FileLoadResult>::finished, this, [this, watcher, loadSerial]()
        {
            FileLoadResult result = watcher->result();
            watcher->deleteLater();
            if (loadSerial == m_fileLoadSerial
                && result.kind == FileLoadKind::RangeScene
                && result.sceneResult.succeeded()
                && result.sceneResult.scene.rangeFrame.has_value())
            {
                setRangeFrame(std::move(*result.sceneResult.scene.rangeFrame));
                if (m_displayModePreference.has_value()
                    && sceneSupportsDisplayMode(*m_displayModePreference))
                {
                    setDisplayModeInternal(*m_displayModePreference, false);
                }
                else
                {
                    setDisplayModeInternal(GraphicsDisplayMode::Surface3D, false);
                }
                resetView();
            }
            endLongTask();
        });
        watcher->setFuture(QtConcurrent::run([filePath]()
        {
            FileLoadResult result;
            result.kind = FileLoadKind::RangeScene;
            result.sceneResult = GraphicsSceneFileLoader::load(filePath);
            return result;
        }));
        return;
    }

    if (VtkViewBackend::canLoadGeometryFile(filePath))
    {
        if (m_vtkBackend->loadGeometryFile(filePath))
        {
            refreshStatusBar();
        }
    }
}

void GraphicsEngine::setImage(
    const QImage& image,
    const QString& sourcePixelText)
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this, image, sourcePixelText]()
        {
            setImage(image, sourcePixelText);
        }, Qt::BlockingQueuedConnection);
        return;
    }

    (void)advanceMeasurementGeneration(QString());
    const bool modeChanged = (m_displayMode != GraphicsDisplayMode::Image2D);
    m_hasStandaloneSurfaceGeometryData = false;
    m_hasStandalonePointCloudGeometryData = false;
    m_pointCloudData.reset();
    m_hasLiveSurfaceMeshData = false;
    m_sceneState.rangeFrame.reset();
    m_sceneState.sceneMeta.reset();
    m_surfaceMeshData.reset();
    m_surfaceDisplaySource = SurfaceDisplaySource::None;
    m_surfaceInitialView.reset();
    m_pointCloudInitialView.reset();
    m_pointCloudPointCount = 0;
    m_surfaceMeshPointCount = 0;
    m_surfaceMeshTriangleCount = 0;
    m_imageSourcePixelText = sourcePixelText;

    m_sceneState.image = image;
    m_sceneState.nativeImage.reset();
    m_sceneState.imageRegistration = GraphicsImageRegistration::Unspecified;
    if (image.isNull())
    {
        m_sceneState.image.reset();
        m_imageSourcePixelText.clear();
        m_imageBackend->setImage(QImage());
    }
    else
    {
        noteViewInput();
    }

    if (!hasValidImage(m_sceneState))
    {
        if (hasValidRangeFrame(m_sceneState))
        {
            m_displayMode = GraphicsDisplayMode::Range2D;
        }
        else if (hasPointCloudData())
        {
            m_displayMode = GraphicsDisplayMode::PointCloud3D;
        }
        else
        {
            m_displayMode = GraphicsDisplayMode::Image2D;
        }
        refreshVisibleBackend();
        return;
    }

    if (modeChanged)
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
        refreshVisibleBackend();
    }
    else
    {
        // Fast path: when the visible mode is already Image2D, update only the
        // active 2D backend instead of rebuilding the whole engine chrome.
        if (hasValidImage(m_sceneState))
        {
            m_imageBackend->setImage(*m_sceneState.image, m_imageSourcePixelText);
        }
        else
        {
            m_imageBackend->removeSource(QString());
        }

        updateModeActions();
    }
}

void GraphicsEngine::setImage(
    const Image& image,
    const QString& sourcePixelText)
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this, image, sourcePixelText]()
        {
            setImage(image, sourcePixelText);
        }, Qt::BlockingQueuedConnection);
        return;
    }

    (void)advanceMeasurementGeneration(QString());
    const bool modeChanged = (m_displayMode != GraphicsDisplayMode::Image2D);
    m_hasStandaloneSurfaceGeometryData = false;
    m_hasStandalonePointCloudGeometryData = false;
    m_pointCloudData.reset();
    m_hasLiveSurfaceMeshData = false;
    m_sceneState.rangeFrame.reset();
    m_sceneState.sceneMeta.reset();
    m_surfaceMeshData.reset();
    m_surfaceDisplaySource = SurfaceDisplaySource::None;
    m_surfaceInitialView.reset();
    m_pointCloudInitialView.reset();
    m_pointCloudPointCount = 0;
    m_surfaceMeshPointCount = 0;
    m_surfaceMeshTriangleCount = 0;
    m_sceneState.image.reset();
    m_sceneState.nativeImage.reset();
    m_sceneState.imageRegistration = GraphicsImageRegistration::Unspecified;

    if (image.isValid())
    {
        m_imageSourcePixelText = sourcePixelText;
        m_sceneState.nativeImage = image;
        noteViewInput();
    }
    else
    {
        m_imageSourcePixelText.clear();
        m_imageBackend->setImage(QImage());
    }

    if (!hasValidImage(m_sceneState))
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
        refreshVisibleBackend();
        return;
    }

    if (modeChanged)
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
        refreshVisibleBackend();
    }
    else
    {
        if (m_sceneState.nativeImage.has_value())
        {
            m_imageBackend->setImage(*m_sceneState.nativeImage, m_imageSourcePixelText);
        }
        updateModeActions();
    }
}

void GraphicsEngine::whenPresentationFinished(std::function<void()> completion)
{
    if (!completion)
    {
        return;
    }

    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(
            this,
            [this, completion = std::move(completion)]() mutable
            {
                whenPresentationFinished(std::move(completion));
            },
            Qt::QueuedConnection);
        return;
    }

    if (!isVisible())
    {
        completion();
        return;
    }

    if (m_displayMode == GraphicsDisplayMode::Surface3D
        || m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        m_vtkBackend->whenPresented(std::move(completion));
        return;
    }

    m_imageBackend->whenPresented(std::move(completion));
}

void GraphicsEngine::setSourceImage(const QString& sourceId,
                                    const QImage& image,
                                    const QString& title,
                                    const QString& sourcePixelText)
{
    if (sourceId.trimmed().isEmpty())
    {
        setImage(image, sourcePixelText);
        return;
    }
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this, sourceId, image, title, sourcePixelText]()
        {
            setSourceImage(sourceId, image, title, sourcePixelText);
        }, Qt::BlockingQueuedConnection);
        return;
    }

    if (image.isNull())
    {
        removeSource(sourceId);
        return;
    }

    const bool modeChanged = m_displayMode != GraphicsDisplayMode::Image2D;
    m_hasStandaloneSurfaceGeometryData = false;
    m_hasStandalonePointCloudGeometryData = false;
    m_pointCloudData.reset();
    m_hasLiveSurfaceMeshData = false;
    m_sceneState.rangeFrame.reset();
    m_sceneState.sceneMeta.reset();
    m_surfaceMeshData.reset();
    m_surfaceDisplaySource = SurfaceDisplaySource::None;
    m_surfaceInitialView.reset();
    m_pointCloudInitialView.reset();
    m_pointCloudPointCount = 0;
    m_surfaceMeshPointCount = 0;
    m_surfaceMeshTriangleCount = 0;

    const QString normalizedSourceId = sourceId.trimmed();
    (void)advanceMeasurementGeneration(normalizedSourceId);
    m_imageBackend->setSourceImage(normalizedSourceId, title, image, sourcePixelText);
    noteViewInput(normalizedSourceId);
    m_displayMode = GraphicsDisplayMode::Image2D;
    if (modeChanged)
    {
        refreshVisibleBackend();
        emit displayModeChanged(m_displayMode);
    }
    else
    {
        updateModeActions();
        refreshStatusBar();
    }
}

void GraphicsEngine::removeSource(const QString& sourceId)
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this, sourceId]()
        {
            removeSource(sourceId);
        }, Qt::BlockingQueuedConnection);
        return;
    }
    (void)advanceMeasurementGeneration(sourceId);
    m_imageBackend->removeSource(sourceId);
    m_viewRateSamples.remove(sourceId.trimmed());
    updateModeActions();
    refreshStatusBar();
}

void GraphicsEngine::setActiveSource(const QString& sourceId)
{
    m_imageBackend->setActiveSource(sourceId);
}

QString GraphicsEngine::activeSource() const
{
    return m_imageBackend->activeSource();
}

void GraphicsEngine::setSourceLayout(const GraphicsSourceLayout layout)
{
    m_imageBackend->setSourceLayout(layout);
}

GraphicsSourceLayout GraphicsEngine::sourceLayout() const noexcept
{
    return m_imageBackend->sourceLayout();
}

void GraphicsEngine::setRangeFrame(const RangeFrame& frame)
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this, frame]()
        {
            setRangeFrame(frame);
        }, Qt::BlockingQueuedConnection);
        return;
    }

    applyRangeFrame(RangeFrame(frame));
}

void GraphicsEngine::setRangeFrame(RangeFrame&& frame)
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this, frame = std::move(frame)]() mutable
        {
            setRangeFrame(std::move(frame));
        }, Qt::BlockingQueuedConnection);
        return;
    }

    applyRangeFrame(std::move(frame));
}

void GraphicsEngine::applyRangeFrame(RangeFrame&& frame)
{
    (void)advanceMeasurementGeneration(m_imageBackend->activeSource());
    const bool hadRange = hasValidRangeFrame(m_sceneState);
    const bool modeChanged = (m_displayMode != GraphicsDisplayMode::Range2D);
    m_hasStandaloneSurfaceGeometryData = false;
    m_hasStandalonePointCloudGeometryData = false;
    m_pointCloudData.reset();
    m_hasLiveSurfaceMeshData = false;
    m_surfaceMeshData.reset();
    m_surfaceDisplaySource = SurfaceDisplaySource::None;
    m_surfaceInitialView.reset();
    m_pointCloudInitialView.reset();
    m_surfaceMeshPointCount = 0;
    m_surfaceMeshTriangleCount = 0;
    m_pointCloudPointCount = 0;
    m_imageSourcePixelText.clear();
    m_sceneState.sceneMeta.reset();
    if (frame.isValid())
    {
        m_sceneState.rangeFrame = std::move(frame);
        m_surfaceDisplaySource = SurfaceDisplaySource::RangeFrame;
        if (!rangeFrameHasChannel(*m_sceneState.rangeFrame, m_activeChannel))
        {
            m_activeChannel = RangeFrameChannel::Range;
        }
        noteViewInput();
    }
    else
    {
        m_sceneState.rangeFrame.reset();
        if (m_surfaceDisplaySource == SurfaceDisplaySource::RangeFrame)
        {
            m_surfaceDisplaySource = SurfaceDisplaySource::None;
        }
    }

    if (!hasValidRangeFrame(m_sceneState))
    {
        if (hasValidImage(m_sceneState))
        {
            m_displayMode = GraphicsDisplayMode::Image2D;
        }
        else if (hasPointCloudData())
        {
            m_displayMode = GraphicsDisplayMode::PointCloud3D;
        }
        refreshVisibleBackend();
        return;
    }

    if (modeChanged)
    {
        m_displayMode = GraphicsDisplayMode::Range2D;
        refreshVisibleBackend();
    }
    else
    {
        if (hasValidRangeFrame(m_sceneState))
        {
            m_imageBackend->setRangeFrame(*m_sceneState.rangeFrame, m_activeChannel);
        }
        else
        {
            m_imageBackend->removeSource(QString());
        }

        if (!hadRange)
        {
            updateModeActions();
        }
        m_chrome->setSaveImageEnabled(has2DData() || has3DData());
        refreshStatusBar();

    }
}

void GraphicsEngine::setPointCloud(const PointCloudData& cloud)
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this, cloud]()
        {
            setPointCloud(cloud);
        }, Qt::BlockingQueuedConnection);
        return;
    }

    applyPointCloud(PointCloudData(cloud));
}

void GraphicsEngine::setPointCloud(PointCloudData&& cloud)
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this, cloud = std::move(cloud)]() mutable
        {
            setPointCloud(std::move(cloud));
        }, Qt::BlockingQueuedConnection);
        return;
    }

    applyPointCloud(std::move(cloud));
}

void GraphicsEngine::applyPointCloud(PointCloudData&& cloud)
{
    const bool wasPointCloudMode = (m_displayMode == GraphicsDisplayMode::PointCloud3D);
    const bool hadPointCloud = hasPointCloudData();
    m_hasStandaloneSurfaceGeometryData = false;
    m_hasStandalonePointCloudGeometryData = false;
    m_hasLiveSurfaceMeshData = false;
    m_pointCloudData.reset();
    m_surfaceMeshData.reset();
    m_surfaceDisplaySource = SurfaceDisplaySource::None;
    m_pointCloudInitialView.reset();
    m_surfaceMeshPointCount = 0;
    m_surfaceMeshTriangleCount = 0;
    m_imageSourcePixelText.clear();
    m_sceneState.sceneMeta.reset();
    if (cloud.isValid())
    {
        m_pointCloudPointCount = cloud.xyz.size() / 3U;
        m_pointCloudData = std::move(cloud);
        noteViewInput();
    }
    else
    {
        m_pointCloudData.reset();
        m_pointCloudPointCount = 0;
    }
    if (m_pointCloudData.has_value())
    {
        m_displayMode = GraphicsDisplayMode::PointCloud3D;
    }
    else if (hasValidRangeFrame(m_sceneState))
    {
        m_displayMode = GraphicsDisplayMode::Surface3D;
    }
    else if (hasImageDisplayResource())
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
    }

    if (wasPointCloudMode && m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        if (m_pointCloudData.has_value())
        {
            m_vtkBackend->setInitialViewHint(m_pointCloudInitialView);
            presentPointCloud(*m_pointCloudData);
        }
        else
        {
            m_vtkBackend->clearData();
        }

        if (!hadPointCloud)
        {
            updateModeActions();
            refreshStatusBar();
        }
        else if (!m_pointCloudData.has_value())
        {
            refreshStatusBar();
        }
        return;
    }

    refreshVisibleBackend();
}

bool GraphicsEngine::applyPointCloudFromRangeFrame(const bool notifyTask)
{
    if (!canBuildPointCloudFromRangeFrame())
    {
        m_pointCloudPointCount = 0;
        return false;
    }

    if (notifyTask)
    {
        beginLongTask(tr("Building point cloud..."));
    }
    PointCloudData cloud = RangeFramePointCloudBuilder::build(*m_sceneState.rangeFrame);
    if (notifyTask)
    {
        endLongTask();
    }
    if (!cloud.isValid())
    {
        m_pointCloudPointCount = 0;
        m_vtkBackend->clearData();
        return false;
    }

    m_pointCloudPointCount = cloud.xyz.size() / 3U;
    m_vtkBackend->setInitialViewHint(m_pointCloudInitialView);
    presentPointCloud(std::move(cloud), notifyTask);
    return true;
}

bool GraphicsEngine::applyPointCloudFromSurfaceMesh(const bool notifyTask)
{
    if (!canBuildPointCloudFromSurfaceMesh())
    {
        m_pointCloudPointCount = 0;
        return false;
    }

    PointCloudData cloud;
    cloud.xyz = m_surfaceMeshData->xyz;
    if (!m_surfaceMeshData->rgb.empty())
    {
        cloud.rgb = m_surfaceMeshData->rgb;
    }

    if (!cloud.isValid())
    {
        m_pointCloudPointCount = 0;
        m_vtkBackend->clearData();
        return false;
    }

    m_pointCloudPointCount = cloud.xyz.size() / 3U;
    m_vtkBackend->setInitialViewHint(m_pointCloudInitialView);
    presentPointCloud(std::move(cloud), notifyTask);
    return true;
}

void GraphicsEngine::presentSurfaceFromRangeFrame(const RangeFrame& frame, const bool notifyTask)
{
    if (notifyTask)
    {
        beginVtkRenderTask(tr("Building surface..."));
    }
    m_vtkBackend->setRangeFrame(frame);
}

void GraphicsEngine::presentPointCloud(const PointCloudData& cloud, const bool notifyTask)
{
    if (notifyTask)
    {
        beginVtkRenderTask(tr("Displaying point cloud..."));
    }
    m_vtkBackend->setPointCloud(cloud);
}

void GraphicsEngine::presentPointCloud(PointCloudData&& cloud, const bool notifyTask)
{
    if (notifyTask)
    {
        beginVtkRenderTask(tr("Displaying point cloud..."));
    }
    m_vtkBackend->setPointCloud(std::move(cloud));
}

void GraphicsEngine::presentSurfaceMesh(const SurfaceMeshData& mesh, const bool notifyTask)
{
    if (notifyTask)
    {
        beginVtkRenderTask(tr("Displaying surface mesh..."));
    }
    m_vtkBackend->setSurfaceMesh(mesh);
}

void GraphicsEngine::presentSurfaceMesh(SurfaceMeshData&& mesh, const bool notifyTask)
{
    if (notifyTask)
    {
        beginVtkRenderTask(tr("Displaying surface mesh..."));
    }
    m_vtkBackend->setSurfaceMesh(std::move(mesh));
}

void GraphicsEngine::beginVtkRenderTask(const QString& text)
{
    if (m_pendingVtkRenderTasks > 0)
    {
        return;
    }

    m_pendingVtkRenderTasks = 1;
    beginLongTask(text);
}

void GraphicsEngine::beginLongTask(const QString& text)
{
    ++m_longTaskDepth;
    emit longTaskStarted(text);
}

void GraphicsEngine::endLongTask()
{
    if (m_longTaskDepth <= 0)
    {
        m_longTaskDepth = 0;
        return;
    }

    --m_longTaskDepth;
    if (m_longTaskDepth == 0)
    {
        emit longTaskFinished();
    }
}

void GraphicsEngine::setScene3D(const GraphicsScene3D& scene)
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this, scene]()
        {
            setScene3D(scene);
        }, Qt::BlockingQueuedConnection);
        return;
    }

    applyScene3D(GraphicsScene3D(scene));
}

void GraphicsEngine::setScene3D(GraphicsScene3D&& scene)
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(
            this,
            [this, scene = std::move(scene)]() mutable
        {
            setScene3D(std::move(scene));
        }, Qt::BlockingQueuedConnection);
        return;
    }

    applyScene3D(std::move(scene));
}

bool GraphicsEngine::submitPresentation(
    GraphicsPresentationFrame&& frame,
    const GraphicsPresentationPolicy policy)
{
    if (policy == GraphicsPresentationPolicy::LatestOnly)
    {
        bool postEvent = false;
        std::uint64_t generation = 0;
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            if (m_presentationShuttingDown || QCoreApplication::instance() == nullptr)
            {
                return false;
            }

            ++m_presentationStats.input;
            if (!frame.isRouteCurrent())
            {
                ++m_presentationStats.staleDiscarded;
                return false;
            }
            if (m_latestPresentation.has_value())
            {
                ++m_presentationStats.coalesced;
            }
            m_latestPresentation = std::move(frame);
            generation = ++m_presentationGeneration;
            updatePresentationQueueStatsLocked();
            if (!m_presentationEventPosted)
            {
                m_presentationEventPosted = true;
                postEvent = true;
            }
        }

        if (postEvent)
        {
            QCoreApplication::postEvent(
                this,
                new LatestPresentationEvent(generation),
                Qt::LowEventPriority);
        }
        return true;
    }

    if (policy == GraphicsPresentationPolicy::Ordered)
    {
        if (QThread::currentThread() == thread())
        {
            {
                std::lock_guard<std::mutex> lock(m_presentationMutex);
                if (m_presentationShuttingDown)
                {
                    return false;
                }
                ++m_presentationStats.input;
                if (!frame.isRouteCurrent())
                {
                    ++m_presentationStats.staleDiscarded;
                    return false;
                }
            }

            // GUI-thread one-shot/static submissions cannot wait for their own
            // event loop. Applying directly preserves deterministic behavior.
            applyPresentation(std::move(frame));
            return true;
        }

        bool postEvent = false;
        {
            using namespace std::chrono_literals;
            std::unique_lock<std::mutex> lock(m_presentationMutex);
            if (m_presentationShuttingDown || QCoreApplication::instance() == nullptr)
            {
                return false;
            }

            ++m_presentationStats.input;
            while (!m_presentationShuttingDown
                   && frame.isRouteCurrent()
                   && m_orderedPresentations.size() >= kOrderedPresentationCapacity)
            {
                // Producer generations are lock-free. Periodic rechecking
                // releases an Unload-blocked producer without a GUI callback.
                m_presentationQueueChanged.wait_for(lock, 10ms);
            }
            if (m_presentationShuttingDown)
            {
                return false;
            }
            if (!frame.isRouteCurrent())
            {
                ++m_presentationStats.staleDiscarded;
                return false;
            }

            m_orderedPresentations.push_back(std::move(frame));
            updatePresentationQueueStatsLocked();
            if (!m_orderedPresentationEventPosted)
            {
                m_orderedPresentationEventPosted = true;
                postEvent = true;
            }
        }

        if (postEvent)
        {
            QCoreApplication::postEvent(
                this,
                new OrderedPresentationEvent(),
                Qt::LowEventPriority);
        }
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_presentationShuttingDown)
        {
            return false;
        }
        ++m_presentationStats.input;
        if (!frame.isRouteCurrent())
        {
            ++m_presentationStats.staleDiscarded;
            return false;
        }
    }

    if (QThread::currentThread() == thread())
    {
        applyPresentation(std::move(frame));
        return true;
    }

    auto waiter = std::make_shared<GraphicsPresentationWaiter>();
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_presentationShuttingDown)
        {
            return false;
        }
        m_activePresentationWaiters.insert(waiter.get());
    }

    if (QCoreApplication::instance() == nullptr)
    {
        waiter->complete(false);
    }
    else
    {
        QCoreApplication::postEvent(
            this,
            new StrictPresentationEvent(std::move(frame), waiter),
            Qt::LowEventPriority);
    }

    const bool presented = waiter->wait();
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        m_activePresentationWaiters.erase(waiter.get());
    }
    return presented;
}

bool GraphicsEngine::enqueuePresentation(GraphicsPresentationFrame&& frame)
{
    return submitPresentation(
        std::move(frame),
        GraphicsPresentationPolicy::LatestOnly);
}

bool GraphicsEngine::submitPresentationAndWait(GraphicsPresentationFrame&& frame)
{
    return submitPresentation(
        std::move(frame),
        GraphicsPresentationPolicy::Strict);
}

void GraphicsEngine::beginPresentationShutdown()
{
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_presentationShuttingDown)
        {
            return;
        }

        m_presentationShuttingDown = true;
        m_orderedPresentations.clear();
        m_latestPresentation.reset();
        m_orderedPresentationEventPosted = false;
        ++m_presentationGeneration;
        updatePresentationQueueStatsLocked();
        for (GraphicsPresentationWaiter* waiter : m_activePresentationWaiters)
        {
            if (waiter != nullptr)
            {
                waiter->complete(false);
            }
        }
    }
    m_presentationQueueChanged.notify_all();
}

void GraphicsEngine::enqueuePresentationClear()
{
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_presentationShuttingDown)
        {
            return;
        }
        m_orderedPresentations.clear();
        m_latestPresentation.reset();
        m_orderedPresentationEventPosted = false;
        ++m_presentationGeneration;
        generation = m_presentationGeneration;
        updatePresentationQueueStatsLocked();
    }
    m_presentationQueueChanged.notify_all();

    QMetaObject::invokeMethod(this, [this, generation]()
    {
        bool applyClear = false;
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            applyClear = !m_presentationShuttingDown
                && generation == m_presentationGeneration
                && !m_latestPresentation.has_value()
                && m_orderedPresentations.empty();
        }
        if (!applyClear)
        {
            return;
        }

        m_lastAutomaticPresentationMode.reset();
        clearData();
    }, Qt::QueuedConnection);
}

GraphicsPresentationStats GraphicsEngine::presentationStats() const
{
    std::lock_guard<std::mutex> lock(m_presentationMutex);
    return m_presentationStats;
}

void GraphicsEngine::resetPresentationStats()
{
    std::lock_guard<std::mutex> lock(m_presentationMutex);
    m_presentationStats = {};
    updatePresentationQueueStatsLocked();
}

void GraphicsEngine::updatePresentationQueueStatsLocked()
{
    const std::uint64_t queueDepth =
        static_cast<std::uint64_t>(m_orderedPresentations.size())
        + (m_latestPresentation.has_value() ? 1U : 0U);
    m_presentationStats.queueDepth = queueDepth;
    m_presentationStats.maxQueueDepth = std::max(
        m_presentationStats.maxQueueDepth,
        queueDepth);
}

bool GraphicsEngine::applyPresentationPayload(GraphicsPresentationFrame&& frame)
{
    if (!isVisible())
    {
        if (std::holds_alternative<QImage>(frame.payload)
            || std::holds_alternative<GraphicsImage>(frame.payload))
        {
            m_lastAutomaticPresentationMode.reset();
        }
        if (frame.onApplied)
        {
            frame.onApplied();
        }
        return false;
    }

    bool completionArmed = false;
    if (std::holds_alternative<QImage>(frame.payload))
    {
        m_lastAutomaticPresentationMode.reset();
        const QImage& image = std::get<QImage>(frame.payload);
        if (!image.isNull())
        {
            setImage(image);
            completionArmed = true;
        }
    }
    else if (std::holds_alternative<GraphicsImage>(frame.payload))
    {
        m_lastAutomaticPresentationMode.reset();
        const GraphicsImage& image = std::get<GraphicsImage>(frame.payload);
        if (image.isValid())
        {
            setImage(image);
            completionArmed = true;
        }
    }
    else
    {
        setScene3D(std::move(std::get<GraphicsScene3D>(frame.payload)));
        completionArmed = true;
    }

    const bool automaticModeAllowed = !m_displayModePreference.has_value()
        || !sceneSupportsDisplayMode(*m_displayModePreference);
    if (automaticModeAllowed
        && frame.automaticDisplayMode.has_value()
        && (!m_lastAutomaticPresentationMode.has_value()
            || *m_lastAutomaticPresentationMode != *frame.automaticDisplayMode))
    {
        m_lastAutomaticPresentationMode = frame.automaticDisplayMode;
        setDisplayModeInternal(*frame.automaticDisplayMode, false);
    }

    if (frame.onApplied)
    {
        frame.onApplied();
    }

    return completionArmed;
}

void GraphicsEngine::applyPresentation(
    GraphicsPresentationFrame&& frame,
    const std::shared_ptr<GraphicsPresentationWaiter>& waiter)
{
    if (!frame.isRouteCurrent())
    {
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            ++m_presentationStats.staleDiscarded;
        }
        if (waiter)
        {
            waiter->complete(false);
        }
        return;
    }

    const bool completionArmed = applyPresentationPayload(std::move(frame));
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        ++m_presentationStats.presented;
    }
    if (!waiter)
    {
        return;
    }

    if (!completionArmed)
    {
        waiter->complete(true);
        return;
    }

    whenPresentationFinished([waiter]()
    {
        waiter->complete(true);
    });
}

bool GraphicsEngine::event(QEvent* event)
{
    if (event != nullptr && event->type() == kStrictPresentationEventType)
    {
        auto* presentationEvent = static_cast<StrictPresentationEvent*>(event);
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            if (m_presentationShuttingDown)
            {
                if (presentationEvent->waiter)
                {
                    presentationEvent->waiter->complete(false);
                    presentationEvent->waiter.reset();
                }
                return true;
            }
        }

        auto waiter = std::move(presentationEvent->waiter);
        applyPresentation(
            std::move(presentationEvent->frame),
            waiter);
        return true;
    }

    if (event != nullptr && event->type() == kOrderedPresentationEventType)
    {
        std::optional<GraphicsPresentationFrame> frame;
        bool postNextEvent = false;
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            if (m_presentationShuttingDown)
            {
                return true;
            }

            if (!m_orderedPresentations.empty())
            {
                frame = std::move(m_orderedPresentations.front());
                m_orderedPresentations.pop_front();
            }
            postNextEvent = !m_orderedPresentations.empty();
            m_orderedPresentationEventPosted = postNextEvent;
            updatePresentationQueueStatsLocked();
        }
        m_presentationQueueChanged.notify_all();

        if (frame.has_value())
        {
            applyPresentation(std::move(*frame));
        }
        if (postNextEvent)
        {
            QCoreApplication::postEvent(
                this,
                new OrderedPresentationEvent(),
                Qt::LowEventPriority);
        }
        return true;
    }

    if (event != nullptr && event->type() == kLatestPresentationEventType)
    {
        std::optional<GraphicsPresentationFrame> frame;
        bool staleDiscarded = false;
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            if (m_presentationShuttingDown)
            {
                return true;
            }

            const auto* latestEvent = static_cast<LatestPresentationEvent*>(event);
            staleDiscarded = latestEvent->generation != m_presentationGeneration;
            if (staleDiscarded)
            {
                ++m_presentationStats.staleDiscarded;
            }
            if (m_latestPresentation.has_value())
            {
                frame = std::move(m_latestPresentation);
                m_latestPresentation.reset();
            }
            m_presentationEventPosted = false;
            updatePresentationQueueStatsLocked();
        }

        if (frame.has_value())
        {
            applyPresentation(std::move(*frame));
        }
        Q_UNUSED(staleDiscarded);
        return true;
    }

    return QWidget::event(event);
}

void GraphicsEngine::applyScene3D(GraphicsScene3D&& scene)
{
    if (!acceptsScenePatch(scene))
    {
        return;
    }

    const bool snapshot = scene.updateMode == GraphicsScene3DUpdateMode::Snapshot;
    const bool hadPayload = currentDisplayHasPayload();
    const GraphicsDisplayMode previousMode = m_displayMode;
    const bool previousHasRange = hasValidRangeFrame(m_sceneState);
    const bool previousHasImage = hasValidImage(m_sceneState);
    const bool previousHasPointCloud = hasPointCloudData();
    const bool previousHasSurfaceMesh = hasSurfaceMeshPayload();
    const bool previousHasGeometry = previousHasRange || previousHasPointCloud || previousHasSurfaceMesh;
    const bool previousHasIntensity = previousHasRange
        && rangeFrameHasChannel(*m_sceneState.rangeFrame, RangeFrameChannel::Intensity);
    const bool previousHasConfidence = previousHasRange
        && rangeFrameHasChannel(*m_sceneState.rangeFrame, RangeFrameChannel::Confidence);

    const bool setsImage = snapshot
        || hasScene3DContent(scene.content, GraphicsScene3DContent::ColorImage);
    const bool setsRange = snapshot
        || hasScene3DContent(scene.content, GraphicsScene3DContent::RangeFrame);
    const bool setsPointCloud = snapshot
        || hasScene3DContent(scene.content, GraphicsScene3DContent::PointCloud);
    const bool setsSurfaceMesh = snapshot
        || hasScene3DContent(scene.content, GraphicsScene3DContent::SurfaceMesh);
    const bool updatesImage = setsImage
        || hasScene3DContent(scene.clearContent, GraphicsScene3DContent::ColorImage);
    const bool updatesRange = setsRange
        || hasScene3DContent(scene.clearContent, GraphicsScene3DContent::RangeFrame);
    const bool updatesPointCloud = setsPointCloud
        || hasScene3DContent(scene.clearContent, GraphicsScene3DContent::PointCloud);
    const bool updatesSurfaceMesh = setsSurfaceMesh
        || hasScene3DContent(scene.clearContent, GraphicsScene3DContent::SurfaceMesh);
    const bool activeImageUpdated = setsImage
        && scene.colorImage.has_value()
        && !scene.colorImage->isNull();
    const bool activeRangeUpdated = setsRange
        && scene.rangeFrame.has_value()
        && scene.rangeFrame->isValid();
    const bool activePointCloudUpdated = setsPointCloud
        && scene.pointCloud.has_value()
        && scene.pointCloud->isValid();
    const bool activeSurfaceMeshUpdated = setsSurfaceMesh
        && scene.surfaceMesh.has_value()
        && scene.surfaceMesh->isValid();
    const bool beginsGeometryScene = !previousHasGeometry
        && (activeRangeUpdated || activePointCloudUpdated || activeSurfaceMeshUpdated);

    if (snapshot)
    {
        m_sceneState.sceneMeta = scene.meta;
    }
    else
    {
        if (!m_sceneState.sceneMeta.has_value())
        {
            m_sceneState.sceneMeta = GraphicsScene3DMeta{};
        }
        GraphicsScene3DMeta& currentMeta = *m_sceneState.sceneMeta;
        if (!scene.meta.sourceName.empty())
        {
            currentMeta.sourceName = scene.meta.sourceName;
        }
        if (!scene.meta.cohortId.empty())
        {
            currentMeta.cohortId = scene.meta.cohortId;
        }
        if (!scene.meta.frameId.empty())
        {
            currentMeta.frameId = scene.meta.frameId;
        }
        if (scene.meta.frameIndex != 0)
        {
            currentMeta.frameIndex = scene.meta.frameIndex;
        }
        if (scene.meta.colorRegistration != GraphicsImageRegistration::Unspecified)
        {
            currentMeta.colorRegistration = scene.meta.colorRegistration;
        }
    }

    m_hasStandaloneSurfaceGeometryData = false;
    m_hasStandalonePointCloudGeometryData = false;

    if (updatesImage)
    {
        m_sceneState.nativeImage.reset();
        if (activeImageUpdated)
        {
            m_sceneState.image = std::move(scene.colorImage);
            m_sceneState.imageRegistration = scene.meta.colorRegistration;
        }
        else
        {
            m_sceneState.image.reset();
            m_sceneState.imageRegistration = GraphicsImageRegistration::Unspecified;
        }
        m_imageSourcePixelText.clear();
    }
    else if (beginsGeometryScene)
    {
        m_sceneState.image.reset();
        m_sceneState.nativeImage.reset();
        m_sceneState.imageRegistration = GraphicsImageRegistration::Unspecified;
        m_imageSourcePixelText.clear();
    }

    if (updatesRange || updatesSurfaceMesh)
    {
        m_surfaceInitialView = scene.surfaceInitialView;
    }
    if (updatesRange || updatesPointCloud || updatesSurfaceMesh)
    {
        m_pointCloudInitialView = scene.pointCloudInitialView;
    }

    if (updatesRange)
    {
        if (activeRangeUpdated)
        {
            m_sceneState.rangeFrame = std::move(scene.rangeFrame);
            if (!updatesPointCloud)
            {
                m_pointCloudData.reset();
                m_pointCloudPointCount = 0;
            }
            if (!activeSurfaceMeshUpdated)
            {
                m_surfaceDisplaySource = SurfaceDisplaySource::RangeFrame;
            }
            if (!rangeFrameHasChannel(*m_sceneState.rangeFrame, m_activeChannel))
            {
                m_activeChannel = RangeFrameChannel::Range;
            }
        }
        else
        {
            m_sceneState.rangeFrame.reset();
            if (m_surfaceDisplaySource == SurfaceDisplaySource::RangeFrame)
            {
                m_surfaceDisplaySource = SurfaceDisplaySource::None;
            }
            m_surfaceInitialView.reset();
            if (!updatesPointCloud)
            {
                m_pointCloudData.reset();
                m_pointCloudPointCount = 0;
            }
        }
    }

    if (updatesPointCloud)
    {
        if (scene.pointCloud.has_value() && scene.pointCloud->isValid())
        {
            m_pointCloudPointCount = scene.pointCloud->xyz.size() / 3U;
            m_pointCloudData = std::move(scene.pointCloud);
        }
        else
        {
            m_pointCloudData.reset();
            m_pointCloudPointCount = 0;
            m_pointCloudInitialView.reset();
        }
    }

    if (updatesSurfaceMesh)
    {
        if (activeSurfaceMeshUpdated)
        {
            m_surfaceMeshPointCount = scene.surfaceMesh->xyz.size() / 3U;
            m_surfaceMeshTriangleCount = scene.surfaceMesh->triangles.size() / 3U;
            m_surfaceDisplaySource = SurfaceDisplaySource::SurfaceMesh;
            m_surfaceMeshData = std::move(scene.surfaceMesh);
            m_hasLiveSurfaceMeshData = false;
        }
        else
        {
            m_surfaceMeshData.reset();
            m_hasLiveSurfaceMeshData = false;
            if (m_surfaceDisplaySource == SurfaceDisplaySource::SurfaceMesh)
            {
                m_surfaceDisplaySource = SurfaceDisplaySource::None;
            }
            m_surfaceInitialView.reset();
            m_surfaceMeshPointCount = 0;
            m_surfaceMeshTriangleCount = 0;
        }
    }

    if (updatesImage || updatesRange)
    {
        // A scene patch can replace an accepted 2D payload without changing
        // the selected display mode. Advance the analysis identity for every
        // set/clear of image or RangeFrame data, including mixed scenes.
        (void)advanceMeasurementGeneration(m_imageBackend->activeSource());
    }

    if (activeImageUpdated || activeRangeUpdated || activePointCloudUpdated || activeSurfaceMeshUpdated)
    {
        noteViewInput();
    }

    const bool preferredModeSupported = m_displayModePreference.has_value()
        && sceneSupportsDisplayMode(*m_displayModePreference);
    if (preferredModeSupported)
    {
        m_displayMode = *m_displayModePreference;
    }
    else if (activeSurfaceMeshUpdated)
    {
        m_displayMode = GraphicsDisplayMode::Surface3D;
    }
    else if (activePointCloudUpdated && !activeRangeUpdated)
    {
        m_displayMode = GraphicsDisplayMode::PointCloud3D;
    }
    else if (activeRangeUpdated)
    {
        switch (previousMode)
        {
        case GraphicsDisplayMode::Range2D:
        case GraphicsDisplayMode::Surface3D:
        case GraphicsDisplayMode::PointCloud3D:
            m_displayMode = previousMode;
            break;

        case GraphicsDisplayMode::Image2D:
            // A newly arriving organized frame with renderable X/Y/Z is a 3D
            // measurement, not merely a 2D Range preview.  Keep Range2D as
            // an explicit user-selectable view and preserve an already
            // selected mode on subsequent live frames.
            m_displayMode = hasValidImage(m_sceneState)
                ? GraphicsDisplayMode::Image2D
                : (canBuildPointCloudFromRangeFrame()
                    ? GraphicsDisplayMode::Surface3D
                    : GraphicsDisplayMode::Range2D);
            break;
        }
    }
    else if (activeImageUpdated)
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
    }
    else if (!sceneSupportsDisplayMode(m_displayMode))
    {
        m_displayMode = fallbackDisplayMode();
    }

    // A RangeFrame can be valid for the 2D Range view while still lacking
    // physical X/Y coordinates.  Do not carry a previously selected Surface
    // mode into that frame: the VTK path requires renderable 3D coordinates.
    if (!sceneSupportsDisplayMode(m_displayMode))
    {
        m_displayMode = fallbackDisplayMode();
    }

    if (hadPayload && previousMode == m_displayMode && currentDisplayHasPayload())
    {
        switch (m_displayMode)
        {
        case GraphicsDisplayMode::Image2D:
            if (activeImageUpdated && hasValidImage(m_sceneState))
            {
                m_imageBackend->setImage(*m_sceneState.image, m_imageSourcePixelText);
            }
            break;

        case GraphicsDisplayMode::Range2D:
            if (activeRangeUpdated && hasValidRangeFrame(m_sceneState))
            {
                m_imageBackend->setRangeFrame(*m_sceneState.rangeFrame, m_activeChannel);
            }
            break;

        case GraphicsDisplayMode::Surface3D:
            if (activeSurfaceMeshUpdated && hasSurfaceMeshData(m_surfaceMeshData))
            {
                m_vtkBackend->setInitialViewHint(m_surfaceInitialView);
                presentSurfaceMesh(*m_surfaceMeshData, false);
            }
            else if (activeRangeUpdated && canBuildPointCloudFromRangeFrame())
            {
                m_vtkBackend->setInitialViewHint(m_surfaceInitialView);
                presentSurfaceFromRangeFrame(*m_sceneState.rangeFrame, false);
            }
            break;

        case GraphicsDisplayMode::PointCloud3D:
            if (activePointCloudUpdated && m_pointCloudData.has_value())
            {
                m_vtkBackend->setInitialViewHint(m_pointCloudInitialView);
                presentPointCloud(*m_pointCloudData, false);
            }
            else if (activeRangeUpdated && canBuildPointCloudFromRangeFrame())
            {
                applyPointCloudFromRangeFrame(false);
            }
            else if (activeSurfaceMeshUpdated && canBuildPointCloudFromSurfaceMesh())
            {
                applyPointCloudFromSurfaceMesh(false);
            }
            break;
        }

        const bool availabilityChanged = previousHasImage != hasValidImage(m_sceneState)
            || previousHasRange != hasValidRangeFrame(m_sceneState)
            || previousHasPointCloud != hasPointCloudData()
            || previousHasSurfaceMesh != hasSurfaceMeshPayload();
        const bool rangeChannelAvailabilityChanged = hasValidRangeFrame(m_sceneState)
            && (previousHasIntensity != rangeFrameHasChannel(*m_sceneState.rangeFrame, RangeFrameChannel::Intensity)
                || previousHasConfidence != rangeFrameHasChannel(*m_sceneState.rangeFrame, RangeFrameChannel::Confidence));
        if (availabilityChanged || rangeChannelAvailabilityChanged)
        {
            updateModeActions();
        }

        if (m_displayMode == GraphicsDisplayMode::Image2D
            || m_displayMode == GraphicsDisplayMode::Range2D)
        {
            m_chrome->setSaveImageEnabled(has2DData() || has3DData());
        }
        const bool pointCloudHotFrame = m_displayMode == GraphicsDisplayMode::PointCloud3D
            && (activePointCloudUpdated || activeRangeUpdated || activeSurfaceMeshUpdated)
            && !availabilityChanged
            && !rangeChannelAvailabilityChanged;
        if (!pointCloudHotFrame)
        {
            refreshStatusBar();
        }
        return;
    }

    refreshVisibleBackend();
}

bool GraphicsEngine::setDisplayModeInternal(const GraphicsDisplayMode mode,
                                             const bool rememberPreference)
{
    switch (mode)
    {
    case GraphicsDisplayMode::Image2D:
        if (!hasImageDisplayResource())
        {
            return false;
        }
        break;
    case GraphicsDisplayMode::Range2D:
        if (!hasValidRangeFrame(m_sceneState))
        {
            return false;
        }
        break;
    case GraphicsDisplayMode::Surface3D:
        if (!sceneSupportsDisplayMode(GraphicsDisplayMode::Surface3D))
        {
            return false;
        }
        break;
    case GraphicsDisplayMode::PointCloud3D:
        if (!hasPointCloudData())
        {
            return false;
        }
        break;
    }

    if (rememberPreference)
    {
        m_displayModePreference = mode;
    }

    if (m_displayMode == mode)
    {
        return true;
    }

    const GraphicsDisplayMode previousMode = m_displayMode;
    m_displayMode = mode;
    refreshVisibleBackend();
    if (previousMode != m_displayMode)
    {
        emit displayModeChanged(m_displayMode);
    }

    return true;
}

void GraphicsEngine::setDisplayMode(const GraphicsDisplayMode mode)
{
    setDisplayModeInternal(mode, true);
}

void GraphicsEngine::setActiveChannel(const RangeFrameChannel channel)
{
    if (m_activeChannel == channel)
    {
        return;
    }
    if (hasValidRangeFrame(m_sceneState) && !rangeFrameHasChannel(*m_sceneState.rangeFrame, channel))
    {
        return;
    }

    m_activeChannel = channel;
    if (m_displayMode == GraphicsDisplayMode::Range2D)
    {
        if (hasValidRangeFrame(m_sceneState))
        {
            m_imageBackend->setRangeFrame(*m_sceneState.rangeFrame, m_activeChannel);
        }
        updateModeActions();
        refreshStatusBar();
    }
}

void GraphicsEngine::setColorView(const ImageColorView view)
{
    if (m_displayMode == GraphicsDisplayMode::Image2D && m_imageBackend->hasAnyDisplayableImage())
    {
        if (ColorLayerCatalog::sameView(m_imageBackend->colorView(), view))
        {
            return;
        }
        m_imageBackend->setColorView(view);
        m_chrome->updateColorViewState(m_imageBackend->colorLayerModel(),
                                       m_imageBackend->colorView(),
                                       m_imageBackend->hasColorLayerView());
        refreshStatusBar();
    }
    else if (m_displayMode == GraphicsDisplayMode::Range2D && hasValidRangeFrame(m_sceneState))
    {
        m_imageBackend->setColorView(view);
        updateModeActions();
        refreshStatusBar();
    }
}

void GraphicsEngine::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    m_displayOptions = options;

    m_imageBackend->setDisplayOptions(options);
    m_analysisPanelManager->setLengthDisplayUnit(options.lengthDisplayUnit);
    applyGlobalRainbowRange();
    m_settingsPanel->setOptions(m_displayOptions,
                                m_rangeDisplayOptions,
                                m_surfaceRenderOptions,
                                m_pointCloudRenderOptions);
    refreshStatusBar();
}

void GraphicsEngine::clearData()
{
    if (thread() != QThread::currentThread())
    {
        QMetaObject::invokeMethod(this, [this]()
        {
            clearData();
        }, Qt::BlockingQueuedConnection);
        return;
    }

    (void)advanceMeasurementGeneration(QString());
    const bool modeChanged = (m_displayMode != GraphicsDisplayMode::Image2D);
    ++m_fileLoadSerial;
    m_sceneState = {};
    m_displayMode = GraphicsDisplayMode::Image2D;
    m_hasStandaloneSurfaceGeometryData = false;
    m_hasStandalonePointCloudGeometryData = false;
    m_pointCloudData.reset();
    m_hasLiveSurfaceMeshData = false;
    m_pointCloudPointCount = 0;
    m_surfaceMeshData.reset();
    m_surfaceDisplaySource = SurfaceDisplaySource::None;
    m_surfaceInitialView.reset();
    m_pointCloudInitialView.reset();
    m_surfaceMeshPointCount = 0;
    m_surfaceMeshTriangleCount = 0;
    m_pointerStatusText.clear();
    m_imageSourcePixelText.clear();
    m_imageBackend->clearData();
    m_vtkBackend->clearData();
    m_viewRateSamples.clear();
    m_cachedFpsText.clear();
    m_lastFpsRefreshMs = -1;
    refreshVisibleBackend();
    if (modeChanged)
    {
        emit displayModeChanged(m_displayMode);
    }
}

void GraphicsEngine::resetView()
{
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        || m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        m_vtkBackend->resetView();
    }
    else
    {
        m_imageBackend->resetView(m_displayOptions);
    }
}

void GraphicsEngine::setSurfaceRenderOptions(const SurfaceRenderOptions& options)
{
    m_surfaceRenderOptions = options;
    applyGlobalRainbowRange();
    m_settingsPanel->setOptions(m_displayOptions,
                                m_rangeDisplayOptions,
                                m_surfaceRenderOptions,
                                m_pointCloudRenderOptions);
    if (m_displayMode == GraphicsDisplayMode::Surface3D)
    {
        refreshStatusBar();
    }
}

const SurfaceRenderOptions& GraphicsEngine::surfaceRenderOptions() const noexcept
{
    return m_surfaceRenderOptions;
}

void GraphicsEngine::setPointCloudRenderOptions(const PointCloudRenderOptions& options)
{
    m_pointCloudRenderOptions = options;
    applyGlobalRainbowRange();
    m_settingsPanel->setOptions(m_displayOptions,
                                m_rangeDisplayOptions,
                                m_surfaceRenderOptions,
                                m_pointCloudRenderOptions);
    if (m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        refreshStatusBar();
    }
}

const PointCloudRenderOptions& GraphicsEngine::pointCloudRenderOptions() const noexcept
{
    return m_pointCloudRenderOptions;
}

void GraphicsEngine::setRangeDisplayOptions(const RangeImageDisplayOptions& options)
{
    m_rangeDisplayOptions = options;
    applyGlobalRainbowRange();
    m_settingsPanel->setOptions(m_displayOptions,
                                m_rangeDisplayOptions,
                                m_surfaceRenderOptions,
                                m_pointCloudRenderOptions);
}

const RangeImageDisplayOptions& GraphicsEngine::rangeDisplayOptions() const noexcept
{
    return m_rangeDisplayOptions;
}

void GraphicsEngine::applyGlobalRainbowRange()
{
    const auto mode = m_displayOptions.rainbowRangeMode
            == GraphicsDisplayOptions::RainbowRangeMode::Manual
        ? ScalarRangeMode::Fixed
        : (m_displayOptions.rainbowRangeFirstFrame
               ? ScalarRangeMode::FirstFrame
               : ScalarRangeMode::FrameAuto);

    const auto apply = [this, mode](ColorMappingSettings& mapping)
    {
        mapping.colorMode = m_displayOptions.colorOptions.colorMode;
        mapping.scalarSource = m_displayOptions.colorOptions.scalarSource;
        mapping.scalarRangeMode = mode;
        mapping.rainbowRanges = m_displayOptions.rainbowManualRanges;
    };

    apply(m_rangeDisplayOptions);
    apply(m_surfaceRenderOptions);
    apply(m_pointCloudRenderOptions);
    m_imageBackend->setRangeDisplayOptions(m_rangeDisplayOptions);
    m_vtkBackend->setSurfaceRenderOptions(m_surfaceRenderOptions);
    m_vtkBackend->setPointCloudRenderOptions(m_pointCloudRenderOptions);
}

GraphicsDisplayMode GraphicsEngine::displayMode() const noexcept
{
    return m_displayMode;
}

RangeFrameChannel GraphicsEngine::activeChannel() const noexcept
{
    return m_activeChannel;
}

void GraphicsEngine::applyLightSurfacePolicy()
{
    QPalette windowPalette = this->palette();
    windowPalette.setColor(QPalette::Window, Qt::white);
    windowPalette.setColor(QPalette::Base, Qt::white);
    windowPalette.setColor(QPalette::AlternateBase, QColor(248, 248, 248));
    windowPalette.setColor(QPalette::Text, Qt::black);
    windowPalette.setColor(QPalette::WindowText, Qt::black);

    setPalette(windowPalette);
    setAutoFillBackground(true);

    m_chrome->applyPalette(windowPalette);
    m_imageBackend->setPalette(windowPalette);
    m_imageBackend->setAutoFillBackground(true);
}

void GraphicsEngine::refreshVisibleBackend()
{
    // Every public scene setter converges here. This function decides which
    // backend is visible and which payload is pushed into that backend.
    if (!m_lastSettingsPanelDisplayMode.has_value()
        || *m_lastSettingsPanelDisplayMode != m_displayMode)
    {
        m_settingsPanel->setActiveDisplayMode(m_displayMode);
        m_lastSettingsPanelDisplayMode = m_displayMode;
    }
    setPointerStatusText(QString());

    switch (m_displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        m_imageBackend->setSourceControlsAllowed(true);
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (hasValidImage(m_sceneState))
        {
            if (m_sceneState.nativeImage.has_value())
            {
                m_imageBackend->setImage(*m_sceneState.nativeImage, m_imageSourcePixelText);
            }
            else
            {
                m_imageBackend->setImage(*m_sceneState.image, m_imageSourcePixelText);
            }
        }
        else if (!hasImageDisplayResource())
        {
            m_imageBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::Range2D:
        m_imageBackend->setSourceControlsAllowed(false);
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (hasValidRangeFrame(m_sceneState))
        {
            m_imageBackend->setRangeFrame(*m_sceneState.rangeFrame, m_activeChannel);
        }
        else
        {
            m_imageBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::Surface3D:
        m_imageBackend->setSourceControlsAllowed(false);
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (m_surfaceDisplaySource == SurfaceDisplaySource::SurfaceMesh)
        {
            if (hasSurfaceMeshData(m_surfaceMeshData))
            {
                m_vtkBackend->setInitialViewHint(m_surfaceInitialView);
                presentSurfaceMesh(*m_surfaceMeshData);
            }
            else if (!m_hasLiveSurfaceMeshData)
            {
                m_vtkBackend->clearData();
            }
        }
        else if (m_surfaceDisplaySource == SurfaceDisplaySource::RangeFrame && hasValidRangeFrame(m_sceneState))
        {
            m_vtkBackend->setInitialViewHint(m_surfaceInitialView);
            presentSurfaceFromRangeFrame(*m_sceneState.rangeFrame);
        }
        else if (hasValidRangeFrame(m_sceneState))
        {
            m_vtkBackend->setInitialViewHint(m_surfaceInitialView);
            presentSurfaceFromRangeFrame(*m_sceneState.rangeFrame);
        }
        else if (hasSurfaceMeshData(m_surfaceMeshData))
        {
            m_vtkBackend->setInitialViewHint(m_surfaceInitialView);
            presentSurfaceMesh(*m_surfaceMeshData);
        }
        else if (!m_hasLiveSurfaceMeshData && !m_hasStandaloneSurfaceGeometryData)
        {
            m_vtkBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::PointCloud3D:
        m_imageBackend->setSourceControlsAllowed(false);
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (m_pointCloudData.has_value())
        {
            m_vtkBackend->setInitialViewHint(m_pointCloudInitialView);
            presentPointCloud(*m_pointCloudData);
        }
        else if (canBuildPointCloudFromRangeFrame())
        {
            applyPointCloudFromRangeFrame();
        }
        else if (canBuildPointCloudFromSurfaceMesh())
        {
            applyPointCloudFromSurfaceMesh();
        }
        else if (!m_hasStandalonePointCloudGeometryData)
        {
            m_vtkBackend->clearData();
        }
        break;
    }

    updateModeActions();
    rebuildToolBar();
    refreshStatusBar();
    applyViewportOnlyVisibility();

}

void GraphicsEngine::applyViewportOnlyVisibility()
{
    const bool chromeVisible = !m_viewportOnly;
    m_chrome->toolBar()->setVisible(chromeVisible);
    m_chrome->statusBar()->setVisible(chromeVisible);
    applySettingsPanelVisibility();
    m_analysisPanelManager->setVisibilitySuppressed(m_viewportOnly);
    if (m_viewportOnly)
    {
        m_imageBackend->sourceControlsWidget()->setVisible(false);
    }
}

void GraphicsEngine::rebuildToolBar()
{
    QList<QAction*> activeViewActions;
    if (m_displayMode == GraphicsDisplayMode::Image2D)
    {
        activeViewActions = {
            m_imageBackend->actionZoomIn(),
            m_imageBackend->actionZoomOut(),
            m_imageBackend->actionOriginal(),
            m_imageBackend->actionFit()
        };
    }
    else if (m_displayMode == GraphicsDisplayMode::Range2D)
    {
        activeViewActions = {
            m_imageBackend->actionZoomIn(),
            m_imageBackend->actionZoomOut(),
            m_imageBackend->actionOriginal(),
            m_imageBackend->actionFit()
        };
    }
    else if (m_displayMode == GraphicsDisplayMode::Surface3D || m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        activeViewActions = {
            m_vtkBackend->actionZoomIn(),
            m_vtkBackend->actionZoomOut(),
            m_vtkBackend->actionResetView(),
            m_vtkBackend->actionRotationSeparator(),
            m_vtkBackend->actionRotateLeft(),
            m_vtkBackend->actionRotateRight(),
            m_vtkBackend->actionRotateUp(),
            m_vtkBackend->actionRotateDown()
        };
    }

    m_chrome->rebuildToolBar(
        m_displayMode,
        has2DData() || has3DData(),
        activeViewActions,
        m_displayMode == GraphicsDisplayMode::Image2D
            ? m_imageBackend->sourceLayoutAction()
            : nullptr);
    refreshToolBarSummary();
}

void GraphicsEngine::updateModeActions()
{
    const bool hasImage = hasImageDisplayResource();
    const bool hasRange = hasValidRangeFrame(m_sceneState);
    const bool hasSurface = canBuildPointCloudFromRangeFrame()
        || m_hasStandaloneSurfaceGeometryData
        || hasSurfaceMeshPayload();
    const bool hasPointCloud = hasPointCloudData();

    m_chrome->updateModeAvailability(hasImage, hasRange, hasSurface, hasPointCloud);
    if (m_displayMode == GraphicsDisplayMode::Range2D && hasRange)
    {
        const RangeFrame& frame = *m_sceneState.rangeFrame;
        m_chrome->updateRangeChannelMenu(m_activeChannel,
                                         rangeFrameHasChannel(frame, RangeFrameChannel::Intensity),
                                         rangeFrameHasChannel(frame, RangeFrameChannel::Confidence),
                                         m_imageBackend->colorView(),
                                         true);
    }
    else
    {
        m_chrome->updateColorViewMenu(m_imageBackend->colorLayerModel(),
                                      m_imageBackend->colorView(),
                                      m_displayMode == GraphicsDisplayMode::Image2D
                                          && hasImage
                                          && m_imageBackend->hasColorLayerView());
    }

    m_chrome->setSaveImageEnabled(
        has2DData() || has3DData());
}

void GraphicsEngine::refreshStatusBar()
{
    const bool hasPayload = currentDisplayHasPayload();
    m_chrome->setNativeTileDisplayed(
        m_displayMode == GraphicsDisplayMode::Image2D
        && hasPayload
        && m_imageBackend->nativeTileDisplayed());
    m_chrome->setStatusTexts(displayModeText(),
                             colorViewText(),
                             statusSummaryText(),
                             hasPayload ? m_pointerStatusText : QString(),
                             zoomStatusText(),
                             fpsText());
}

bool GraphicsEngine::currentDisplayHasPayload() const noexcept
{
    switch (m_displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        return hasImageDisplayResource();
    case GraphicsDisplayMode::Range2D:
        return hasValidRangeFrame(m_sceneState);
    case GraphicsDisplayMode::Surface3D:
        return canBuildPointCloudFromRangeFrame()
            || m_hasStandaloneSurfaceGeometryData
            || hasSurfaceMeshPayload();
    case GraphicsDisplayMode::PointCloud3D:
        return hasPointCloudData();
    }

    return false;
}

bool GraphicsEngine::hasThreeDimensionalPayload() const noexcept
{
    return hasValidRangeFrame(m_sceneState)
        || m_pointCloudData.has_value()
        || m_hasStandaloneSurfaceGeometryData
        || m_hasStandalonePointCloudGeometryData
        || hasSurfaceMeshPayload();
}

bool GraphicsEngine::hasImageDisplayResource() const noexcept
{
    if (hasValidImage(m_sceneState))
    {
        return true;
    }

    // Named source images are intentionally backend-owned for compatibility.
    // A scene geometry payload suppresses that cache so stale image state cannot
    // make Image2D appear available after a scene replacement.
    return !hasThreeDimensionalPayload() && m_imageBackend->hasAnyDisplayableImage();
}

bool GraphicsEngine::acceptsScenePatch(const GraphicsScene3D& scene) const
{
    if (scene.updateMode != GraphicsScene3DUpdateMode::Patch)
    {
        return true;
    }

    // A resource cannot be both Set and Clear in one patch. Rejecting the
    // ambiguous operation keeps a malformed producer from partially mutating
    // a previously accepted frame.
    if ((scene.content & scene.clearContent) != GraphicsScene3DContent::None)
    {
        return false;
    }

    if (!m_sceneState.sceneMeta.has_value())
    {
        return true;
    }

    const GraphicsScene3DMeta& currentMeta = *m_sceneState.sceneMeta;
    if (!currentMeta.sourceName.empty()
        && !scene.meta.sourceName.empty()
        && currentMeta.sourceName != scene.meta.sourceName)
    {
        return false;
    }
    if (!currentMeta.cohortId.empty()
        && !scene.meta.cohortId.empty()
        && currentMeta.cohortId != scene.meta.cohortId)
    {
        return false;
    }
    if (!currentMeta.frameId.empty()
        && !scene.meta.frameId.empty()
        && currentMeta.frameId != scene.meta.frameId)
    {
        return false;
    }
    if (currentMeta.frameIndex != 0
        && scene.meta.frameIndex != 0
        && scene.meta.frameIndex < currentMeta.frameIndex)
    {
        return false;
    }

    return true;
}

bool GraphicsEngine::hasPointCloudData() const noexcept
{
    return m_pointCloudData.has_value()
        || m_hasStandalonePointCloudGeometryData
        || canBuildPointCloudFromRangeFrame()
        || canBuildPointCloudFromSurfaceMesh();
}

bool GraphicsEngine::canBuildPointCloudFromRangeFrame() const noexcept
{
    return m_sceneState.rangeFrame.has_value()
        && RangeFramePointCloudBuilder::canBuild(*m_sceneState.rangeFrame);
}

bool GraphicsEngine::canBuildPointCloudFromSurfaceMesh() const noexcept
{
    return hasSurfaceMeshData(m_surfaceMeshData);
}

bool GraphicsEngine::hasSurfaceMeshPayload() const noexcept
{
    return m_hasLiveSurfaceMeshData || hasSurfaceMeshData(m_surfaceMeshData);
}

bool GraphicsEngine::sceneSupportsDisplayMode(const GraphicsDisplayMode mode) const noexcept
{
    switch (mode)
    {
    case GraphicsDisplayMode::Image2D:
        return hasImageDisplayResource();
    case GraphicsDisplayMode::Range2D:
        return hasValidRangeFrame(m_sceneState);
    case GraphicsDisplayMode::Surface3D:
        return canBuildPointCloudFromRangeFrame()
            || m_hasStandaloneSurfaceGeometryData
            || hasSurfaceMeshPayload();
    case GraphicsDisplayMode::PointCloud3D:
        return hasPointCloudData();
    }

    return false;
}

GraphicsDisplayMode GraphicsEngine::fallbackDisplayMode() const noexcept
{
    if (hasImageDisplayResource())
    {
        return GraphicsDisplayMode::Image2D;
    }
    if (hasValidRangeFrame(m_sceneState))
    {
        return GraphicsDisplayMode::Range2D;
    }
    if (hasSurfaceMeshPayload() || m_hasStandaloneSurfaceGeometryData)
    {
        return GraphicsDisplayMode::Surface3D;
    }
    if (hasPointCloudData())
    {
        return GraphicsDisplayMode::PointCloud3D;
    }

    return GraphicsDisplayMode::Image2D;
}

void GraphicsEngine::noteViewInput(const QString& sourceId)
{
    if (!m_frameRateTimer.isValid())
    {
        m_frameRateTimer.start();
    }

    const qint64 nowMs = m_frameRateTimer.elapsed();
    std::deque<ViewRateSample>& samples = m_viewRateSamples[sourceId];
    samples.push_back({nowMs});

    // Keep only the recent cadence window so the statusbar reflects live input
    // rate instead of a long-running average that reacts too slowly.
    while (!samples.empty() && (nowMs - samples.front().timeMs) > 1000)
    {
        samples.pop_front();
    }
}

QString GraphicsEngine::statusSummaryText() const
{
    if (!currentDisplayHasPayload())
    {
        return {};
    }

    if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
    {
        return m_imageBackend->statusSummary();
    }
    if (m_displayMode == GraphicsDisplayMode::PointCloud3D && hasPointCloudData())
    {
        if (m_sceneState.rangeFrame.has_value()
            && m_sceneState.rangeFrame->xyCoordinateMode == RangeFrameXYCoordinateMode::ImagePixels)
        {
            return tr("%1 pts (1 µm pixel grid)").arg(m_pointCloudPointCount);
        }
        return tr("%1 pts").arg(m_pointCloudPointCount);
    }
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        && m_sceneState.rangeFrame.has_value()
        && m_sceneState.rangeFrame->xyCoordinateMode == RangeFrameXYCoordinateMode::ImagePixels)
    {
        return tr("%1x%2 (1 µm pixel grid)")
            .arg(m_sceneState.rangeFrame->width)
            .arg(m_sceneState.rangeFrame->height);
    }
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        && m_surfaceDisplaySource == SurfaceDisplaySource::SurfaceMesh
        && hasSurfaceMeshPayload())
    {
        return tr("%1 pts / %2 tris")
            .arg(m_surfaceMeshPointCount)
            .arg(m_surfaceMeshTriangleCount);
    }

    return m_vtkBackend->statusSummary();
}

QString GraphicsEngine::colorViewText() const
{
    if (m_displayMode == GraphicsDisplayMode::Range2D && hasValidRangeFrame(m_sceneState))
    {
        const QString colorMode = [&]()
        {
            switch (m_rangeDisplayOptions.colorMode)
            {
            case ColorMode::Automatic:
                return tr("Auto");
            case ColorMode::Original:
                return tr("RGB");
            case ColorMode::Rainbow:
                return tr("Rainbow");
            }

            return tr("Auto");
        }();
        switch (m_activeChannel)
        {
        case RangeFrameChannel::Range:
            return tr("Range / %1").arg(colorMode);
        case RangeFrameChannel::Intensity:
            return tr("Intensity / %1").arg(colorMode);
        case RangeFrameChannel::Confidence:
            return tr("Confidence / %1").arg(colorMode);
        }
    }

    if (m_displayMode != GraphicsDisplayMode::Image2D || !m_imageBackend->hasAnyDisplayableImage())
    {
        return {};
    }

    return m_imageBackend->colorViewText();
}

QString GraphicsEngine::zoomStatusText() const
{
    if ((m_displayMode != GraphicsDisplayMode::Image2D && m_displayMode != GraphicsDisplayMode::Range2D)
        || !m_imageBackend->hasDisplayableImage())
    {
        return {};
    }

    return tr("%1%").arg(QString::number(m_imageBackend->zoomPercent(), 'f', 0));
}

QString GraphicsEngine::fpsText()
{
    if (!currentDisplayHasPayload() || !m_frameRateTimer.isValid())
    {
        m_cachedFpsText.clear();
        m_lastFpsRefreshMs = -1;
        return {};
    }

    const qint64 nowMs = m_frameRateTimer.elapsed();
    const QString sourceId = m_displayMode == GraphicsDisplayMode::Image2D
        ? m_imageBackend->activeSource()
        : QString();
    auto sourceSamples = m_viewRateSamples.find(sourceId);
    if (sourceSamples == m_viewRateSamples.end())
    {
        m_cachedFpsText.clear();
        return {};
    }

    std::deque<ViewRateSample>& samples = sourceSamples.value();
    while (!samples.empty() && (nowMs - samples.front().timeMs) > 1000)
    {
        samples.pop_front();
    }

    if (m_lastFpsRefreshMs >= 0 && (nowMs - m_lastFpsRefreshMs) < 500)
    {
        return m_cachedFpsText;
    }

    m_lastFpsRefreshMs = nowMs;
    if (samples.size() < 2)
    {
        m_cachedFpsText.clear();
        return {};
    }

    const qint64 durationMs = samples.back().timeMs - samples.front().timeMs;
    if (durationMs <= 0)
    {
        m_cachedFpsText.clear();
        return {};
    }

    const double frames = static_cast<double>(samples.size() - 1);
    const double fps = frames * 1000.0 / static_cast<double>(durationMs);
    m_cachedFpsText = tr("FPS %1").arg(QString::number(fps, 'f', 1));
    return m_cachedFpsText;
}

void GraphicsEngine::refreshToolBarSummary()
{
    QString summaryText;
    if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
    {
        summaryText = m_imageBackend->statusSummary();
    }
    else
    {
        summaryText = statusSummaryText();
    }

    m_chrome->setToolbarSummary(displayModeText(), summaryText);
}

void GraphicsEngine::setPointerStatusText(const QString& text)
{
    if (m_pointerStatusText == text)
    {
        return;
    }

    m_pointerStatusText = text;
    refreshStatusBar();
}

void GraphicsEngine::openFileFromDialog()
{
    const QString imagePatterns = QStringLiteral("*.png *.jpg *.jpeg *.bmp *.tiff *.tif *.webp");
    const QString fileName = GraphicsEngineFileDialog::openFileName(
        this,
        tr("Load a file"),
        QDir::currentPath(),
        tr("Supported (%1 *.pg3d *.csv *.ply *.stl *.obj *.vtp *.vti *.vts);;"
           "Image (%1);;"
           "3D (*.pg3d *.csv *.ply *.stl *.obj *.vtp *.vti *.vts)").arg(imagePatterns));

    if (fileName.isEmpty())
    {
        return;
    }

    loadFile(fileName);
}

GraphicsScene3D GraphicsEngine::sceneSnapshotForSave() const
{
    GraphicsScene3D scene;
    scene.content = GraphicsScene3DContent::None;
    scene.meta = m_sceneState.sceneMeta.value_or(GraphicsScene3DMeta{});
    scene.meta.savedDisplayMode = m_displayMode;
    scene.surfaceInitialView = m_surfaceInitialView;
    scene.pointCloudInitialView = m_pointCloudInitialView;
    if (m_sceneState.rangeFrame.has_value() && m_sceneState.rangeFrame->isValid())
    {
        scene.rangeFrame = m_sceneState.rangeFrame;
        scene.content = scene.content | GraphicsScene3DContent::RangeFrame;
    }
    if (m_pointCloudData.has_value() && m_pointCloudData->isValid())
    {
        scene.pointCloud = m_pointCloudData;
        scene.content = scene.content | GraphicsScene3DContent::PointCloud;
    }
    if (m_surfaceMeshData.has_value() && m_surfaceMeshData->isValid())
    {
        scene.surfaceMesh = m_surfaceMeshData;
        scene.content = scene.content | GraphicsScene3DContent::SurfaceMesh;
    }
    if (m_hasStandalonePointCloudGeometryData)
    {
        if (const auto cloud = m_vtkBackend->currentPointCloudData(); cloud.has_value())
        {
            scene.pointCloud = cloud;
            scene.content = scene.content | GraphicsScene3DContent::PointCloud;
        }
    }
    if (m_hasStandaloneSurfaceGeometryData)
    {
        if (const auto mesh = m_vtkBackend->currentSurfaceMeshData(); mesh.has_value())
        {
            scene.surfaceMesh = mesh;
            scene.content = scene.content | GraphicsScene3DContent::SurfaceMesh;
        }
    }
    return scene;
}

QImage GraphicsEngine::sourceImageForSave() const
{
    if (m_sceneState.image.has_value() && !m_sceneState.image->isNull())
    {
        return *m_sceneState.image;
    }
    if (m_imageBackend->hasDisplayableImage())
    {
        const QImage image = m_imageBackend->analysisSourceImage();
        if (!image.isNull())
        {
            return image;
        }
    }
    return {};
}

QImage GraphicsEngine::imageForSave() const
{
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        || m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        return m_vtkBackend->captureImage();
    }
    if ((m_displayMode == GraphicsDisplayMode::Image2D
         || m_displayMode == GraphicsDisplayMode::Range2D)
        && m_imageBackend->hasDisplayableImage())
    {
        const QImage image = m_imageBackend->analysisSourceImage();
        if (!image.isNull())
        {
            return image;
        }
    }
    const QImage sourceImage = sourceImageForSave();
    return !sourceImage.isNull()
        ? sourceImage
        : (hasThreeDimensionalPayload() ? m_vtkBackend->captureImage() : QImage{});
}

void GraphicsEngine::saveCurrentData()
{
    const GraphicsScene3D scene = sceneSnapshotForSave();
    const QImage image = imageForSave();
    const QImage sourceImage = sourceImageForSave();
    const QImage companionImage = sourceImage.isNull()
        ? image
        : sourceImage;
    if (scene.content == GraphicsScene3DContent::None && image.isNull())
    {
        return;
    }

    QStringList filters;
    filters << tr("PG3D (Playground 3D Format) (*.pg3d)");
    if (!image.isNull())
    {
        const QString imageFilter = GraphicsImageFileWriter::saveFileFilter();
        if (!imageFilter.isEmpty())
        {
            filters << imageFilter;
        }
    }
    const bool hasPlyExport = scene.surfaceMesh.has_value()
        || scene.pointCloud.has_value()
        || (scene.rangeFrame.has_value() && canBuildPointCloudFromRangeFrame());
    if (hasPlyExport)
    {
        filters << tr("PLY (ASCII 3D) (*.ply)");
        filters << tr("VTP (VTK XML PolyData) (*.vtp)");
    }
    const bool hasRangeExport = scene.rangeFrame.has_value()
        && scene.rangeFrame->isValid()
        && RangeFramePointCloudBuilder::canBuild(*scene.rangeFrame);
    if (hasRangeExport)
    {
        filters << tr("VTS (VTK XML StructuredGrid) (*.vts)");
        if (scene.rangeFrame->xValues.empty() && scene.rangeFrame->yValues.empty()
            && std::isfinite(scene.rangeFrame->xScale)
            && std::isfinite(scene.rangeFrame->yScale)
            && scene.rangeFrame->xScale > 0.0 && scene.rangeFrame->yScale > 0.0)
        {
            filters << tr("VTI (VTK XML ImageData) (*.vti)");
        }
    }

    const QString selectedPath = GraphicsEngineFileDialog::saveFileName(
        this,
        tr("Save data"),
        QDir::current().filePath(QStringLiteral("untitled.pg3d")),
        filters.join(QStringLiteral(";;")));
    if (selectedPath.isEmpty())
    {
        return;
    }

    const QString extension = QFileInfo(selectedPath).suffix().toLower();
    GraphicsSceneFileIO::SaveResult sceneResult;
    GraphicsImageFileWriter::SaveResult imageResult;
    if (extension.isEmpty() || extension == QStringLiteral("pg3d"))
    {
        sceneResult = GraphicsSceneFileIO::savePG3D(scene, companionImage, selectedPath);
    }
    else if (extension == QStringLiteral("ply"))
    {
        sceneResult = GraphicsSceneFileIO::savePly(scene, selectedPath, m_displayMode);
    }
    else if (extension == QStringLiteral("vtp"))
    {
        sceneResult = GraphicsSceneFileIO::saveVtp(scene, selectedPath, m_displayMode);
    }
    else if (extension == QStringLiteral("vti"))
    {
        sceneResult = GraphicsSceneFileIO::saveVti(scene, selectedPath);
    }
    else if (extension == QStringLiteral("vts"))
    {
        sceneResult = GraphicsSceneFileIO::saveVts(scene, selectedPath);
    }
    else if (!image.isNull() && GraphicsImageFileWriter::isSupportedExtension(extension))
    {
        imageResult = GraphicsImageFileWriter::saveImage(image, selectedPath);
    }
    else
    {
        sceneResult.error = tr("The selected format is not available for the current data.");
    }

    const bool success = sceneResult.success || imageResult.success;
    const QString savedPath = sceneResult.success ? sceneResult.filePath : imageResult.filePath;
    const QString error = sceneResult.success ? QString{} : (sceneResult.error.isEmpty() ? imageResult.error : sceneResult.error);
    if (success)
    {
        GraphicsEngineMessageBox::information(
            this,
            tr("Data Saved"),
            tr("The data was saved to:\n%1").arg(savedPath));
    }
    else
    {
        GraphicsEngineMessageBox::critical(
            this,
            tr("Save Failed"),
            tr("Failed to save the data.\n%1").arg(error));
    }
    refreshStatusBar();
}

std::uint64_t GraphicsEngine::advanceMeasurementGeneration(const QString& sourceId)
{
    const QString key = canonicalAnalysisSourceId(sourceId);
    std::uint64_t& generation = m_measurementGenerations[key];
    if (generation < (std::numeric_limits<std::uint64_t>::max)())
    {
        ++generation;
    }
    return generation;
}

std::uint64_t GraphicsEngine::measurementGeneration(const QString& sourceId) const noexcept
{
    const auto it = m_measurementGenerations.constFind(canonicalAnalysisSourceId(sourceId));
    return it == m_measurementGenerations.cend() ? 0 : it.value();
}

std::optional<MeasurementSnapshot> GraphicsEngine::captureAnalysisSnapshot(
    const AnalysisRequest& request) const
{
    const QString sourceId = canonicalAnalysisSourceId(m_imageBackend->activeSource());
    const std::uint64_t generation = measurementGeneration(sourceId);
    const AnalysisSourceKind sourceKind = request.sourceKind.value_or(
        m_imageBackend->analysisSourceKind());
    if (sourceKind == AnalysisSourceKind::RangeFrame)
    {
        if (!m_sceneState.rangeFrame.has_value()
            || m_imageBackend->analysisSourceKind() != AnalysisSourceKind::RangeFrame)
        {
            return std::nullopt;
        }
        const RangeFrame& frame = *m_sceneState.rangeFrame;
        const std::optional<RangeFrameChannel> channel = request.rangeChannel.has_value()
            ? request.rangeChannel
            : m_imageBackend->analysisRangeChannel();
        if (!channel.has_value() || !rangeFrameHasChannel(frame, *channel))
        {
            return std::nullopt;
        }
        const QString sourceFormat = frame.sensorType.empty()
            ? QStringLiteral("RangeFrame")
            : QString::fromStdString(frame.sensorType);
        return MeasurementSnapshot::fromRangeFrame(
            sourceId,
            generation,
            frame,
            sourceFormat,
            channel);
    }

    if (m_imageBackend->analysisSourceKind() != AnalysisSourceKind::Image)
    {
        return std::nullopt;
    }

    const std::optional<GraphicsImage> nativeImage =
        m_imageBackend->analysisSourceNativeImage();
    if (nativeImage.has_value())
    {
        return MeasurementSnapshot::fromGraphicsImage(
            sourceId,
            generation,
            *nativeImage,
            m_imageSourcePixelText);
    }

    const QImage image = m_imageBackend->analysisSourceImage();
    if (!image.isNull())
    {
        return MeasurementSnapshot::fromImage(
            sourceId,
            generation,
            image,
            m_imageSourcePixelText);
    }

    return std::nullopt;
}

AnalysisData GraphicsEngine::calculateAnalysisData(
    const MeasurementSnapshot& snapshot,
    AnalysisRequest& request) const
{
    if (request.sourceKind.has_value()
        && *request.sourceKind != snapshot.kind)
    {
        throw std::runtime_error("The analysis request payload kind does not match its captured source.");
    }

    if (snapshot.kind == MeasurementSnapshotKind::RangeFrame
        && snapshot.rangeFrame.has_value())
    {
        const RangeFrame& frame = *snapshot.rangeFrame;
        if (!snapshot.rangeChannel.has_value()
            || !request.rangeChannel.has_value()
            || snapshot.rangeChannel != request.rangeChannel
            || !rangeFrameHasChannel(frame, *snapshot.rangeChannel))
        {
            throw std::runtime_error("The RangeFrame analysis field is not bound to the captured source.");
        }
        if (request.region.shape == AnalysisRegionShape::Rectangle
            && (request.region.width <= 0.0 || request.region.height <= 0.0))
        {
            request.region.center = QPointF((static_cast<double>(frame.width) - 1.0) / 2.0,
                                            (static_cast<double>(frame.height) - 1.0) / 2.0);
            request.region.width = static_cast<double>(frame.width);
            request.region.height = static_cast<double>(frame.height);
            request.region.angle = 0.0;
        }

        qInfo().nospace() << "[GraphicsEngine] Range analysis requested: mode="
                          << static_cast<int>(request.mode)
                          << ", channel=" << static_cast<int>(m_activeChannel)
                          << ", frame=" << frame.width << 'x' << frame.height
                          << ", center=" << request.region.center
                          << ", size=" << request.region.width << 'x' << request.region.height
                          << ", angle=" << request.region.angle
                          << ", generation=" << snapshot.generation;
        return AnalysisDataBuilder::fromRangeFrame(
            frame,
            *snapshot.rangeChannel,
            request,
            m_displayOptions.lengthDisplayUnit);
    }

    if (snapshot.kind == MeasurementSnapshotKind::Image
        && snapshot.nativeImage.has_value())
    {
        const GraphicsImage& image = *snapshot.nativeImage;
        if (request.region.shape == AnalysisRegionShape::Rectangle
            && (request.region.width <= 0.0 || request.region.height <= 0.0))
        {
            request.region.center = QPointF((static_cast<double>(image.width) - 1.0) / 2.0,
                                            (static_cast<double>(image.height) - 1.0) / 2.0);
            request.region.width = static_cast<double>(image.width);
            request.region.height = static_cast<double>(image.height);
            request.region.angle = 0.0;
        }
        return AnalysisDataBuilder::fromGraphicsImage(image, request);
    }

    if (snapshot.kind == MeasurementSnapshotKind::Image
        && snapshot.image.has_value())
    {
        const QImage& image = *snapshot.image;
        if (request.region.shape == AnalysisRegionShape::Rectangle
            && (request.region.width <= 0.0 || request.region.height <= 0.0))
        {
            request.region.center = QPointF((static_cast<double>(image.width()) - 1.0) / 2.0,
                                            (static_cast<double>(image.height()) - 1.0) / 2.0);
            request.region.width = static_cast<double>(image.width());
            request.region.height = static_cast<double>(image.height());
            request.region.angle = 0.0;
        }
        return AnalysisDataBuilder::fromImage(image, request);
    }

    throw std::runtime_error("The captured source payload is not valid for analysis.");
}

void GraphicsEngine::showAnalysisFromRequest(AnalysisRequest request)
{
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        || m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            std::nullopt,
            AnalysisErrorCode::UnsupportedSource,
            QStringLiteral("Standalone SurfaceMesh and PointCloud analysis is not defined.")));
        return;
    }

    const QString unsupportedReason = AnalysisDataBuilder::unsupportedReason(request);
    if (!unsupportedReason.isEmpty())
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            std::nullopt,
            AnalysisErrorCode::InvalidRequest,
            unsupportedReason));
        return;
    }

    const std::optional<MeasurementSnapshot> snapshot = captureAnalysisSnapshot(request);
    if (!snapshot.has_value())
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            std::nullopt,
            AnalysisErrorCode::EmptySource,
            QStringLiteral("No accepted 2D source is available for this analysis.")));
        return;
    }

    if (request.region.sourceId.trimmed().isEmpty())
    {
        request.region.sourceId = snapshot->sourceId;
    }
    else if (canonicalAnalysisSourceId(request.region.sourceId) != snapshot->sourceId)
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::UnsupportedSource,
            QStringLiteral("The requested source is not the active accepted source.")));
        return;
    }

    try
    {
        AnalysisData data = calculateAnalysisData(*snapshot, request);

        qInfo().nospace() << "[GraphicsEngine] Analysis calculated: mode="
                          << static_cast<int>(data.mode)
                          << ", series=" << data.series.size()
                          << ", statistics=" << data.statistics.size()
                          << ", generation=" << snapshot->generation;
        queueAnalysisResult(AnalysisCompatibilityAdapter::fromLegacy(
            std::move(data),
            request,
            *snapshot));
    }
    catch (const std::invalid_argument& exception)
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::InvalidRequest,
            QStringLiteral("Analysis request is unsupported: %1").arg(
                QString::fromUtf8(exception.what()))));
    }
    catch (const std::exception& exception)
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Analysis calculation failed: %1").arg(QString::fromUtf8(exception.what()))));
    }
    catch (...)
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Analysis calculation failed with an unknown error.")));
    }
}

void GraphicsEngine::recalculateHistogramFromPlot(const QUuid& resultId,
                                                  AnalysisRequest request)
{
    const AnalysisResultPtr sourceResult = [&]() -> AnalysisResultPtr
    {
        for (const AnalysisResultPtr& result : m_analysisResultStore.results())
        {
            if (result != nullptr && result->resultId == resultId)
            {
                return result;
            }
        }
        return nullptr;
    }();
    if (sourceResult == nullptr || sourceResult->mode != AnalysisMode::Histogram)
    {
        return;
    }

    const QString unsupportedReason = AnalysisDataBuilder::unsupportedReason(request);
    if (!unsupportedReason.isEmpty())
    {
        AnalysisResult result = AnalysisCompatibilityAdapter::error(
            request,
            std::nullopt,
            AnalysisErrorCode::InvalidRequest,
            unsupportedReason);
        result.parentResultId = resultId;
        queueAnalysisResult(std::move(result));
        return;
    }

    if (!request.sourceKind.has_value())
    {
        request.sourceKind = sourceResult->request.sourceKind.has_value()
            ? sourceResult->request.sourceKind
            : std::optional<AnalysisSourceKind>(sourceResult->source.kind);
    }
    if (!request.rangeChannel.has_value())
    {
        request.rangeChannel = sourceResult->request.rangeChannel.has_value()
            ? sourceResult->request.rangeChannel
            : sourceResult->source.rangeChannel;
    }

    const std::optional<MeasurementSnapshot> snapshot = captureAnalysisSnapshot(request);
    if (!snapshot.has_value())
    {
        AnalysisResult result = AnalysisCompatibilityAdapter::error(
            request,
            std::nullopt,
            AnalysisErrorCode::EmptySource,
            QStringLiteral("No accepted 2D source is available for Histogram recalculation."));
        result.parentResultId = resultId;
        queueAnalysisResult(std::move(result));
        return;
    }

    const AnalysisSourceKind expectedKind = sourceResult->request.sourceKind.value_or(sourceResult->source.kind);
    const std::optional<RangeFrameChannel> expectedChannel = sourceResult->request.rangeChannel.has_value()
        ? sourceResult->request.rangeChannel
        : sourceResult->source.rangeChannel;
    if (sourceResult->source.sourceId != snapshot->sourceId
        || sourceResult->source.generation != snapshot->generation
        || expectedKind != snapshot->kind
        || expectedChannel != snapshot->rangeChannel)
    {
        AnalysisResult result = AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::UnsupportedSource,
            QStringLiteral("The source frame changed; Histogram recalculation was not applied to a different frame."));
        result.parentResultId = resultId;
        queueAnalysisResult(std::move(result));
        return;
    }

    if (request.region.sourceId.trimmed().isEmpty())
    {
        request.region.sourceId = snapshot->sourceId;
    }
    else if (canonicalAnalysisSourceId(request.region.sourceId) != snapshot->sourceId)
    {
        AnalysisResult result = AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::UnsupportedSource,
            QStringLiteral("The requested Histogram source is not the accepted source of the original result."));
        result.parentResultId = resultId;
        queueAnalysisResult(std::move(result));
        return;
    }

    try
    {
        AnalysisData data = calculateAnalysisData(*snapshot, request);
        qInfo().nospace() << "[GraphicsEngine] Histogram recalculated: bins="
                          << (data.series.isEmpty() ? 0 : data.series.front().x.size())
                          << ", generation=" << snapshot->generation;
        AnalysisResult recalculated = AnalysisCompatibilityAdapter::fromLegacy(
            std::move(data),
            request,
            *snapshot,
            resultId);
        if (!sourceResult->source.fieldIds.isEmpty()
            && sourceResult->source.fieldIds != recalculated.source.fieldIds)
        {
            AnalysisResult result = AnalysisCompatibilityAdapter::error(
                request,
                snapshot,
                AnalysisErrorCode::UnsupportedSource,
                QStringLiteral("The source field changed; Histogram recalculation was not applied to a different field."));
            result.parentResultId = resultId;
            queueAnalysisResult(std::move(result));
            return;
        }
        queueAnalysisResult(std::move(recalculated));
    }
    catch (const std::invalid_argument& exception)
    {
        AnalysisResult result = AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::InvalidRequest,
            QStringLiteral("Histogram request is unsupported: %1").arg(
                QString::fromUtf8(exception.what())));
        result.parentResultId = resultId;
        queueAnalysisResult(std::move(result));
    }
    catch (const std::exception& exception)
    {
        AnalysisResult result = AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Histogram recalculation failed: %1").arg(QString::fromUtf8(exception.what())));
        result.parentResultId = resultId;
        queueAnalysisResult(std::move(result));
    }
    catch (...)
    {
        AnalysisResult result = AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Histogram recalculation failed with an unknown error."));
        result.parentResultId = resultId;
        queueAnalysisResult(std::move(result));
    }
}

void GraphicsEngine::queueAnalysisResult(AnalysisResult result)
{
    const AnalysisResultPtr published = m_analysisResultStore.append(std::move(result));

    // Opening an analysis tab changes the splitter layout. Queue that work so
    // a context-menu/overlay event finishes before it can resize the active
    // Range2D view or receive another live frame.
    QMetaObject::invokeMethod(this, [this, published]()
    {
        if (!m_analysisResultStore.contains(published->resultId))
        {
            qInfo().nospace() << "[GraphicsEngine] Skipping removed analysis result: result="
                              << published->resultId.toString(QUuid::WithoutBraces);
            return;
        }
        qInfo().nospace() << "[GraphicsEngine] Presenting analysis panel: mode="
                          << static_cast<int>(published->mode)
                          << ", state=" << static_cast<int>(published->state)
                          << ", result=" << published->resultId.toString(QUuid::WithoutBraces);
        m_analysisPanelManager->show(published);
        qInfo() << "[GraphicsEngine] Analysis panel presentation completed.";
    }, Qt::QueuedConnection);
}

void GraphicsEngine::updateLineProfileFromAnalysis(PlotViewWidget* const source, const QLine line)
{
    AnalysisRequest request;
    request.mode = AnalysisMode::LineProfile;
    const AnalysisResultPtr parentResult = [&]() -> AnalysisResultPtr
    {
        if (source == nullptr || source->analysisResultId().isNull())
        {
            return nullptr;
        }
        for (const AnalysisResultPtr& result : m_analysisResultStore.results())
        {
            if (result != nullptr && result->resultId == source->analysisResultId())
            {
                return result;
            }
        }
        return nullptr;
    }();
    request.colorView = parentResult != nullptr
        ? parentResult->request.colorView
        : m_imageBackend->colorView();
    const AnalysisRegionKey sourceKey = source == nullptr
        ? AnalysisRegionKey{canonicalAnalysisSourceId(m_imageBackend->activeSource()), 0}
        : source->analysisRegionKey();
    request.region.sourceId = sourceKey.sourceId.isEmpty()
        ? canonicalAnalysisSourceId(m_imageBackend->activeSource())
        : sourceKey.sourceId;
    request.region.id = sourceKey.regionId;
    request.region.shape = AnalysisRegionShape::Line;
    request.region.line = line;
    request.sourceKind = parentResult != nullptr && parentResult->request.sourceKind.has_value()
        ? parentResult->request.sourceKind
        : std::optional<AnalysisSourceKind>(m_imageBackend->analysisSourceKind());
    request.rangeChannel = parentResult != nullptr && parentResult->request.rangeChannel.has_value()
        ? parentResult->request.rangeChannel
        : m_imageBackend->analysisRangeChannel();

    const std::optional<MeasurementSnapshot> snapshot = captureAnalysisSnapshot(request);
    const std::optional<QUuid> parentResultId = source == nullptr || source->analysisResultId().isNull()
        ? std::nullopt
        : std::optional<QUuid>(source->analysisResultId());
    if (!snapshot.has_value())
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            std::nullopt,
            AnalysisErrorCode::EmptySource,
            QStringLiteral("No accepted 2D source is available for this line profile.")));
        return;
    }

    if (canonicalAnalysisSourceId(request.region.sourceId) != snapshot->sourceId)
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::UnsupportedSource,
            QStringLiteral("The line profile source is no longer the active accepted source.")));
        return;
    }

    try
    {
        AnalysisData data;
        if (snapshot->kind == MeasurementSnapshotKind::RangeFrame
            && snapshot->rangeFrame.has_value())
        {
            data = AnalysisDataBuilder::fromRangeFrame(
                *snapshot->rangeFrame,
                m_activeChannel,
                request,
                m_displayOptions.lengthDisplayUnit);
        }
        else if (snapshot->kind == MeasurementSnapshotKind::Image
                 && snapshot->nativeImage.has_value())
        {
            data = AnalysisDataBuilder::fromGraphicsImage(*snapshot->nativeImage, request);
        }
        else if (snapshot->kind == MeasurementSnapshotKind::Image
                 && snapshot->image.has_value())
        {
            data = AnalysisDataBuilder::fromImage(*snapshot->image, request);
        }
        else
        {
            queueAnalysisResult(AnalysisCompatibilityAdapter::error(
                request,
                snapshot,
                AnalysisErrorCode::EmptySource,
                QStringLiteral("The captured source payload is not valid for this line profile.")));
            return;
        }

        if (!data.region.line.isNull())
        {
            m_imageBackend->setLineProfileLine(data.region.sourceId, data.region.id, data.region.line);
        }
        queueAnalysisResult(AnalysisCompatibilityAdapter::fromLegacy(
            std::move(data),
            request,
            *snapshot,
            parentResultId));
    }
    catch (const std::exception& exception)
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Line profile calculation failed: %1").arg(QString::fromUtf8(exception.what()))));
    }
    catch (...)
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Line profile calculation failed with an unknown error.")));
    }
}

void GraphicsEngine::clearAnalysisResults()
{
    m_analysisPanelManager->closeAll();
    m_analysisResultStore.clear();
}

bool GraphicsEngine::has2DData() const noexcept
{
    return hasImageDisplayResource() || hasValidRangeFrame(m_sceneState);
}

bool GraphicsEngine::has3DData() const noexcept
{
    return hasValidRangeFrame(m_sceneState)
        || hasPointCloudData()
        || m_hasStandaloneSurfaceGeometryData
        || hasSurfaceMeshPayload();
}

QString GraphicsEngine::displayModeText() const
{
    switch (m_displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        return tr("Image");
    case GraphicsDisplayMode::Range2D:
        return tr("Range");
    case GraphicsDisplayMode::Surface3D:
        return tr("Surface");
    case GraphicsDisplayMode::PointCloud3D:
        return tr("PointCloud");
    }

    return tr("Unknown");
}
