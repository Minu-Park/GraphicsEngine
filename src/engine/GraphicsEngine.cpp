#include "GraphicsEngine.h"
#include "GraphicsDiagnosticBuffers.h"

#include "engine/backends/MultiSourceImageBackend.h"
#include "engine/backends/VtkViewBackend.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/color/ColorLayerCatalog.h"
#include "engine/analysis/AnalysisCompatibilityAdapter.h"
#include "engine/analysis/AnalysisSourceResolver.h"
#include "engine/analysis/AnalysisDataBuilder.h"
#include "engine/analysis/AnalysisPanelManager.h"
#include "engine/io/GraphicsInputFileLoader.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/io/GraphicsSaveFormatPlan.h"
#include "engine/GraphicsFileDialog.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/GraphicsMessageBox.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "engine/settings/GraphicsSettingsPanel.h"
#include "graphics/image/ImageViewWidget.h"
#include <cmath>
#include "graphics/plot/PlotViewWidget.h"

#include <QCoreApplication>
#include <QDir>
#include <QDebug>
#include <QLoggingCategory>
#include <QJsonDocument>
#include <QJsonObject>
Q_LOGGING_CATEGORY(graphicsDiagnosticLog, "diagnostics.GraphicsEngine", QtInfoMsg)

namespace {
/** @brief Emits semantic settings and tool events only when the consumer enables diagnostics. */
void logGraphicsDiagnostic(const QString& event, const QJsonObject& fields) {
    qCDebug(graphicsDiagnosticLog).noquote() << "@diagnostic " + QString::fromUtf8(QJsonDocument(
        QJsonObject{{"event", event}, {"fields", fields}}).toJson(QJsonDocument::Compact));
}
}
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
#include <QScopeGuard>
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
constexpr QEvent::Type kOrderedPresentationEventType =
    static_cast<QEvent::Type>(QEvent::User + 12);
constexpr std::size_t kOrderedPresentationCapacity = 1;

QVector<QString> analysisSourceFieldIds(const AnalysisData& data)
{
    QVector<QString> fieldIds;
    const auto append = [&fieldIds](const std::string& id)
    {
        const QString fieldId = QString::fromStdString(id);
        if (!fieldIds.contains(fieldId)) fieldIds.push_back(fieldId);
    };
    for (const AnalysisSeries& series : data.series) append(series.field.id);
    for (const AnalysisStatistics& statistic : data.statistics) append(statistic.field.id);
    std::sort(fieldIds.begin(), fieldIds.end());
    return fieldIds;
}

/** @brief Reports admission samples that presentation counters already own. */
static bool presentationOutcomeIsCounterOnly(const char* outcome, const char* reason)
{
    if (QLatin1String(outcome) == QLatin1String("coalesced")
        && QLatin1String(reason) == QLatin1String("latest-only-replaced-by-newer-frame"))
        return true;
    return QLatin1String(outcome) == QLatin1String("skipped")
        && (QLatin1String(reason) == QLatin1String("target-hidden")
            || QLatin1String(reason) == QLatin1String("live-presentation-invalidated-before-commit"));
}

/**
 * @brief Records a non-presented outcome that is not already a presentation counter.
 *
 * LatestOnly replacement and a hidden target stay in GraphicsPresentationStats.
 * Those samples are not operational log records.
 */
void logPresentationDrop(const GraphicsPresentationFrame& frame, const char* outcome, const char* reason)
{
    if (QLatin1String(reason) == QLatin1String("invalid-graphics-frame")
        || QLatin1String(reason) == QLatin1String("source-frame-rejected"))
        qWarning().noquote() << "[GraphicsFrame]" << QString::fromStdString(frame.payload.validationFailureReason());
    if (presentationOutcomeIsCounterOnly(outcome, reason))
        return;
    qInfo().noquote() << QStringLiteral("[GraphicsEngine] outcome=%1 reason=%2 source=%3 sequence=%4 frameId=%5 images=%6 ranges=%7 pointClouds=%8 surfaces=%9")
        .arg(QString::fromLatin1(outcome), QString::fromLatin1(reason), QString::fromStdString(frame.sourceId))
        .arg(frame.frameSequence).arg(QString::fromStdString(frame.payload.metadata.frameId))
        .arg(frame.payload.images.size()).arg(frame.payload.ranges.size())
        .arg(frame.payload.pointClouds.size()).arg(frame.payload.surfaces.size());
}

/**
 * Wakes the GUI thread to present the next pending LatestOnly source. Frames
 * dropped by clear or re-registration are counted when dropped, so the event
 * carries no generation.
 */
class LatestPresentationEvent final : public QEvent
{
public:
    LatestPresentationEvent()
        : QEvent(kLatestPresentationEventType) {}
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
    Frame
};

struct FileLoadResult
{
    FileLoadKind kind = FileLoadKind::None;
    QImage image;
    GraphicsFrameFileLoadResult frameResult;
};

[[nodiscard]] bool hasSurfaceMeshData(const std::shared_ptr<const SurfaceMeshData>& mesh) noexcept
{
    return mesh != nullptr;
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
                const GraphicsDisplayOptions appliedDisplayOptions = displayOptions;
                applySettings(displayOptions, rangeOptions, surfaceOptions, pointCloudOptions);
                emit displayOptionsApplied(appliedDisplayOptions);
            });

    connect(m_settingsPanel, &GraphicsSettingsPanel::presentationStatsResetRequested, this, [this]()
    {
        resetPresentationStats();
        m_settingsPanel->setPresentationStats(presentationStats());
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
    connect(m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, this, [this](const QString& sourceId)
    {
        beginDisplayUpdate();
        const auto update = qScopeGuard([this] { endDisplayUpdate(); });
        if (m_namedImagePreviewActive)
        {
            const auto sourceFrame = m_sourceFrames.constFind(sourceId);
            if (sourceFrame != m_sourceFrames.cend() && (*sourceFrame)->hasImage())
            {
                m_currentFrame = *sourceFrame;
                m_sceneState.frameMetadata = m_currentFrame->metadata;
                activateFrameResource(QString::fromStdString(
                    m_currentFrame->images.front().descriptor.id));
                reconcileDisplayState();
            }
            m_cachedFpsText.clear();
            m_lastFpsRefreshMs = -1;
            m_pointerStatusText.clear();
            refreshLiveAnalysisAvailability();
            return;
        }
        // Image surfaces expose the same image tabs; other 3D modes keep their selection.
        const bool imageSurface = m_displayMode == GraphicsDisplayMode::Surface3D
            && resolveSurfaceDisplaySource() == SurfaceDisplaySource::ScalarImage;
        if (m_displayMode != GraphicsDisplayMode::Image2D
            && m_displayMode != GraphicsDisplayMode::Range2D && !imageSurface) return;
        if (m_activeFrameResourceId != sourceId)
        {
            activateFrameResource(sourceId);
            if (imageSurface) {
                reconcileDisplayState();
            }
        }
        m_cachedFpsText.clear();
        m_lastFpsRefreshMs = -1;
        m_pointerStatusText.clear();
        updateModeActions();
        refreshStatusBar();
        refreshLiveAnalysisAvailability();
    });
    connect(m_imageBackend,
            &MultiSourceImageBackend::analysisRegionChanged,
            this,
            &GraphicsEngine::handleLiveRegionChanged);
    connect(m_imageBackend,
            &MultiSourceImageBackend::analysisRegionRemoved,
            this,
            &GraphicsEngine::handleLiveRegionRemoved);
    connect(m_imageBackend, &MultiSourceImageBackend::activeImagePresented, this, [this]()
    {
        // Presentation finishes after conversion. Refresh mode/status text
        // so the first Mono window appears, but do not rebuild the toolbar.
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
            &GraphicsEngine::handleHistogramBinSettingsRequested);
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::plotLiveModeRequested,
            this,
            &GraphicsEngine::handleLivePlotModeRequested);
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::statisticsLiveModeRequested,
            this,
            &GraphicsEngine::handleLiveStatisticsModeRequested);
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::statisticsResultAppended,
            this,
            [this](const int firstRow, const AnalysisResultPtr& result)
            {
                if (result == nullptr || !result->isReady() || result->compatibilityData == nullptr)
                {
                    return;
                }
                const AnalysisData& data = *result->compatibilityData;
                const QString sourceId = AnalysisSourceResolver::canonicalSourceId(result->source.sourceId);
                const auto epochIt = m_queuedResultEpochs.find(result->resultId);
                const LiveBindingEpochs epochs = epochIt == m_queuedResultEpochs.end()
                    ? LiveBindingEpochs{sourceId,
                                        m_liveSourceEpochs.value(sourceId, 0),
                                        m_liveRegionEpochs.value(result->region.key(), 0),
                                        m_liveSourceRegistryEpoch}
                    : epochIt.value();
                if (epochIt != m_queuedResultEpochs.end()) m_queuedResultEpochs.erase(epochIt);
                for (int index = 0; index < data.statistics.size(); ++index)
                {
                    LiveAnalysisBinding binding;
                    binding.request = result->request;
                    binding.displayedRequest = result->request;
                    binding.sourceId = sourceId;
                    binding.sourceKind = result->source.kind;
                    binding.rangeChannel = result->source.rangeChannel;
                    binding.fieldId = QString::fromStdString(data.statistics[index].field.id);
                    binding.fieldIds = result->source.fieldIds;
                    binding.statisticsRow = firstRow + index;
                    binding.displayedGeneration = result->source.generation;
                    binding.sourceEpoch = epochs.sourceEpoch;
                    binding.regionEpoch = epochs.regionEpoch;
                    binding.sourceRegistryEpoch = epochs.sourceRegistryEpoch;
                    m_liveAnalysisBindings.push_back(std::move(binding));
                }
                m_analysisPanelManager->setStatisticsLiveControlsVisible(true);
                refreshLiveAnalysisAvailability();
            });
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::statisticsEntryRemoved,
            this,
            [this](const int row)
            {
                for (auto it = m_liveAnalysisBindings.begin(); it != m_liveAnalysisBindings.end();)
                {
                    if (it->statisticsRow == row)
                    {
                        it = m_liveAnalysisBindings.erase(it);
                    }
                    else
                    {
                        if (it->statisticsRow > row)
                        {
                            --it->statisticsRow;
                        }
                        ++it;
                    }
                }
                refreshLiveAnalysisAvailability();
            });
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::statisticsClearRequested,
            this,
            [this]()
            {
                m_liveAnalysisBindings.erase(
                    std::remove_if(m_liveAnalysisBindings.begin(), m_liveAnalysisBindings.end(),
                                   [](const LiveAnalysisBinding& binding)
                                   { return binding.statisticsRow >= 0; }),
                    m_liveAnalysisBindings.end());
                refreshLiveAnalysisAvailability();
            });
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::resultPresented,
            this,
            &GraphicsEngine::handleAnalysisPresented);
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
                    applyDisplayModeFallback();
                    noteViewInput();
                }
                else
                {
                    qWarning() << "GraphicsEngine geometry load failed; retaining the selected display mode.";
                }

                refreshVisibleBackend();
                if (success)
                {
                    resetView();
                }

                endLongTask();
            });
    // One worker keeps at most one derived build running (D4); the builder
    // itself opens an OpenMP team from that worker.
    m_pointCloudBuildPool.setMaxThreadCount(1);
    connect(&m_pointCloudBuildWatcher,
            &QFutureWatcher<DerivedPointCloudResult>::finished,
            this,
            [this]() { handlePointCloudBuildFinished(); });
    m_liveAnalysisPool.setMaxThreadCount(1);
    m_livePresentationResumeTimer = new QTimer(this);
    m_livePresentationResumeTimer->setSingleShot(true);
    m_livePresentationResumeTimer->setTimerType(Qt::PreciseTimer);
    connect(m_livePresentationResumeTimer, &QTimer::timeout, this, [this]()
    { finishLivePresentation(true); });
    connect(&m_liveAnalysisWatcher, &QFutureWatcher<QVector<LiveCalculation>>::finished,
            this, [this]() { finishLivePresentationCalculation(m_liveAnalysisWatcher.result()); });

    m_statusRefreshTimer->setInterval(500);
    connect(m_statusRefreshTimer, &QTimer::timeout, this, [this]()
    {
        refreshStatusBar();
        if (m_settingsPanel->isVisible())
        {
            m_settingsPanel->setPresentationStats(presentationStats());
        }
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
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        m_presentationDestroying = true;
    }
    // Releases blocked Strict waiters and Ordered producers. After this point
    // no worker call depends on the GUI event loop, so the drain below is
    // bounded by the time each call needs to observe shutdown and return.
    beginPresentationShutdown();

    // The ingress mutex and condition variable are members; they must outlive
    // every worker call that entered before destruction began.
    std::unique_lock<std::mutex> lock(m_presentationMutex);
    m_presentationQueueChanged.wait(lock, [this]()
    {
        return m_activeIngressCalls == 0U;
    });

    // QWidget tears down its children after this derived destructor body and
    // member teardown, before QObject performs its final disconnection pass.
    // Disconnect those callbacks now so they cannot mutate the already
    // destroyed m_liveAnalysisBindings vector during base-class destruction.
    lock.unlock();
    for (const LiveAnalysisBinding& binding : std::as_const(m_liveAnalysisBindings))
    {
        if (binding.plotDestroyedConnection)
        {
            QObject::disconnect(binding.plotDestroyedConnection);
        }
    }
    m_livePresentationResumeTimer->stop();
    disconnect(&m_liveAnalysisWatcher, nullptr, this, nullptr);
    m_liveAnalysisPool.waitForDone();
    m_liveAnalysisBindings.clear();
}

bool GraphicsEngine::enterIngressCall(const bool workerCall) const
{
    if (!workerCall)
    {
        return true;
    }
    std::lock_guard<std::mutex> lock(m_presentationMutex);
    if (m_presentationDestroying)
    {
        return false;
    }
    ++m_activeIngressCalls;
    return true;
}

void GraphicsEngine::exitIngressCall(const bool workerCall) const
{
    if (!workerCall)
    {
        return;
    }
    // Notify while holding the mutex. Once the count reaches zero, the
    // destructor may destroy the mutex and condition variable as soon as this
    // thread releases the lock, so nothing may touch them afterwards.
    std::lock_guard<std::mutex> lock(m_presentationMutex);
    if (m_activeIngressCalls > 0U)
    {
        --m_activeIngressCalls;
    }
    m_presentationQueueChanged.notify_all();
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
        m_settingsPanel->setPresentationStats(presentationStats());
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
    const bool imageFile = GraphicsInputFileLoader::isImageFile(filePath);
    if (!imageFile && !GraphicsSceneFileLoader::supportsFile(filePath))
    {
        // Reject before clearing so an unsupported selection keeps the scene.
        qWarning() << "GraphicsEngine cannot load the selected file format." << filePath;
        return;
    }

    // Loading a new file replaces the current scene instead of merging payloads.
    clearData();
    const std::uint64_t loadSerial = ++m_fileLoadSerial;

    beginLongTask(tr("Loading data..."));
    auto* watcher = new QFutureWatcher<FileLoadResult>(this);
    connect(watcher, &QFutureWatcher<FileLoadResult>::finished, this, [this, watcher, loadSerial]()
    {
        FileLoadResult result = watcher->result();
        watcher->deleteLater();
        if (loadSerial == m_fileLoadSerial
            && result.kind == FileLoadKind::Frame
            && result.frameResult.succeeded())
        {
            setFrame(std::move(result.frameResult.frame));
            if (result.frameResult.suggestedDisplayMode.has_value()
                && sceneSupportsDisplayMode(*result.frameResult.suggestedDisplayMode))
            {
                setDisplayModeInternal(*result.frameResult.suggestedDisplayMode, false);
            }
            resetView();
        }
        else if (loadSerial == m_fileLoadSerial)
        {
            qWarning() << "GraphicsEngine failed to load the selected file."
                       << result.frameResult.diagnostic;
        }
        endLongTask();
    });
    watcher->setFuture(QtConcurrent::run([filePath]()
    {
        FileLoadResult result;
        result.kind = FileLoadKind::Frame;
        result.frameResult = GraphicsInputFileLoader::isImageFile(filePath)
            ? GraphicsInputFileLoader::loadFrame(filePath)
            : GraphicsSceneFileLoader::load(filePath);
        return result;
    }));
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

    // A derived cloud still being built has not been rendered yet: park the
    // completion so a Strict producer waits for the derived render (D4).
    if (m_displayMode == GraphicsDisplayMode::PointCloud3D && pointCloudBuildInFlight())
    {
        m_pointCloudBuildCompletions.push_back(std::move(completion));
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

bool GraphicsEngine::applyPointCloudFromRangeFrame()
{
    if (!m_sceneState.canDerivePointCloud())
    {
        cancelPointCloudBuild();
        m_pointCloudPointCount = 0;
        return false;
    }

    DerivedPointCloudRequest request{m_sceneState.rangeFrame, ++m_pointCloudBuildGeneration};
    // Show progress only while nothing derived is visible (first build or a
    // mode switch); a live stream keeps the previous cloud on screen instead.
    if (!m_pointCloudBuildTaskActive && m_displayedPointCloudSource == nullptr)
    {
        m_pointCloudBuildTaskActive = true;
        beginLongTask(tr("Building point cloud..."));
    }
    if (m_pointCloudBuildRunning)
    {
        // Latest wins: a newer frame replaces the pending one, so the backlog
        // stays at one running and one pending build.
        m_pendingPointCloudBuild = std::move(request);
        return true;
    }

    startPointCloudBuild(std::move(request));
    return true;
}

void GraphicsEngine::startPointCloudBuild(DerivedPointCloudRequest request)
{
    // Cleared only by handlePointCloudBuildFinished(): QFuture reports
    // "finished" before the queued signal reaches the GUI thread.
    m_pointCloudBuildRunning = true;
    // The worker captures only the shared source grid, never the engine.
    m_pointCloudBuildWatcher.setFuture(QtConcurrent::run(
        &m_pointCloudBuildPool,
        [request = std::move(request)]()
        {
            DerivedPointCloudResult result;
            result.cloud = RangeFrameGeometryBuilder::buildPointCloud(
                *request.source, true, &result.rowPointStarts);
            result.source = request.source;
            result.generation = request.generation;
            return result;
        }));
}

void GraphicsEngine::handlePointCloudBuildFinished()
{
    m_pointCloudBuildRunning = false;
    // Move the result out: result() would copy the whole cloud on the GUI thread.
    QFuture<DerivedPointCloudResult> future = m_pointCloudBuildWatcher.future();
    DerivedPointCloudResult result = future.isValid() && future.resultCount() > 0
        ? future.takeResult()
        : DerivedPointCloudResult{};
    const bool current = result.generation == m_pointCloudBuildGeneration
        && m_displayMode == GraphicsDisplayMode::PointCloud3D
        && m_pointCloudData == nullptr
        && result.source == m_sceneState.rangeFrame;
    if (current)
    {
        if (result.cloud.isValid())
        {
            m_pointCloudPointCount = result.cloud.xyz.size() / 3U;
            m_displayedPointCloudSource = result.source;
            m_vtkBackend->setInitialViewHint(m_pointCloudInitialView);
            beginVtkRenderTask(tr("Displaying point cloud..."));
            // The source grid lets a 3D pick follow its row/column across frames.
            m_vtkBackend->setPointCloud(
                std::move(result.cloud), std::move(result.source), std::move(result.rowPointStarts));
        }
        else
        {
            // The newest frame has no valid point: show that, not an older cloud.
            qWarning() << "[GraphicsEngine] outcome=not-rendered stage=derived-point-cloud reason=no-valid-points generation="
                << result.generation;
            m_pointCloudPointCount = 0;
            m_displayedPointCloudSource.reset();
            m_vtkBackend->clearData();
        }
    }

    if (!current)
        qInfo() << "[GraphicsEngine] outcome=stale-discarded stage=derived-point-cloud reason=generation-mode-or-source-changed generation="
            << result.generation << "currentGeneration=" << m_pointCloudBuildGeneration;

    if (m_pendingPointCloudBuild.has_value())
    {
        DerivedPointCloudRequest next = std::move(*m_pendingPointCloudBuild);
        m_pendingPointCloudBuild.reset();
        startPointCloudBuild(std::move(next));
        return;
    }

    if (m_pointCloudBuildTaskActive)
    {
        m_pointCloudBuildTaskActive = false;
        endLongTask();
    }
    releasePointCloudBuildCompletions();
    if (current)
    {
        refreshStatusBar();
    }
}

void GraphicsEngine::cancelPointCloudBuild()
{
    // A running job cannot be interrupted; its result becomes stale and is
    // dropped by handlePointCloudBuildFinished().
    ++m_pointCloudBuildGeneration;
    if (m_pendingPointCloudBuild)
        qInfo() << "[GraphicsEngine] outcome=cancelled stage=derived-point-cloud reason=clear-mode-change-or-shutdown generation="
            << m_pendingPointCloudBuild->generation;
    m_pendingPointCloudBuild.reset();
    m_displayedPointCloudSource.reset();
}

bool GraphicsEngine::pointCloudBuildInFlight() const
{
    return m_pointCloudBuildRunning || m_pendingPointCloudBuild.has_value();
}

void GraphicsEngine::releasePointCloudBuildCompletions()
{
    auto completions = std::move(m_pointCloudBuildCompletions);
    m_pointCloudBuildCompletions.clear();
    for (auto& completion : completions)
    {
        // Routed again, so each completion waits for the next render of the
        // backend that is current now.
        whenPresentationFinished(std::move(completion));
    }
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

void GraphicsEngine::setFrame(const GraphicsFrame& frame)
{
    setFrame(GraphicsFrame(frame));
}

void GraphicsEngine::setFrame(GraphicsFrame&& frame)
{
    if (thread() != QThread::currentThread())
    {
        // Worker calls use bounded ingress instead of a blocking queued call:
        // shutdown releases them, and route/stat accounting applies.
        GraphicsPresentationFrame presentation;
        presentation.payload = std::move(frame);
        (void)submitPresentation(std::move(presentation), GraphicsPresentationPolicy::Strict);
        return;
    }

    if (!m_livePresentationCommitting && frame.isValid()) ++m_livePresentationEpoch;
    applyFrame(std::move(frame));
    if (!m_livePresentationCommitting) flushLiveAnalysis();
}

const GraphicsFrame& GraphicsEngine::currentFrame() const noexcept
{
    return *m_currentFrame;
}

std::shared_ptr<const GraphicsFrame> GraphicsEngine::currentFrameSnapshot() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    return m_currentFrame;
}

bool GraphicsEngine::currentFrameMetadataAppliesToResources() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    return m_currentFrame && (m_namedImagePreviewActive || m_sourceFrames.size() <= 1);
}

std::vector<GraphicsSourceDescriptor> GraphicsEngine::sources() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    return m_registeredSources;
}

std::shared_ptr<const GraphicsFrame> GraphicsEngine::sourceFrameSnapshot(const QString& sourceId) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    return m_sourceFrames.value(sourceId.trimmed());
}

std::shared_ptr<GraphicsFrame> GraphicsEngine::makeSourceRoot(const QString& sourceId, const GraphicsFrame& frame)
{
    const auto previous = m_sourceFrames.find(sourceId);
    if (previous != m_sourceFrames.end() && previous.value().use_count() == 1
        && previous.value().get() != &frame)
    {
        // Only the cache owns these vectors. Moving them to a fresh root keeps
        // weak observation identities distinct without reallocating every payload.
        auto root = std::make_shared<GraphicsFrame>(std::move(*previous.value()));
        *root = frame;
        return root;
    }
    return std::make_shared<GraphicsFrame>(frame);
}

bool GraphicsEngine::setActiveFrameResource(const QString& resourceId)
{
    beginDisplayUpdate();
    const auto update = qScopeGuard([this] { endDisplayUpdate(); });
    const std::string id = resourceId.toStdString();
    const auto matches = [&id](const auto& resource) { return resource.descriptor.id == id; };
    const bool isImage = std::any_of(m_currentFrame->images.begin(), m_currentFrame->images.end(), matches);
    const bool isRange = std::any_of(m_currentFrame->ranges.begin(), m_currentFrame->ranges.end(), matches);
    const bool isPointCloud = std::any_of(
        m_currentFrame->pointClouds.begin(), m_currentFrame->pointClouds.end(), matches);
    const bool isSurface = std::any_of(
        m_currentFrame->surfaces.begin(), m_currentFrame->surfaces.end(), matches);
    if (!isImage && !isRange && !isPointCloud && !isSurface) return false;

    const GraphicsDisplayMode resourceMode = isImage ? GraphicsDisplayMode::Image2D
        : (isRange ? GraphicsDisplayMode::Range2D
            : (isPointCloud ? GraphicsDisplayMode::PointCloud3D
                            : GraphicsDisplayMode::Surface3D));
    const bool modeChanged = m_displayMode != resourceMode;
    activateFrameResource(resourceId);
    // Apply the target mode filter before selecting its 2D page.
    (void)setDisplayModeInternal(resourceMode, true);
    if (!modeChanged)
    {
        requestDisplayRefresh(false, false);
    }
    updateModeActions();
    refreshStatusBar();
    return true;
}

QString GraphicsEngine::activeFrameResource() const
{
    return m_activeFrameResourceId;
}

bool GraphicsEngine::setSources(std::vector<GraphicsSourceDescriptor> sources)
{
    if (thread() != QThread::currentThread() || sources.empty()) return false;

    QHash<QString, QString> titles;
    QSet<unsigned int> indices;
    for (const GraphicsSourceDescriptor& source : sources)
    {
        const QString id = QString::fromStdString(source.id).trimmed();
        if (id.isEmpty() || titles.contains(id) || indices.contains(source.index)) return false;
        indices.insert(source.index);
        const QString title = QString::fromStdString(source.displayName).trimmed();
        titles.insert(id, title.isEmpty() ? id : title);
    }
    if (m_liveSourceRegistryEpoch < (std::numeric_limits<std::uint64_t>::max)())
    {
        ++m_liveSourceRegistryEpoch;
    }
    QSet<QString> registeredEpochs;
    for (const LiveAnalysisBinding& binding : std::as_const(m_liveAnalysisBindings))
    {
        if (registeredEpochs.contains(binding.sourceId)) continue;
        registeredEpochs.insert(binding.sourceId);
        std::uint64_t& epoch = m_liveSourceEpochs[binding.sourceId];
        if (epoch < (std::numeric_limits<std::uint64_t>::max)()) ++epoch;
    }
    refreshLiveAnalysisAvailability();
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_presentationShuttingDown) return false;
        cancelPendingPresentationsLocked("source-reregistration");
        ++m_presentationGeneration;
        m_registeredSourceTitles = titles;
        m_registeredSources = sources;
        updatePresentationQueueStatsLocked();
    }
    m_presentationQueueChanged.notify_all();
    m_sourceFrames.clear();
    resetScenePayload();
    m_namedImagePreviewActive = true;
    QVector<QPair<QString, QString>> backendSources;
    backendSources.reserve(static_cast<qsizetype>(sources.size()));
    for (const GraphicsSourceDescriptor& source : sources)
    {
        const QString id = QString::fromStdString(source.id).trimmed();
        backendSources.push_back({id, m_registeredSourceTitles.value(id)});
    }
    m_imageBackend->setSources(backendSources);
    m_imageBackend->setSourceControlsAllowed(m_registeredSourceTitles.size() > 1);
    if (m_livePresentationWork && m_livePresentationWork->applied)
        finishLivePresentation(false);
    return true;
}

bool GraphicsEngine::setSourceFrame(const QString& sourceId, const QString& sourceTitle,
                                  const GraphicsFrame& frame)
{
    const auto id = sourceId.trimmed();
    if (thread() != QThread::currentThread() || id.isEmpty() || !frame.isValid()
        || (!m_registeredSourceTitles.isEmpty() && !m_registeredSourceTitles.contains(id)))
    {
        const char* reason = thread() != QThread::currentThread() ? "wrong-gui-thread"
            : (id.isEmpty() ? "empty-source-id" : (!frame.isValid() ? "invalid-graphics-frame" : "source-not-registered"));
        qWarning().noquote() << "[GraphicsEngine] outcome=rejected reason=" << reason << "source=" << id
            << "frameId=" << QString::fromStdString(frame.metadata.frameId)
            << "validation=" << QString::fromStdString(frame.validationFailureReason());
        return false;
    }
    const auto imageOnly = [](const GraphicsFrame& value) {
        return value.images.size() == 1 && value.ranges.empty()
            && value.pointClouds.empty() && value.surfaces.empty();
    };
    bool allImages = imageOnly(frame);
    for (auto it = m_sourceFrames.cbegin(); it != m_sourceFrames.cend(); ++it)
        if (it.key() != id && !imageOnly(*it.value())) allImages = false;
    if (allImages) {
        if (!m_namedImagePreviewActive) {
            QVector<QPair<QString, QString>> sources;
            for (const auto& source : m_registeredSources) {
                const auto key = QString::fromStdString(source.id).trimmed();
                sources.push_back({key, m_registeredSourceTitles.value(key)});
            }
            m_imageBackend->setSources(sources);
            const auto sourceKeys = m_sourceFrames.keys();
            for (const auto& key : sourceKeys)
                if (key != id)
                    applyPreviewSourceRoot(key, m_registeredSourceTitles.value(key, key), m_sourceFrames.value(key));
        }
        return setPreviewSourceFrame(id, sourceTitle, frame);
    }
    const auto acceptedRoot = makeSourceRoot(id, frame);
    m_sourceFrames.insert(id, acceptedRoot);
    if (m_registeredSourceTitles.size() <= 1 && m_sourceFrames.size() == 1) {
        setFrame(frame);
        return true;
    }
    GraphicsFrame combined;
    // The assembled root has no common producer identity; original roots retain their metadata.
    auto keys = m_sourceFrames.keys();
    keys.sort();
    if (!m_registeredSources.empty()) {
        keys.clear();
        for (const auto& source : m_registeredSources) {
            const auto key = QString::fromStdString(source.id).trimmed();
            if (m_sourceFrames.contains(key)) keys.push_back(key);
        }
    }
    for (const auto& key : keys) {
        const auto& revision = *m_sourceFrames[key];
        const auto prefix = "source." + std::to_string(key.toUtf8().size()) + ":" + key.toStdString() + "/";
        const auto append = [&](const auto& resources, auto& destination) {
            for (auto resource : resources) {
                resource.descriptor.id = prefix + resource.descriptor.id;
                resource.descriptor.groupId = prefix + resource.descriptor.groupId;
                if (!resource.descriptor.registeredResourceId.empty())
                    resource.descriptor.registeredResourceId = prefix + resource.descriptor.registeredResourceId;
                resource.descriptor.displayName = m_registeredSourceTitles.value(key, key).toStdString()
                    + ": " + resource.descriptor.displayName;
                destination.push_back(std::move(resource));
            }
        };
        append(revision.images, combined.images);
        append(revision.ranges, combined.ranges);
        append(revision.pointClouds, combined.pointClouds);
        append(revision.surfaces, combined.surfaces);
    }
    const auto previousPrefix = m_sourceFrameUpdatePrefix;
    m_sourceFrameUpdatePrefix = QStringLiteral("source.%1:%2/").arg(id.toUtf8().size()).arg(id);
    const auto restorePrefix = qScopeGuard([this, previousPrefix] { m_sourceFrameUpdatePrefix = previousPrefix; });
    setFrame(std::move(combined));
    return true;
}

bool GraphicsEngine::setPreviewSourceFrame(const QString& sourceId,
                                           const QString& sourceTitle,
                                           const GraphicsFrame& frame)
{
    if (thread() != QThread::currentThread()
        || sourceId.trimmed().isEmpty()
        || (!m_registeredSourceTitles.isEmpty()
            && !m_registeredSourceTitles.contains(sourceId.trimmed()))
        || frame.images.size() != 1U
        || !frame.isValid()
        || frame.hasRangeFrame()
        || frame.hasPointCloud()
        || frame.hasSurfaceMesh())
    {
        qWarning().noquote() << "[GraphicsEngine] outcome=rejected reason=image-only-preview-contract source=" << sourceId
            << "images=" << frame.images.size() << "ranges=" << frame.ranges.size()
            << "pointClouds=" << frame.pointClouds.size() << "surfaces=" << frame.surfaces.size()
            << "validation=" << QString::fromStdString(frame.validationFailureReason());
        return false;
    }

    (void)advanceMeasurementGeneration(sourceId.trimmed());
    if (!m_livePresentationCommitting) ++m_livePresentationEpoch;
    applyPreviewSourceRoot(sourceId.trimmed(), sourceTitle, makeSourceRoot(sourceId.trimmed(), frame));
    if (!m_livePresentationCommitting) flushLiveAnalysis();
    return true;
}

void GraphicsEngine::applyPreviewSourceRoot(const QString& sourceId, const QString& sourceTitle,
                                           std::shared_ptr<GraphicsFrame> acceptedRoot)
{
    const auto& frame = *acceptedRoot;
    if (!m_namedImagePreviewActive)
    {
        resetScenePayload();
    }
    QElapsedTimer diagnosticTimer;
    if (m_diagnosticsEnabled) diagnosticTimer.start();
    const auto diagnosticFinish = qScopeGuard([this, &diagnosticTimer] {
        if (diagnosticTimer.isValid()) m_diagnosticApply.add(diagnosticTimer.nsecsElapsed() / 1000);
    });
    beginDisplayUpdate();
    const auto update = qScopeGuard([this] { endDisplayUpdate(); });

    m_namedImagePreviewActive = true;
    m_sourceFrames.insert(sourceId.trimmed(), acceptedRoot);
    m_imageBackend->setRangeSourcesVisible(false);
    m_imageBackend->setSourceControlsAllowed(true);
    const QString registeredTitle = m_registeredSourceTitles.value(sourceId.trimmed(), sourceTitle);
    m_imageBackend->setImage(frame.images.front().payload, sourceId, registeredTitle);
    noteViewInput(sourceId.trimmed());
    if (m_imageBackend->activeSource() == sourceId.trimmed()
        || (m_currentFrame->images.empty() && m_currentFrame->ranges.empty()))
    {
        m_currentFrame = acceptedRoot;
        m_sceneState.frameMetadata = frame.metadata;
        activateFrameResource(QString::fromStdString(frame.images.front().descriptor.id));
        reconcileDisplayState();
    }
    refreshLiveAnalysisForSource(sourceId.trimmed());
}

void GraphicsEngine::activateFrameResource(const QString& resourceId)
{
    if (m_currentFrame->images.empty() && m_currentFrame->ranges.empty()
        && m_currentFrame->pointClouds.empty() && m_currentFrame->surfaces.empty())
    {
        return;
    }

    const std::string id = resourceId.toStdString();
    const auto findById = [&id](const auto& resources)
        -> const typename std::decay_t<decltype(resources)>::value_type*
    {
        const auto it = std::find_if(resources.begin(), resources.end(), [&id](const auto& resource)
        {
            return resource.descriptor.id == id;
        });
        return it == resources.end() ? nullptr : &*it;
    };
    const GraphicsImageResource* image = findById(m_currentFrame->images);
    const GraphicsRangeResource* range = findById(m_currentFrame->ranges);
    const GraphicsPointCloudResource* cloud = findById(m_currentFrame->pointClouds);
    const GraphicsSurfaceResource* surface = findById(m_currentFrame->surfaces);
    if (image == nullptr && range == nullptr && cloud == nullptr && surface == nullptr)
    {
        return;
    }

    std::string groupId;
    const auto inheritGroup = [&groupId](const auto* resource)
    {
        if (resource != nullptr && groupId.empty())
        {
            groupId = resource->descriptor.groupId;
        }
    };
    inheritGroup(image);
    inheritGroup(range);
    inheritGroup(cloud);
    inheritGroup(surface);

    if (image != nullptr && !image->descriptor.registeredResourceId.empty())
    {
        const std::string& targetId = image->descriptor.registeredResourceId;
        const auto target = std::find_if(
            m_currentFrame->ranges.begin(), m_currentFrame->ranges.end(), [&targetId](const auto& resource)
            {
                return resource.descriptor.id == targetId;
            });
        if (target != m_currentFrame->ranges.end())
        {
            range = &*target;
            inheritGroup(range);
        }
    }
    if (range != nullptr && image == nullptr)
    {
        const auto registered = std::find_if(
            m_currentFrame->images.begin(), m_currentFrame->images.end(), [range](const auto& resource)
            {
                return resource.descriptor.registeredResourceId == range->descriptor.id;
            });
        if (registered != m_currentFrame->images.end())
        {
            image = &*registered;
            inheritGroup(image);
        }
    }

    const auto chooseGroup = [&groupId](const auto& resources)
        -> const typename std::decay_t<decltype(resources)>::value_type*
    {
        if (groupId.empty())
        {
            return nullptr;
        }
        const auto it = std::find_if(resources.begin(), resources.end(), [&groupId](const auto& resource)
        {
            return resource.descriptor.groupId == groupId;
        });
        return it == resources.end() ? nullptr : &*it;
    };
    if (image == nullptr) image = chooseGroup(m_currentFrame->images);
    if (range == nullptr) range = chooseGroup(m_currentFrame->ranges);
    if (cloud == nullptr) cloud = chooseGroup(m_currentFrame->pointClouds);
    if (surface == nullptr) surface = chooseGroup(m_currentFrame->surfaces);

    const auto resourceIdOf = [](const auto* resource)
    {
        return resource == nullptr
            ? QString{} : QString::fromStdString(resource->descriptor.id);
    };
    m_activeFrameResourceId = resourceId;
    m_activeImageResourceId = resourceIdOf(image);
    m_activeRangeResourceId = resourceIdOf(range);
    m_activePointCloudResourceId = resourceIdOf(cloud);
    m_activeSurfaceResourceId = resourceIdOf(surface);
    m_sceneState.nativeImage = image ? std::optional<GraphicsImage>(image->payload) : std::nullopt;
    // Aliasing pointers share ownership of m_currentFrame: no payload copy (GE-37).
    m_sceneState.rangeFrame = range
        ? std::shared_ptr<const RangeFrame>(m_currentFrame, &range->payload) : nullptr;
    m_pointCloudData = cloud
        ? std::shared_ptr<const PointCloudData>(m_currentFrame, &cloud->payload) : nullptr;
    m_surfaceMeshData = surface
        ? std::shared_ptr<const SurfaceMeshData>(m_currentFrame, &surface->payload) : nullptr;
    m_rangeInitialView = range ? range->initialView : std::nullopt;
    // A range-derived cloud uses its source range's view, as Surface3D does.
    m_pointCloudInitialView = cloud ? cloud->initialView : m_rangeInitialView;
    m_surfaceInitialView = surface ? surface->initialView
        : m_rangeInitialView;
    m_pointCloudPointCount = m_pointCloudData != nullptr
        ? m_pointCloudData->xyz.size() / 3U : 0U;
    m_surfaceMeshPointCount = m_surfaceMeshData != nullptr
        ? m_surfaceMeshData->xyz.size() / 3U : 0U;
    m_surfaceMeshTriangleCount = m_surfaceMeshData != nullptr
        ? m_surfaceMeshData->triangles.size() / 3U : 0U;
}

void GraphicsEngine::applyFrame(GraphicsFrame&& frame)
{
    QElapsedTimer diagnosticTimer;
    if (m_diagnosticsEnabled) diagnosticTimer.start();
    const auto diagnosticFinish = qScopeGuard([this, &diagnosticTimer] {
        if (diagnosticTimer.isValid()) m_diagnosticApply.add(diagnosticTimer.nsecsElapsed() / 1000);
    });
    beginDisplayUpdate();
    const auto update = qScopeGuard([this] { endDisplayUpdate(); });

    if (!frame.isValid())
    {
        qWarning().noquote() << "[GraphicsFrame] rejected by setFrame:"
            << QString::fromStdString(frame.validationFailureReason())
            << "frameId=" << QString::fromStdString(frame.metadata.frameId);
        return;
    }

    const std::shared_ptr<const GraphicsFrame> previousFrame = m_currentFrame;
    const bool hadPayload = currentDisplayHasPayload();
    const bool previousHasImage = m_sceneState.hasValidImage();
    const bool previousHasRange = m_sceneState.hasValidRangeFrame();
    const bool previousHasPointCloud = hasPointCloudData();
    const bool previousHasSurfaceMesh = hasSurfaceMeshPayload();
    const bool previousImageSurface = m_sceneState.canDeriveImageSurface();
    const bool previousHasIntensity = previousHasRange
        && m_sceneState.hasRangeChannel(RangeFrameChannel::Intensity);
    const bool previousHasConfidence = previousHasRange
        && m_sceneState.hasRangeChannel(RangeFrameChannel::Confidence);

    if (m_namedImagePreviewActive)
    {
        const QStringList previousPreviewSources = m_sourceFrames.keys();
        for (const QString& sourceId : previousPreviewSources)
        {
            invalidateLiveSource(sourceId);
        }
        m_namedImagePreviewActive = false;
        m_imageBackend->clearData();
    }

    m_currentFrame = std::make_shared<const GraphicsFrame>(std::move(frame));
    m_sceneState.frameMetadata = m_currentFrame->metadata;
    const QString previousResourceId = m_activeFrameResourceId;
    const auto hasResourceId = [this](const QString& id)
    {
        const std::string value = id.toStdString();
        const auto matches = [&value](const auto& resource)
        {
            return resource.descriptor.id == value;
        };
        return std::any_of(m_currentFrame->images.begin(), m_currentFrame->images.end(), matches)
            || std::any_of(m_currentFrame->ranges.begin(), m_currentFrame->ranges.end(), matches)
            || std::any_of(m_currentFrame->pointClouds.begin(), m_currentFrame->pointClouds.end(), matches)
            || std::any_of(m_currentFrame->surfaces.begin(), m_currentFrame->surfaces.end(), matches);
    };
    QString selectedResourceId;
    if (hasResourceId(previousResourceId))
    {
        selectedResourceId = previousResourceId;
    }
    else if (!m_currentFrame->images.empty())
    {
        selectedResourceId = QString::fromStdString(m_currentFrame->images.front().descriptor.id);
    }
    else if (!m_currentFrame->ranges.empty())
    {
        selectedResourceId = QString::fromStdString(m_currentFrame->ranges.front().descriptor.id);
    }
    else if (!m_currentFrame->pointClouds.empty())
    {
        selectedResourceId = QString::fromStdString(m_currentFrame->pointClouds.front().descriptor.id);
    }
    else
    {
        selectedResourceId = QString::fromStdString(m_currentFrame->surfaces.front().descriptor.id);
    }
    activateFrameResource(selectedResourceId);

    const QString preferred2DSource = m_displayMode == GraphicsDisplayMode::Range2D
        ? m_activeRangeResourceId
        : (m_displayMode == GraphicsDisplayMode::Image2D
            ? m_activeImageResourceId
            : (!m_activeImageResourceId.isEmpty()
                ? m_activeImageResourceId : m_activeRangeResourceId));
    m_imageBackend->setRangeSourcesVisible(m_displayMode == GraphicsDisplayMode::Range2D);
    m_imageBackend->beginSourceUpdate(preferred2DSource);
    for (const GraphicsImageResource& resource : m_currentFrame->images)
    {
        const QString id = QString::fromStdString(resource.descriptor.id);
        const QString title = resource.descriptor.displayName.empty()
            ? id : QString::fromStdString(resource.descriptor.displayName);
        m_imageBackend->setImage(resource.payload, id, title);
    }
    for (const GraphicsRangeResource& resource : m_currentFrame->ranges)
    {
        const QString id = QString::fromStdString(resource.descriptor.id);
        const QString title = resource.descriptor.displayName.empty()
            ? id : QString::fromStdString(resource.descriptor.displayName);
        m_imageBackend->setRangeFrame(
            std::shared_ptr<const RangeFrame>(m_currentFrame, &resource.payload),
            m_activeChannel, id, title);
    }
    m_imageBackend->endSourceUpdate();
    m_hasStandaloneSurfaceGeometryData = false;
    m_hasStandalonePointCloudGeometryData = false;
    m_hasLiveSurfaceMeshData = false;
    m_imageSourcePixelText.clear();

    for (const GraphicsImageResource& resource : m_currentFrame->images)
    {
        const auto id = QString::fromStdString(resource.descriptor.id);
        if (m_sourceFrameUpdatePrefix.isEmpty() || id.startsWith(m_sourceFrameUpdatePrefix))
            (void)advanceMeasurementGeneration(id);
    }
    for (const GraphicsRangeResource& resource : m_currentFrame->ranges)
    {
        const auto id = QString::fromStdString(resource.descriptor.id);
        if (m_sourceFrameUpdatePrefix.isEmpty() || id.startsWith(m_sourceFrameUpdatePrefix))
            (void)advanceMeasurementGeneration(id);
    }
    QSet<QString> acceptedSourceIds;
    for (const GraphicsImageResource& resource : m_currentFrame->images)
    {
        acceptedSourceIds.insert(QString::fromStdString(resource.descriptor.id));
    }
    for (const GraphicsRangeResource& resource : m_currentFrame->ranges)
    {
        acceptedSourceIds.insert(QString::fromStdString(resource.descriptor.id));
    }
    if (previousFrame != nullptr)
    {
        for (const GraphicsImageResource& resource : previousFrame->images)
        {
            const QString sourceId = QString::fromStdString(resource.descriptor.id);
            if (!acceptedSourceIds.contains(sourceId)) invalidateLiveSource(sourceId);
        }
        for (const GraphicsRangeResource& resource : previousFrame->ranges)
        {
            const QString sourceId = QString::fromStdString(resource.descriptor.id);
            if (!acceptedSourceIds.contains(sourceId)) invalidateLiveSource(sourceId);
        }
    }
    for (const QString& sourceId : acceptedSourceIds)
    {
        if (m_sourceFrameUpdatePrefix.isEmpty() || sourceId.startsWith(m_sourceFrameUpdatePrefix))
            refreshLiveAnalysisForSource(sourceId);
    }
    noteViewInput(viewInputSourceId());
    const GraphicsDisplayMode modeBeforeFallback = m_displayMode;
    reconcileDisplayState(false);

    const bool availabilityChanged = previousHasImage != m_sceneState.hasValidImage()
        || previousHasRange != m_sceneState.hasValidRangeFrame()
        || previousHasPointCloud != hasPointCloudData()
        || previousHasSurfaceMesh != hasSurfaceMeshPayload()
        || previousImageSurface != m_sceneState.canDeriveImageSurface();
    const bool rangeChannelAvailabilityChanged = m_sceneState.hasValidRangeFrame()
        && (previousHasIntensity != m_sceneState.hasRangeChannel(RangeFrameChannel::Intensity)
            || previousHasConfidence != m_sceneState.hasRangeChannel(RangeFrameChannel::Confidence));
    if (!hadPayload
        || availabilityChanged
        || rangeChannelAvailabilityChanged
        || modeBeforeFallback != m_displayMode)
    {
        m_displayChromePending = true;
    }
}

bool GraphicsEngine::submitPresentation(
    GraphicsPresentationFrame&& frame,
    const GraphicsPresentationPolicy policy)
{
    const bool workerCall = QThread::currentThread() != thread();
    if (!enterIngressCall(workerCall))
    {
        logPresentationDrop(frame, "rejected", "ingress-shutdown");
        return false;
    }
    const auto exitCall = qScopeGuard([this, workerCall]() { exitIngressCall(workerCall); });

    if (!frame.sourceId.empty())
    {
        const QString sourceId = QString::fromStdString(frame.sourceId);
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_registeredSourceTitles.isEmpty() || !m_registeredSourceTitles.contains(sourceId))
        {
            logPresentationDrop(frame, "rejected", "source-not-registered");
            return false;
        }
    }
    if (policy == GraphicsPresentationPolicy::LatestOnly)
    {
        bool postEvent = false;
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            if (m_presentationShuttingDown || QCoreApplication::instance() == nullptr)
            {
                logPresentationDrop(frame, "rejected", "shutdown-or-no-application");
                return false;
            }

            ++m_presentationStats.input;
            if (!frame.isRouteCurrent())
            {
                ++m_presentationStats.staleDiscarded;
                logPresentationDrop(frame, "stale-discarded", "route-invalidated-before-admission");
                return false;
            }
            const std::string sourceKey = frame.sourceId;
            const auto pending = m_latestPresentations.find(sourceKey);
            if (pending != m_latestPresentations.end())
            {
                // Replace in place: the source keeps its FIFO position, so a
                // fast source cannot jump ahead of sources already waiting.
                ++m_presentationStats.coalesced;
                logPresentationDrop(pending->second, "coalesced", "latest-only-replaced-by-newer-frame");
                pending->second = std::move(frame);
            }
            else
            {
                m_latestPresentations.emplace(sourceKey, std::move(frame));
                m_latestPresentationOrder.push_back(sourceKey);
            }
            updatePresentationQueueStatsLocked();
            if (!m_presentationPaused && !m_latestPresentationEventPosted)
            {
                m_latestPresentationEventPosted = true;
                postEvent = true;
            }
        }

        if (postEvent)
        {
            QCoreApplication::postEvent(
                this,
                new LatestPresentationEvent(),
                Qt::LowEventPriority);
        }
        return true;
    }

    if (policy == GraphicsPresentationPolicy::Ordered || (workerCall && policy == GraphicsPresentationPolicy::Strict))
    {
        if (QThread::currentThread() == thread())
        {
            std::deque<PendingPresentation> queued;
            std::optional<PendingPresentation> strict;
            bool deferred = false;
            {
                std::lock_guard<std::mutex> lock(m_presentationMutex);
                if (m_presentationShuttingDown)
                {
                    logPresentationDrop(frame, "rejected", "ordered-shutdown");
                    return false;
                }
                if (!frame.isRouteCurrent())
                {
                    ++m_presentationStats.input;
                    ++m_presentationStats.staleDiscarded;
                    logPresentationDrop(frame, "stale-discarded", "ordered-route-invalidated-before-admission");
                    return false;
                }
                if (m_presentationPaused)
                {
                    if (m_orderedPresentations.size() >= kOrderedPresentationCapacity)
                    {
                        // A GUI caller cannot block for capacity or overwrite an admitted frame.
                        logPresentationDrop(frame, "rejected", "gui-ordered-slot-full");
                        return false;
                    }
                    m_orderedPresentations.push_back({std::move(frame), nullptr});
                    deferred = true;
                }
                else if (!m_orderedPresentations.empty() && m_orderedPresentations.front().waiter)
                {
                    // Claim the older Strict frame and reserve its successor in the same slot.
                    // Keep ingress paused through its analysis and corresponding paint.
                    strict = std::move(m_orderedPresentations.front());
                    m_orderedPresentations.pop_front();
                    m_orderedPresentations.push_back({std::move(frame), nullptr});
                    m_presentationPaused = true;
                    m_preferLatestWake = true;
                    deferred = true;
                }
                else
                {
                    // Take earlier non-Strict frames. The old wake event clears its flag.
                    queued.swap(m_orderedPresentations);
                }
                ++m_presentationStats.input;
                updatePresentationQueueStatsLocked();
            }
            m_presentationQueueChanged.notify_all();

            if (strict)
            {
                applyPresentation(std::move(strict->frame), strict->waiter);
                if (!m_livePresentationWork)
                {
                    // Hidden, invalid or stale Strict input finishes without arming a paint.
                    std::lock_guard<std::mutex> lock(m_presentationMutex);
                    m_presentationPaused = false;
                }
            }
            if (deferred)
            {
                resumePresentationIngress();
                return true;
            }

            // GUI-thread one-shot/static submissions cannot wait for their own
            // event loop, so the backlog and this frame are applied directly.
            for (PendingPresentation& earlier : queued)
            {
                applyPresentation(std::move(earlier.frame), earlier.waiter, false);
            }
            applyPresentation(std::move(frame), nullptr, false);
            return true;
        }

        const auto waiter = policy == GraphicsPresentationPolicy::Strict
            ? std::make_shared<GraphicsPresentationWaiter>() : nullptr;
        bool postEvent = false;
        {
            using namespace std::chrono_literals;
            std::unique_lock<std::mutex> lock(m_presentationMutex);
            if (m_presentationShuttingDown || QCoreApplication::instance() == nullptr)
            {
                logPresentationDrop(frame, "rejected", "ordered-shutdown-or-no-application");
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
                ++m_presentationStats.cancelled;
                logPresentationDrop(frame, "cancelled", "shutdown-during-ordered-wait");
                return false;
            }
            if (!frame.isRouteCurrent())
            {
                ++m_presentationStats.staleDiscarded;
                logPresentationDrop(frame, "stale-discarded", "route-invalidated-during-ordered-wait");
                return false;
            }

            m_orderedPresentations.push_back({std::move(frame), waiter});
            if (waiter) m_activePresentationWaiters.insert(waiter.get());
            updatePresentationQueueStatsLocked();
            if (!m_presentationPaused && !m_orderedPresentationEventPosted)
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
        if (!waiter) return true;
        const bool presented = waiter->wait();
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            m_activePresentationWaiters.erase(waiter.get());
        }
        return presented;
    }

    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_presentationShuttingDown)
        {
            logPresentationDrop(frame, "rejected", "strict-shutdown");
            return false;
        }
        ++m_presentationStats.input;
        if (!frame.isRouteCurrent())
        {
            ++m_presentationStats.staleDiscarded;
            logPresentationDrop(frame, "stale-discarded", "strict-route-invalidated-before-admission");
            return false;
        }
    }

    if (QThread::currentThread() == thread())
    {
        applyPresentation(std::move(frame), nullptr, false);
        return true;
    }

    return false; // Worker Strict calls use the bounded Ordered slot above.

}

void GraphicsEngine::beginPresentationShutdown()
{
    const bool workerCall = QThread::currentThread() != thread();
    if (!enterIngressCall(workerCall))
    {
        return; // Destruction already performs the shutdown.
    }
    const auto exitCall = qScopeGuard([this, workerCall]() { exitIngressCall(workerCall); });

    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_presentationShuttingDown)
        {
            return;
        }

        m_presentationShuttingDown = true;
        cancelPendingPresentationsLocked("shutdown");
        ++m_presentationGeneration;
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
    const bool workerCall = QThread::currentThread() != thread();
    if (!enterIngressCall(workerCall))
    {
        return;
    }
    const auto exitCall = qScopeGuard([this, workerCall]() { exitIngressCall(workerCall); });

    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_presentationShuttingDown)
        {
            return;
        }
        cancelPendingPresentationsLocked("clear");
        ++m_presentationGeneration;
        generation = m_presentationGeneration;
    }
    m_presentationQueueChanged.notify_all();

    QMetaObject::invokeMethod(this, [this, generation]()
    {
        bool applyClear = false;
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            applyClear = !m_presentationShuttingDown
                && generation == m_presentationGeneration
                && m_latestPresentations.empty()
                && m_orderedPresentations.empty();
        }
        if (!applyClear)
        {
            return;
        }

        clearData();
    }, Qt::QueuedConnection);
}

void GraphicsEngine::cancelPendingPresentationsLocked(const char* reason)
{
    for (const auto& frame : m_orderedPresentations)
    {
        logPresentationDrop(frame.frame, "cancelled", reason);
        if (frame.waiter) frame.waiter->complete(false);
    }
    for (const auto& entry : m_latestPresentations)
        logPresentationDrop(entry.second, "cancelled", reason);
    m_presentationStats.cancelled += static_cast<std::uint64_t>(m_orderedPresentations.size())
        + static_cast<std::uint64_t>(m_latestPresentations.size());
    m_orderedPresentations.clear();
    m_latestPresentations.clear();
    m_latestPresentationOrder.clear();
    // Posted-event flags stay set: their queued wake events find empty queues
    // and clear the flags, so no redundant wake event is posted.
    updatePresentationQueueStatsLocked();
}

GraphicsPresentationStats GraphicsEngine::presentationStats() const
{
    const bool workerCall = QThread::currentThread() != thread();
    if (!enterIngressCall(workerCall))
    {
        return {};
    }
    const auto exitCall = qScopeGuard([this, workerCall]() { exitIngressCall(workerCall); });

    std::lock_guard<std::mutex> lock(m_presentationMutex);
    return m_presentationStats;
}

void GraphicsEngine::resetPresentationStats()
{
    const bool workerCall = QThread::currentThread() != thread();
    if (!enterIngressCall(workerCall))
    {
        return;
    }
    const auto exitCall = qScopeGuard([this, workerCall]() { exitIngressCall(workerCall); });

    std::lock_guard<std::mutex> lock(m_presentationMutex);
    m_presentationStats = {};
    updatePresentationQueueStatsLocked();
}

void GraphicsEngine::updatePresentationQueueStatsLocked()
{
    const std::uint64_t queueDepth =
        static_cast<std::uint64_t>(m_orderedPresentations.size())
        + static_cast<std::uint64_t>(m_latestPresentations.size());
    m_presentationStats.queueDepth = queueDepth;
    m_presentationStats.maxQueueDepth = std::max(
        m_presentationStats.maxQueueDepth,
        queueDepth);
}

bool GraphicsEngine::applyPresentationPayload(GraphicsPresentationFrame&& frame)
{
    if (!isVisible())
    {
        logPresentationDrop(frame, "skipped", "target-hidden");
        if (frame.onApplied)
        {
            frame.onApplied();
        }
        return false;
    }

    bool completionArmed = false;
    if (frame.payload.isValid())
    {
        if (frame.sourceId.empty())
        {
            setFrame(std::move(frame.payload));
            completionArmed = true;
        }
        else
        {
            const QString sourceId = QString::fromStdString(frame.sourceId);
            completionArmed = setSourceFrame(
                sourceId, m_registeredSourceTitles.value(sourceId), frame.payload);
            if (!completionArmed) logPresentationDrop(frame, "skipped", "source-frame-rejected");
        }
    }
    else
    {
        logPresentationDrop(frame, "skipped", "invalid-graphics-frame");
    }

    if (frame.onApplied)
    {
        frame.onApplied();
    }

    return completionArmed;
}

QVector<GraphicsEngine::LiveCalculation> GraphicsEngine::liveCalculationsForFrame(
    const GraphicsPresentationFrame& frame, const GraphicsFrame& root) const
{
    QVector<LiveCalculation> jobs;
    const QString source = QString::fromStdString(frame.sourceId);
    const auto imageOnly = [](const GraphicsFrame& value) {
        return value.images.size() == 1 && value.ranges.empty()
            && value.pointClouds.empty() && value.surfaces.empty();
    };
    bool preview = !source.isEmpty() && imageOnly(root);
    for (auto it = m_sourceFrames.cbegin(); preview && it != m_sourceFrames.cend(); ++it)
        if (it.key() != source && !imageOnly(*it.value())) preview = false;
    const QString prefix = !source.isEmpty() && m_registeredSources.size() > 1
        ? QStringLiteral("source.%1:%2/").arg(source.toUtf8().size()).arg(source) : QString{};
    for (const auto& binding : m_liveAnalysisBindings)
    {
        if (!binding.live || !liveBindingAvailable(binding)) continue;
        QString resourceId;
        const auto matches = [&](const QString& id, const std::size_t count)
        {
            if (preview) return binding.sourceId == source;
            return binding.sourceId == prefix + id
                || (source.isEmpty() && binding.sourceId == QStringLiteral("__default__") && count == 1);
        };
        if (binding.sourceKind == AnalysisSourceKind::Image)
        {
            for (const auto& image : root.images)
                if (matches(QString::fromStdString(image.descriptor.id), root.images.size()))
                    resourceId = QString::fromStdString(image.descriptor.id);
        }
        else
        {
            for (const auto& range : root.ranges)
                if (matches(QString::fromStdString(range.descriptor.id), root.ranges.size())
                    && binding.rangeChannel && rangeFrameHasChannel(range.payload, *binding.rangeChannel))
                    resourceId = QString::fromStdString(range.descriptor.id);
        }
        if (resourceId.isEmpty()) continue;
        LiveCalculation job;
        job.bindingId = binding.bindingId;
        job.resourceId = resourceId;
        job.request = binding.request;
        job.request.sourceKind = binding.sourceKind;
        job.request.rangeChannel = binding.rangeChannel;
        job.request.region.sourceId = binding.sourceId;
        if (job.request.region.id == 0 && job.request.region.shape == AnalysisRegionShape::Rectangle)
        {
            // Full-frame tools use the incoming dimensions, not those of the old display.
            job.request.region.width = job.request.region.height = 0;
        }
        else if (job.request.region.id != 0)
        {
            const auto regions = m_imageBackend->analysisRegions(binding.sourceId);
            const auto found = std::find_if(regions.cbegin(), regions.cend(), [&](const AnalysisRegion& region)
                { return region.id == job.request.region.id; });
            if (found == regions.cend()) continue;
            job.request.region = *found;
            job.request.region.sourceId = binding.sourceId;
        }
        jobs.push_back(std::move(job));
    }
    return jobs;
}

bool GraphicsEngine::startLivePresentation(GraphicsPresentationFrame& frame,
    const std::shared_ptr<GraphicsPresentationWaiter>& waiter)
{
    if (!isVisible() || !frame.payload.isValid() || m_livePresentationWork) return false;
    const bool hasLiveAnalysis = !liveCalculationsForFrame(frame, frame.payload).isEmpty();
    if (!hasLiveAnalysis && !waiter) return false;
    LivePresentationWork work;
    work.root = std::make_shared<GraphicsFrame>(std::move(frame.payload));
    work.frame = std::move(frame);
    work.waiter = waiter;
    work.hadLiveAnalysis = hasLiveAnalysis;
    work.epoch = m_livePresentationEpoch;
    work.serial = ++m_livePresentationSerial;
    work.diagnosticEpoch = m_diagnosticsEnabled ? m_diagnosticEpoch : 0;
    work.elapsed.start();
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        work.ingressGeneration = m_presentationGeneration;
        m_presentationPaused = true;
    }
    m_livePresentationWork = std::move(work);
    calculateLivePresentation();
    return true;
}

void GraphicsEngine::calculateLivePresentation()
{
    auto& work = *m_livePresentationWork;
    work.revision = m_livePresentationRevision;
    auto jobs = liveCalculationsForFrame(work.frame, *work.root);
    if (jobs.isEmpty())
    {
        // Strict still owns the paint barrier with Live OFF; no empty worker job is needed.
        finishLivePresentationCalculation({});
        return;
    }
    work.hadLiveAnalysis = true;
    const auto root = std::shared_ptr<const GraphicsFrame>(work.root);
    const auto unit = m_displayOptions.lengthDisplayUnit;
    const bool diagnostics = m_diagnosticsEnabled;
    const quint64 diagnosticEpoch = m_diagnosticEpoch;
    // This lambda owns its input and configuration and never accesses a widget or engine.
    m_liveAnalysisWatcher.setFuture(QtConcurrent::run(&m_liveAnalysisPool,
        [root, jobs = std::move(jobs), unit, diagnostics, diagnosticEpoch]() mutable
    {
        for (auto& job : jobs)
        {
            QElapsedTimer elapsed;
            if (diagnostics) elapsed.start();
            try
            {
                auto snapshot = MeasurementSnapshot::fromGraphicsFrame(*root, job.resourceId,
                    *job.request.sourceKind, job.request.region.sourceId, job.request.rangeChannel);
                if (snapshot)
                    job.data = calculateSnapshotAnalysisData(*snapshot, job.request, unit, true);
            }
            catch (...) { /* A failed Live attempt does not append error history. */ }
            if (elapsed.isValid())
            {
                job.cpuWallUs = elapsed.nsecsElapsed() / 1000;
                job.diagnosticEpoch = diagnosticEpoch;
            }
        }
        return jobs;
    }));
}

void GraphicsEngine::finishLivePresentationCalculation(QVector<LiveCalculation> jobs)
{
    if (!m_livePresentationWork) return;
    auto& work = *m_livePresentationWork;
    if (m_diagnosticsEnabled)
        for (const auto& job : jobs)
            if (job.diagnosticEpoch == m_diagnosticEpoch) m_diagnosticLiveAnalysis.add(job.cpuWallUs);
    bool cancelled;
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        cancelled = m_presentationShuttingDown || work.ingressGeneration != m_presentationGeneration;
    }
    cancelled = cancelled || work.epoch != m_livePresentationEpoch;
    if (cancelled || !work.frame.isRouteCurrent() || !isVisible())
    {
        work.frame.payload = std::move(*work.root);
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            if (cancelled) ++m_presentationStats.cancelled;
            else if (!work.frame.isRouteCurrent()) ++m_presentationStats.staleDiscarded;
            else ++m_presentationStats.skipped;
        }
        logPresentationDrop(work.frame, cancelled ? "cancelled" : (!work.frame.isRouteCurrent() ? "stale-discarded" : "skipped"),
                            "live-presentation-invalidated-before-commit");
        work.applied = true; // The terminal outcome is already recorded.
        const bool accepted = !cancelled && work.frame.isRouteCurrent();
        const auto serial = work.serial;
        auto onSkipped = std::move(work.frame.onApplied);
        if (accepted && onSkipped) onSkipped(); // Preserve side outputs for a hidden target.
        if (m_livePresentationWork && m_livePresentationWork->serial == serial)
            finishLivePresentation(accepted);
        return;
    }
    if (work.revision != m_livePresentationRevision)
    {
        // ROI/unit/Live edits must not publish results for an obsolete request.
        calculateLivePresentation();
        return;
    }

    work.frame.payload = std::move(*work.root);
    auto onApplied = std::move(work.frame.onApplied);
    m_livePresentationCommitting = true;
    const bool applied = applyPresentationPayload(std::move(work.frame));
    m_livePresentationCommitting = false;
    for (const auto& job : jobs)
    {
        const auto binding = std::find_if(m_liveAnalysisBindings.begin(), m_liveAnalysisBindings.end(),
            [&](const LiveAnalysisBinding& candidate) { return candidate.bindingId == job.bindingId; });
        if (binding != m_liveAnalysisBindings.end()) binding->refreshPending = false;
        if (binding == m_liveAnalysisBindings.end() || !binding->live || !liveBindingAvailable(*binding))
        {
            if (m_diagnosticsEnabled) ++m_liveAnalysisSkipped;
            continue;
        }
        if (job.data && applied)
            applyLiveAnalysisData(*binding, job.request, *job.data, measurementGeneration(binding->sourceId));
        else
        {
            // Preserve the last data, but do not advertise it as a current Live result.
            binding->live = false;
            if (m_diagnosticsEnabled) ++m_liveAnalysisSkipped;
        }
    }
    refreshLiveAnalysisAvailability();
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        ++(applied ? m_presentationStats.presented : m_presentationStats.skipped);
    }
    work.applied = true;
    // Side outputs observe the paired image/analysis commit, before Strict completion.
    const auto serial = work.serial;
    if (onApplied) onApplied();
    if (!m_livePresentationWork || m_livePresentationWork->serial != serial) return;
    if (!applied) { finishLivePresentation(true); return; }
    whenPresentationFinished([this, serial]()
    {
        if (!m_livePresentationWork || m_livePresentationWork->serial != serial) return;
        if (!m_livePresentationWork->hadLiveAnalysis)
        {
            finishLivePresentation(true);
            return;
        }
        m_livePresentationLastCostUs = m_livePresentationWork->elapsed.nsecsElapsed() / 1000;
        if (m_diagnosticsEnabled && m_livePresentationWork->diagnosticEpoch == m_diagnosticEpoch)
            m_diagnosticLivePresentation.add(m_livePresentationLastCostUs);
        if (std::none_of(m_liveAnalysisBindings.cbegin(), m_liveAnalysisBindings.cend(),
                         [](const LiveAnalysisBinding& binding) { return binding.live; }))
        {
            m_livePresentationDelayMs = 0;
            finishLivePresentation(true);
            return;
        }
        // Leave 25% of the measured processing time, and at least 2 ms, for GUI work.
        m_livePresentationDelayMs = static_cast<int>(std::min<qint64>(std::numeric_limits<int>::max(),
            std::max<qint64>(2, (m_livePresentationLastCostUs + 3999) / 4000)));
        if (m_liveAnalysisMaxHz > 0)
            m_livePresentationDelayMs = std::max(m_livePresentationDelayMs,
                (1000 + m_liveAnalysisMaxHz - 1) / m_liveAnalysisMaxHz
                    - static_cast<int>(m_livePresentationLastCostUs / 1000));
        m_livePresentationResumeTimer->start(m_livePresentationDelayMs);
    });
}

void GraphicsEngine::finishLivePresentation(const bool accepted)
{
    if (!m_livePresentationWork) return;
    m_livePresentationResumeTimer->stop();
    auto waiter = m_livePresentationWork->waiter;
    bool current;
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        current = !m_presentationShuttingDown
            && m_livePresentationWork->ingressGeneration == m_presentationGeneration;
        m_presentationPaused = false;
    }
    current = current && m_livePresentationWork->epoch == m_livePresentationEpoch;
    m_livePresentationWork.reset();
    if (waiter) waiter->complete(accepted && current);
    resumePresentationIngress();
}

void GraphicsEngine::resumePresentationIngress()
{
    bool ordered = false, latest = false;
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        if (m_presentationShuttingDown || m_presentationPaused) return;
        if (!m_orderedPresentations.empty() && !m_latestPresentations.empty()
            && !m_orderedPresentationEventPosted && !m_latestPresentationEventPosted)
        {
            // Alternate admission classes so a continuously full FIFO cannot starve LatestOnly.
            if (m_preferLatestWake) latest = m_latestPresentationEventPosted = true;
            else ordered = m_orderedPresentationEventPosted = true;
        }
        else
        {
            if (!m_orderedPresentations.empty() && !m_orderedPresentationEventPosted)
                ordered = m_orderedPresentationEventPosted = true;
            if (!m_latestPresentations.empty() && !m_latestPresentationEventPosted)
                latest = m_latestPresentationEventPosted = true;
        }
    }
    if (ordered) QCoreApplication::postEvent(this, new OrderedPresentationEvent(), Qt::LowEventPriority);
    if (latest) QCoreApplication::postEvent(this, new LatestPresentationEvent(), Qt::LowEventPriority);
}

void GraphicsEngine::applyPresentation(
    GraphicsPresentationFrame&& frame,
    const std::shared_ptr<GraphicsPresentationWaiter>& waiter, const bool allowAsync)
{
    if (!frame.isRouteCurrent())
    {
        logPresentationDrop(frame, "stale-discarded", "route-invalidated-before-gui-application");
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

    if (allowAsync && startLivePresentation(frame, waiter)) return;

    const bool applied = applyPresentationPayload(std::move(frame));
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        ++(applied ? m_presentationStats.presented : m_presentationStats.skipped);
    }
    if (!waiter)
    {
        return;
    }

    if (!applied)
    {
        // The Strict producer's contract is unchanged: a hidden or rejected
        // frame completes as accepted so acquisition does not stop; only the
        // statistics distinguish it from a rendered frame.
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
    if (event != nullptr && event->type() == kOrderedPresentationEventType)
    {
        std::optional<PendingPresentation> pending;
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            m_orderedPresentationEventPosted = false;
            if (m_presentationShuttingDown || m_presentationPaused) return true;
            if (!m_orderedPresentations.empty())
            {
                pending = std::move(m_orderedPresentations.front());
                m_orderedPresentations.pop_front();
                m_preferLatestWake = true;
            }
            updatePresentationQueueStatsLocked();
        }
        m_presentationQueueChanged.notify_all();
        if (pending) applyPresentation(std::move(pending->frame), pending->waiter);
        resumePresentationIngress();
        return true;
    }

    if (event != nullptr && event->type() == kLatestPresentationEventType)
    {
        std::optional<GraphicsPresentationFrame> frame;
        {
            std::lock_guard<std::mutex> lock(m_presentationMutex);
            m_latestPresentationEventPosted = false;
            if (m_presentationShuttingDown || m_presentationPaused) return true;
            if (!m_latestPresentationOrder.empty())
            {
                const auto key = std::move(m_latestPresentationOrder.front());
                m_latestPresentationOrder.pop_front();
                const auto pending = m_latestPresentations.find(key);
                if (pending != m_latestPresentations.end())
                {
                    frame = std::move(pending->second);
                    m_latestPresentations.erase(pending);
                    m_preferLatestWake = false;
                }
            }
            updatePresentationQueueStatsLocked();
        }
        if (frame) applyPresentation(std::move(*frame));
        resumePresentationIngress();
        return true;
    }

    return QWidget::event(event);
}

bool GraphicsEngine::setDisplayModeInternal(const GraphicsDisplayMode mode,
                                             const bool rememberPreference)
{
    if (!sceneSupportsDisplayMode(mode)) return false;

    if (rememberPreference)
    {
        m_displayModePreference = mode;
    }

    if (m_displayMode == mode)
    {
        return true;
    }

    commitDisplayMode(mode);
    setPointerStatusText(QString());
    refreshVisibleBackend();

    return true;
}

void GraphicsEngine::setDisplayMode(const GraphicsDisplayMode mode)
{
    const bool accepted = setDisplayModeInternal(mode, true);
    logGraphicsDiagnostic("display_mode_result", {{"requested", static_cast<int>(mode)},
        {"current", static_cast<int>(m_displayMode)}, {"accepted", accepted},
        {"engineId", QString::number(reinterpret_cast<quintptr>(this), 16)}});
}

void GraphicsEngine::setActiveChannel(const RangeFrameChannel channel)
{
    if (m_activeChannel == channel)
    {
        return;
    }
    if (m_sceneState.hasValidRangeFrame() && !m_sceneState.hasRangeChannel(channel))
    {
        return;
    }

    m_activeChannel = channel;
    logGraphicsDiagnostic("range_channel_applied", {{"channel", static_cast<int>(channel)}});
    if (m_displayMode == GraphicsDisplayMode::Range2D)
    {
        if (m_sceneState.hasValidRangeFrame())
        {
            m_imageBackend->setRangeChannel(m_activeChannel);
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
    else if (m_displayMode == GraphicsDisplayMode::Range2D && m_sceneState.hasValidRangeFrame())
    {
        m_imageBackend->setColorView(view);
        updateModeActions();
        refreshStatusBar();
    }
}

void GraphicsEngine::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    applySettings(options, m_rangeDisplayOptions, m_surfaceRenderOptions, m_pointCloudRenderOptions);
}

const GraphicsDisplayOptions& GraphicsEngine::displayOptions() const noexcept
{
    return m_displayOptions;
}

void GraphicsEngine::clearData()
{
    if (thread() != QThread::currentThread())
    {
        // Schedules the clear through ingress; never blocks on the GUI thread.
        enqueuePresentationClear();
        return;
    }

    ++m_livePresentationEpoch;
    {
        std::lock_guard<std::mutex> lock(m_presentationMutex);
        cancelPendingPresentationsLocked("gui-clear");
        ++m_presentationGeneration;
    }
    m_presentationQueueChanged.notify_all();
    (void)advanceMeasurementGeneration(QString());
    QSet<QString> invalidatedSources;
    for (const LiveAnalysisBinding& binding : std::as_const(m_liveAnalysisBindings))
    {
        if (!invalidatedSources.contains(binding.sourceId))
        {
            invalidatedSources.insert(binding.sourceId);
            invalidateLiveSource(binding.sourceId);
        }
    }
    resetScenePayload();
    m_namedImagePreviewActive = false;
    m_sourceFrames.clear();
    m_imageBackend->clearData();
    m_viewRateSamples.clear();
    m_cachedFpsText.clear();
    m_lastFpsRefreshMs = -1;
    refreshVisibleBackend();
    if (m_livePresentationWork && m_livePresentationWork->applied)
        finishLivePresentation(false);
}

void GraphicsEngine::resetScenePayload()
{
    ++m_fileLoadSerial;
    cancelPointCloudBuild();
    m_currentFrame = std::make_shared<const GraphicsFrame>();
    m_sceneState = {};
    m_activeFrameResourceId.clear();
    m_activeImageResourceId.clear();
    m_activeRangeResourceId.clear();
    m_activePointCloudResourceId.clear();
    m_activeSurfaceResourceId.clear();
    m_rangeInitialView.reset();
    m_hasStandaloneSurfaceGeometryData = false;
    m_hasStandalonePointCloudGeometryData = false;
    m_pointCloudData.reset();
    m_hasLiveSurfaceMeshData = false;
    m_pointCloudPointCount = 0;
    m_surfaceMeshData.reset();
    m_surfaceInitialView.reset();
    m_pointCloudInitialView.reset();
    m_surfaceMeshPointCount = 0;
    m_surfaceMeshTriangleCount = 0;
    m_pointerStatusText.clear();
    m_imageSourcePixelText.clear();
    m_vtkBackend->clearData();
}

GraphicsViewState GraphicsEngine::viewState() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    GraphicsViewState state;
    state.mode = m_displayMode;
    state.preferredMode = m_displayModePreference;
    state.displayOptions = m_displayOptions;
    state.surfaceOptions = m_surfaceRenderOptions;
    state.pointCloudOptions = m_pointCloudRenderOptions;
    if (m_displayMode == GraphicsDisplayMode::Image2D && m_imageBackend->hasDisplayableImage())
    {
        state.imageColorView = m_imageBackend->colorView();
        state.imageColorControlsAvailable = m_imageBackend->hasColorLayerView();
    }
    for (const auto mode : {GraphicsDisplayMode::Image2D, GraphicsDisplayMode::Range2D,
                            GraphicsDisplayMode::Surface3D, GraphicsDisplayMode::PointCloud3D})
        if (sceneSupportsDisplayMode(mode)) state.availableModes.push_back(mode);
    state.rangeChannel = m_activeChannel;
    for (const auto channel : {RangeFrameChannel::Range, RangeFrameChannel::Intensity, RangeFrameChannel::Confidence})
        if (m_sceneState.hasRangeChannel(channel)) state.availableRangeChannels.push_back(channel);
    if (!m_currentFrame->images.empty() || !m_currentFrame->ranges.empty()
        || !m_currentFrame->pointClouds.empty() || !m_currentFrame->surfaces.empty())
        state.activeResourceId = m_activeFrameResourceId.toStdString();
    state.active2DSourceId = m_imageBackend->activeSource().toStdString();
    state.sourceLayout = m_imageBackend->sourceLayout();
    if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
    {
        state.pages = m_imageBackend->pageStates();
        state.sourceLayoutAvailable = m_imageBackend->sourceLayoutAvailable();
    }
    if ((m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
        && m_imageBackend->hasDisplayableImage())
    {
        state.zoomPercent = m_imageBackend->zoomPercent();
        state.viewport2D = m_imageBackend->widget()->viewportState();
    }
    if (m_displayMode == GraphicsDisplayMode::Surface3D || m_displayMode == GraphicsDisplayMode::PointCloud3D)
        state.camera3D = m_vtkBackend->cameraState();
    return state;
}

std::optional<QVector<RoiRecord>> GraphicsEngine::roiRecords(const QString& pageId) const
{
    if (QThread::currentThread() != thread()) return {};
    const auto state = viewState();
    if (!state.viewport2D || QString::fromStdString(state.active2DSourceId) != pageId) return {};
    auto result = m_imageBackend->widget()->analysisRegions();
    for (auto& record : result) record.region.sourceId = pageId;
    return result;
}
std::optional<RoiRecord> GraphicsEngine::activeRoi(const QString& pageId) const
{
    if (!roiRecords(pageId)) return {};
    auto record = m_imageBackend->widget()->activeAnalysisRegion();
    if (record) record->region.sourceId = pageId;
    return record;
}

RoiResult GraphicsEngine::createRoi(const QString& pageId, const AnalysisRegion& geometry)
{
    if (!roiRecords(pageId)) return {RoiError::Unsupported};
    auto result = m_imageBackend->widget()->createAnalysisRegion(geometry);
    if (result.record) result.record->region.sourceId = pageId;
    return result;
}
RoiResult GraphicsEngine::updateRoi(const QString& pageId, const QString& id, const AnalysisRegion& geometry, std::optional<quint64> revision)
{
    if (!roiRecords(pageId)) return {RoiError::Unsupported};
    auto result = m_imageBackend->widget()->updateAnalysisRegion(id, geometry, revision);
    if (result.record) result.record->region.sourceId = pageId;
    return result;
}
RoiResult GraphicsEngine::renameRoi(const QString& pageId, const QString& id, const QString& name, std::optional<quint64> revision)
{
    if (!roiRecords(pageId)) return {RoiError::Unsupported};
    auto result = m_imageBackend->widget()->renameAnalysisRegion(id, name, revision);
    if (result.record) result.record->region.sourceId = pageId;
    return result;
}
RoiResult GraphicsEngine::removeRoi(const QString& pageId, const QString& id, std::optional<quint64> revision)
{
    if (!roiRecords(pageId)) return {RoiError::Unsupported};
    return m_imageBackend->widget()->removeAnalysisRegion(id, revision);
}

bool GraphicsEngine::set2DZoom(double percent)
{
    if (QThread::currentThread() != thread() || !std::isfinite(percent) || percent < 5 || percent > 6400
        || !viewState().viewport2D) return false;
    m_imageBackend->widget()->setZoomFactor(percent / 100);
    return true;
}

bool GraphicsEngine::set2DFit(bool enabled)
{
    if (QThread::currentThread() != thread() || !viewState().viewport2D) return false;
    m_imageBackend->widget()->setFitMode(enabled);
    return true;
}

bool GraphicsEngine::adjust3DCamera(double azimuthDegrees, double elevationDegrees, double dollyFactor)
{
    if (QThread::currentThread() != thread() || !std::isfinite(azimuthDegrees) || !std::isfinite(elevationDegrees)
        || !std::isfinite(dollyFactor) || std::abs(azimuthDegrees) > 360 || std::abs(elevationDegrees) > 360
        || dollyFactor < 0.01 || dollyFactor > 100) return false;
    const auto camera = viewState().camera3D;
    if (!camera || !graphicsCameraDollyIsValid(*camera, dollyFactor)) return false;
    m_vtkBackend->adjustCamera(azimuthDegrees, elevationDegrees, dollyFactor);
    return true;
}

bool GraphicsEngine::set2DCenter(double x, double y)
{
    if (QThread::currentThread() != thread() || !viewState().viewport2D) return false;
    return m_imageBackend->widget()->setViewportCenter(QPointF(x, y));
}

bool GraphicsEngine::set3DCamera(const GraphicsCameraState& state)
{
    if (QThread::currentThread() != thread() || !viewState().camera3D || !graphicsCameraStateIsValid(state)) return false;
    return m_vtkBackend->setCameraState(state);
}

bool GraphicsEngine::setActive2DSource(const QString& pageId)
{
    if (QThread::currentThread() != thread()) return false;
    const auto state = viewState();
    if (std::none_of(state.pages.begin(), state.pages.end(), [&](const auto& page) { return page.id == pageId.toStdString(); }))
        return false;
    m_imageBackend->setActiveSource(pageId);
    return true;
}

bool GraphicsEngine::setSourceLayout(const GraphicsSourceLayout layout)
{
    if (QThread::currentThread() != thread() || (layout != GraphicsSourceLayout::Grid && layout != GraphicsSourceLayout::Tabs)
        || !viewState().sourceLayoutAvailable) return false;
    m_imageBackend->setSourceLayout(layout);
    return true;
}

void GraphicsEngine::resetView()
{
    logGraphicsDiagnostic("view_reset", {{"displayMode", static_cast<int>(m_displayMode)}});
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
    applySettings(m_displayOptions, m_rangeDisplayOptions, options, m_pointCloudRenderOptions);
}

const SurfaceRenderOptions& GraphicsEngine::surfaceRenderOptions() const noexcept
{
    return m_surfaceRenderOptions;
}

void GraphicsEngine::setPointCloudRenderOptions(const PointCloudRenderOptions& options)
{
    applySettings(m_displayOptions, m_rangeDisplayOptions, m_surfaceRenderOptions, options);
}

const PointCloudRenderOptions& GraphicsEngine::pointCloudRenderOptions() const noexcept
{
    return m_pointCloudRenderOptions;
}

void GraphicsEngine::setRangeDisplayOptions(const RangeImageDisplayOptions& options)
{
    applySettings(m_displayOptions, options, m_surfaceRenderOptions, m_pointCloudRenderOptions);
}

void GraphicsEngine::applySettings(const GraphicsDisplayOptions& display, const RangeImageDisplayOptions& range,
                                   const SurfaceRenderOptions& surface, const PointCloudRenderOptions& cloud)
{
    const auto oldDisplay = m_displayOptions;
    const auto oldRange = m_rangeDisplayOptions;
    const auto oldSurface = m_surfaceRenderOptions;
    const auto oldCloud = m_pointCloudRenderOptions;
    m_displayOptions = display;
    m_rangeDisplayOptions = range;
    m_surfaceRenderOptions = surface;
    m_pointCloudRenderOptions = cloud;
    if (m_displayOptions.lengthDisplayUnit != oldDisplay.lengthDisplayUnit)
    {
        ++m_livePresentationRevision;
        m_analysisPanelManager->setLengthDisplayUnit(m_displayOptions.lengthDisplayUnit);
    }
    if (!(m_displayOptions == oldDisplay)) m_imageBackend->setDisplayOptions(m_displayOptions);
    applyGlobalRainbowRange();
    if (!(m_displayOptions == oldDisplay))
        logGraphicsDiagnostic("display_settings_applied", {{"fitOnUpdate", m_displayOptions.fitOnUpdate},
            {"limitToMonitorRefresh", m_displayOptions.limitToMonitorRefresh},
            {"lengthUnit", static_cast<int>(m_displayOptions.lengthDisplayUnit)},
            {"colorMode", static_cast<int>(m_displayOptions.colorOptions.colorMode)},
            {"scalarSource", static_cast<int>(m_displayOptions.colorOptions.scalarSource)},
            {"rainbowRangeMode", static_cast<int>(m_displayOptions.rainbowRangeMode)},
            {"rainbowFirstFrame", m_displayOptions.rainbowRangeFirstFrame}});
    if (!(m_surfaceRenderOptions == oldSurface))
        logGraphicsDiagnostic("surface_settings_applied", {{"shading", static_cast<int>(m_surfaceRenderOptions.shadingMode)},
            {"opacity", m_surfaceRenderOptions.opacity}, {"edges", m_surfaceRenderOptions.showEdges},
            {"wireframe", m_surfaceRenderOptions.wireframe}, {"backfaceCulling", m_surfaceRenderOptions.backfaceCulling}});
    if (!(m_pointCloudRenderOptions == oldCloud))
        logGraphicsDiagnostic("point_cloud_settings_applied", {{"pointSize", m_pointCloudRenderOptions.pointSize},
            {"opacity", m_pointCloudRenderOptions.opacity}, {"spheres", m_pointCloudRenderOptions.renderPointsAsSpheres}});
    if (!(m_displayOptions == oldDisplay) || !(m_rangeDisplayOptions == oldRange)
        || !(m_surfaceRenderOptions == oldSurface) || !(m_pointCloudRenderOptions == oldCloud))
    {
        m_settingsPanel->setOptions(m_displayOptions, m_rangeDisplayOptions, m_surfaceRenderOptions, m_pointCloudRenderOptions);
        refreshStatusBar();
    }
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
    requestDisplayRefresh(false, true);
}

void GraphicsEngine::commitDisplayMode(const GraphicsDisplayMode mode)
{
    m_displayMode = mode;
}

void GraphicsEngine::reconcileDisplayState(const bool refreshChrome)
{
    requestDisplayRefresh(true, refreshChrome);
}

void GraphicsEngine::beginDisplayUpdate()
{
    ++m_displayUpdateDepth;
}

void GraphicsEngine::endDisplayUpdate()
{
    Q_ASSERT(m_displayUpdateDepth > 0);
    if (--m_displayUpdateDepth == 0) flushDisplayUpdate();
}

void GraphicsEngine::requestDisplayRefresh(const bool reconcile, const bool chrome)
{
    m_displayPayloadPending = true;
    m_displayReconcilePending |= reconcile;
    m_displayChromePending |= chrome;
    if (m_displayUpdateDepth == 0) flushDisplayUpdate();
}

void GraphicsEngine::flushDisplayUpdate()
{
    if (m_flushingDisplayUpdate || m_displayUpdateDepth != 0) return;
    m_flushingDisplayUpdate = true;
    const auto flushing = qScopeGuard([this] { m_flushingDisplayUpdate = false; });
    while (m_displayPayloadPending || m_displayChromePending || m_displayReconcilePending
           || m_notifiedDisplayMode != m_displayMode)
    {
        const bool reconcile = std::exchange(m_displayReconcilePending, false);
        const bool payload = std::exchange(m_displayPayloadPending, false);
        const bool requestedChrome = std::exchange(m_displayChromePending, false);
        const auto previousMode = m_displayMode;
        if (reconcile) applyDisplayModeFallback();
        if (payload) applyVisibleBackendPayload();
        if (requestedChrome || previousMode != m_displayMode) refreshPresentationChrome();
        // Source selection can request another pass while backend inputs are applied.
        if (m_displayPayloadPending || m_displayReconcilePending || m_displayChromePending) continue;
        if (m_notifiedDisplayMode != m_displayMode)
        {
            m_notifiedDisplayMode = m_displayMode;
            emit displayModeChanged(m_displayMode);
        }
    }
}

GraphicsEngine::SurfaceDisplaySource GraphicsEngine::resolveSurfaceDisplaySource() const noexcept
{
    if (hasSurfaceMeshPayload()) return SurfaceDisplaySource::SurfaceMesh;
    if (m_sceneState.canDeriveSurface()) return SurfaceDisplaySource::RangeFrame;
    if (m_sceneState.canDeriveImageSurface()) return SurfaceDisplaySource::ScalarImage;
    if (m_hasStandaloneSurfaceGeometryData) return SurfaceDisplaySource::StandaloneGeometry;
    return SurfaceDisplaySource::None;
}

QString GraphicsEngine::activeImagePageId() const
{
    return m_namedImagePreviewActive ? m_imageBackend->activeSource() : m_activeImageResourceId;
}

QString GraphicsEngine::viewInputSourceId() const
{
    return m_namedImagePreviewActive || m_displayMode == GraphicsDisplayMode::Image2D
        || m_displayMode == GraphicsDisplayMode::Range2D ? m_imageBackend->activeSource() : QString{};
}

void GraphicsEngine::applyVisibleBackendPayload()
{
    m_imageBackend->setPresentationEnabled(m_displayMode == GraphicsDisplayMode::Image2D
                                          || m_displayMode == GraphicsDisplayMode::Range2D);
    if (!m_lastSettingsPanelDisplayMode.has_value()
        || *m_lastSettingsPanelDisplayMode != m_displayMode)
    {
        m_settingsPanel->setActiveDisplayMode(m_displayMode);
        m_lastSettingsPanelDisplayMode = m_displayMode;
    }

    // Only the derived PointCloud3D path keeps a build; every other payload
    // replaces the 3D view or hides it, so an in-flight build is stale.
    if (m_displayMode != GraphicsDisplayMode::PointCloud3D
        || m_pointCloudData != nullptr
        || !m_sceneState.canDerivePointCloud())
    {
        cancelPointCloudBuild();
    }

    switch (m_displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        m_imageBackend->setRangeSourcesVisible(false);
        m_imageBackend->setSourceControlsAllowed(true);
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (m_sceneState.hasValidImage() && !m_activeImageResourceId.isEmpty())
        {
            m_imageBackend->setActiveSource(activeImagePageId());
        }
        else if (!hasImageDisplayResource())
        {
            m_imageBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::Range2D:
        m_imageBackend->setRangeSourcesVisible(true);
        m_imageBackend->setSourceControlsAllowed(true);
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (m_sceneState.hasValidRangeFrame() && !m_activeRangeResourceId.isEmpty())
        {
            m_imageBackend->setActiveSource(m_activeRangeResourceId);
        }
        else
        {
            m_imageBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::Surface3D:
    {
        const auto surfaceSource = resolveSurfaceDisplaySource();
        m_imageBackend->setSourceControlsAllowed(surfaceSource == SurfaceDisplaySource::ScalarImage);
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (surfaceSource == SurfaceDisplaySource::ScalarImage)
        {
            m_imageBackend->setRangeSourcesVisible(false);
            m_imageBackend->setActiveSource(activeImagePageId());
            m_vtkBackend->setInitialViewHint(std::nullopt);
            beginVtkRenderTask(tr("Building image surface..."));
            m_vtkBackend->setScalarImage(*m_sceneState.nativeImage);
        }
        else if (surfaceSource == SurfaceDisplaySource::SurfaceMesh)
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
        else if (surfaceSource == SurfaceDisplaySource::RangeFrame)
        {
            m_vtkBackend->setInitialViewHint(m_surfaceInitialView);
            presentSurfaceFromRangeFrame(*m_sceneState.rangeFrame);
        }
        else if (surfaceSource == SurfaceDisplaySource::None)
        {
            m_vtkBackend->clearData();
        }
        break;
    }

    case GraphicsDisplayMode::PointCloud3D:
        m_imageBackend->setSourceControlsAllowed(false);
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (m_pointCloudData != nullptr)
        {
            m_vtkBackend->setInitialViewHint(m_pointCloudInitialView);
            presentPointCloud(*m_pointCloudData);
        }
        else if (m_sceneState.canDerivePointCloud())
        {
            applyPointCloudFromRangeFrame();
        }
        else if (!m_hasStandalonePointCloudGeometryData)
        {
            m_vtkBackend->clearData();
        }
        break;
    }
}

void GraphicsEngine::refreshPresentationChrome()
{
    updateModeActions();
    rebuildToolBar();
    refreshStatusBar();
    applyViewportOnlyVisibility();
}

void GraphicsEngine::applyViewportOnlyVisibility()
{
    const bool chromeVisible = !m_viewportOnly;
    if (m_chrome->toolBar()->isVisible() != chromeVisible)
    {
        m_chrome->toolBar()->setVisible(chromeVisible);
    }
    if (m_chrome->statusBar()->isVisible() != chromeVisible)
    {
        m_chrome->statusBar()->setVisible(chromeVisible);
    }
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
}

void GraphicsEngine::updateModeActions()
{
    const bool hasImage = hasImageDisplayResource();
    const bool hasRange = m_sceneState.hasValidRangeFrame();
    const bool hasSurface = sceneSupportsDisplayMode(GraphicsDisplayMode::Surface3D);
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
    m_chrome->setFitSamplingDisplayed(
        m_displayMode == GraphicsDisplayMode::Image2D
        && hasPayload
        && m_imageBackend->fitSamplingDisplayed());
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
        return hasImageDisplayResource()
            || (m_namedImagePreviewActive && m_imageBackend->hasDisplayableImage());
    case GraphicsDisplayMode::Range2D:
        return m_sceneState.hasValidRangeFrame();
    case GraphicsDisplayMode::Surface3D:
        return sceneSupportsDisplayMode(GraphicsDisplayMode::Surface3D);
    case GraphicsDisplayMode::PointCloud3D:
        return hasPointCloudData();
    }

    return false;
}

bool GraphicsEngine::hasThreeDimensionalPayload() const noexcept
{
    return m_sceneState.hasValidRangeFrame()
        || m_sceneState.canDeriveImageSurface()
        || m_pointCloudData != nullptr
        || m_hasStandaloneSurfaceGeometryData
        || m_hasStandalonePointCloudGeometryData
        || hasSurfaceMeshPayload();
}

bool GraphicsEngine::hasImageDisplayResource() const noexcept
{
    // Image2D is available only when the current scene/frame owns an image.
    // Backend-retained named sources are not frame assets and must not affect
    // statusbar mode selection after a frame replacement or clear patch.
    return m_sceneState.hasValidImage();
}

bool GraphicsEngine::hasPointCloudData() const noexcept
{
    return m_pointCloudData != nullptr
        || m_hasStandalonePointCloudGeometryData
        || m_sceneState.canDerivePointCloud();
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
        return m_sceneState.hasValidRangeFrame();
    case GraphicsDisplayMode::Surface3D:
        return resolveSurfaceDisplaySource() != SurfaceDisplaySource::None;
    case GraphicsDisplayMode::PointCloud3D:
        return hasPointCloudData();
    }

    return false;
}

void GraphicsEngine::applyDisplayModeFallback()
{
    // A temporary fallback must not replace the user's preferred display mode.
    if (m_displayModePreference.has_value()
        && sceneSupportsDisplayMode(*m_displayModePreference))
    {
        const auto preferred = *m_displayModePreference;
        if (m_displayMode != preferred)
        {
            commitDisplayMode(preferred);
        }
        return;
    }

    if (sceneSupportsDisplayMode(m_displayMode))
    {
        return;
    }

    const GraphicsDisplayMode previousMode = m_displayMode;
    constexpr GraphicsDisplayMode priority[] = {
        GraphicsDisplayMode::Image2D,
        GraphicsDisplayMode::Range2D,
        GraphicsDisplayMode::PointCloud3D,
        GraphicsDisplayMode::Surface3D};
    for (const GraphicsDisplayMode candidate : priority)
    {
        if (sceneSupportsDisplayMode(candidate))
        {
            commitDisplayMode(candidate);
            qWarning() << "GraphicsEngine selected the first available display mode after the current mode became unavailable."
                       << "previous=" << static_cast<int>(previousMode)
                       << "selected=" << static_cast<int>(candidate);
            return;
        }
    }

    qWarning() << "GraphicsEngine has no displayable payload for the selected display mode."
               << static_cast<int>(previousMode);
}

void GraphicsEngine::noteViewInput(const QString& sourceId)
{
    if (!m_frameRateTimer.isValid())
    {
        m_frameRateTimer.start();
    }

    const qint64 nowMs = m_frameRateTimer.elapsed();
    std::deque<ViewRateSample>& samples = m_viewRateSamples[sourceId];
    if (samples.empty() || nowMs - samples.back().timeMs > 1000) {
        samples.clear();
        m_viewRateStartedMs[sourceId] = nowMs;
        m_cachedFpsText.clear();
        m_lastFpsRefreshMs = -1;
    }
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
    // A derived cloud still being built has no count yet; the 3D backend then
    // reports the cloud it currently shows.
    if (m_displayMode == GraphicsDisplayMode::PointCloud3D
        && hasPointCloudData()
        && m_pointCloudPointCount > 0U)
    {
        return tr("%1 pts").arg(m_pointCloudPointCount);
    }
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        && m_sceneState.rangeFrame != nullptr
        && m_sceneState.rangeFrame->xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid)
    {
        return tr("%1x%2 (pixel grid)")
            .arg(m_sceneState.rangeFrame->width)
            .arg(m_sceneState.rangeFrame->height);
    }
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        && resolveSurfaceDisplaySource() == SurfaceDisplaySource::SurfaceMesh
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
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        && resolveSurfaceDisplaySource() == SurfaceDisplaySource::ScalarImage) {
        return tr("Image / %1").arg(m_imageBackend->colorViewText());
    }
    if (m_displayMode == GraphicsDisplayMode::Range2D && m_sceneState.hasValidRangeFrame())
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
    const QString sourceId = viewInputSourceId();
    auto sourceSamples = m_viewRateSamples.find(sourceId);
    if (sourceSamples == m_viewRateSamples.end())
    {
        m_cachedFpsText.clear();
        return {};
    }

    std::deque<ViewRateSample>& samples = sourceSamples.value();
    // Wait for a full observation window instead of reporting a short startup burst.
    if (nowMs - m_viewRateStartedMs.value(sourceId, nowMs) < 1000) {
        m_cachedFpsText.clear();
        return {};
    }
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
    const QString scenePatterns = GraphicsSceneFileLoader::supportedExtensions().join(QLatin1Char(' '));
    const QString fileName = GraphicsEngineFileDialog::openFileName(
        this,
        tr("Load a file"),
        QDir::currentPath(),
        tr("Supported (%1 %2);;Image (%1);;3D (%2)").arg(imagePatterns, scenePatterns));

    if (fileName.isEmpty())
    {
        return;
    }

    loadFile(fileName);
}

GraphicsFrame GraphicsEngine::frameSnapshotForSave() const
{
    GraphicsFrame frame = *m_currentFrame;
    const auto replaceActive = [](auto& resources, const QString& activeResourceId,
                                  const auto& payload,
                                  const std::optional<InitialView3D>& view)
    {
        if (activeResourceId.isEmpty() || !payload || !payload->isValid()) return;
        const std::string activeId = activeResourceId.toStdString();
        const auto it = std::find_if(resources.begin(), resources.end(), [&activeId](const auto& resource)
        {
            return resource.descriptor.id == activeId;
        });
        if (it != resources.end())
        {
            it->payload = *payload;
            it->initialView = view;
        }
    };
    replaceActive(frame.ranges, m_activeRangeResourceId,
                  m_sceneState.rangeFrame, m_rangeInitialView);
    replaceActive(frame.pointClouds, m_activePointCloudResourceId,
                  m_pointCloudData, m_pointCloudInitialView);
    replaceActive(frame.surfaces, m_activeSurfaceResourceId,
                  m_surfaceMeshData, m_surfaceInitialView);

    const auto containsId = [&frame](const std::string& id)
    {
        const auto matches = [&id](const auto& resource)
        {
            return resource.descriptor.id == id;
        };
        return std::any_of(frame.images.begin(), frame.images.end(), matches)
            || std::any_of(frame.ranges.begin(), frame.ranges.end(), matches)
            || std::any_of(frame.pointClouds.begin(), frame.pointClouds.end(), matches)
            || std::any_of(frame.surfaces.begin(), frame.surfaces.end(), matches);
    };
    const auto uniqueId = [&containsId](const std::string& base)
    {
        if (!containsId(base)) return base;
        for (std::size_t suffix = 2U;; ++suffix)
        {
            const std::string candidate = base + "." + std::to_string(suffix);
            if (!containsId(candidate)) return candidate;
        }
    };
    if (m_hasStandalonePointCloudGeometryData)
    {
        if (const auto cloud = m_vtkBackend->currentPointCloudData(); cloud.has_value())
        {
            frame.addPointCloud(uniqueId("generated.point-cloud"), *cloud, "Point Cloud");
        }
    }
    if (m_hasStandaloneSurfaceGeometryData)
    {
        if (const auto mesh = m_vtkBackend->currentSurfaceMeshData(); mesh.has_value())
        {
            frame.addSurface(uniqueId("generated.surface"), *mesh, "Surface");
        }
    }
    return frame;
}

void GraphicsEngine::saveCurrentData()
{
    const GraphicsFrame frame = frameSnapshotForSave();
    GraphicsFrame selectedFrame;
    selectedFrame.metadata = frame.metadata;
    const auto appendSelected = [](const auto& source, const QString& activeResourceId, auto& destination)
    {
        if (activeResourceId.isEmpty()) return;
        const std::string id = activeResourceId.toStdString();
        const auto it = std::find_if(source.begin(), source.end(), [&id](const auto& resource)
        {
            return resource.descriptor.id == id;
        });
        if (it != source.end()) destination.push_back(*it);
    };
    appendSelected(frame.images, m_activeImageResourceId, selectedFrame.images);
    appendSelected(frame.ranges, m_activeRangeResourceId, selectedFrame.ranges);
    appendSelected(frame.pointClouds, m_activePointCloudResourceId, selectedFrame.pointClouds);
    appendSelected(frame.surfaces, m_activeSurfaceResourceId, selectedFrame.surfaces);
    const QImage sourceImage = m_imageBackend->hasDisplayableImage()
        ? m_imageBackend->analysisSourceImage()
        : QImage{};
    QImage image;
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        || m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        image = m_vtkBackend->captureImage();
    }
    else if ((m_displayMode == GraphicsDisplayMode::Image2D
              || m_displayMode == GraphicsDisplayMode::Range2D)
             && !sourceImage.isNull())
    {
        image = sourceImage;
    }
    else
    {
        image = !sourceImage.isNull()
            ? sourceImage
            : (hasThreeDimensionalPayload() ? m_vtkBackend->captureImage() : QImage{});
    }
    const QImage companionImage = sourceImage.isNull()
        ? image
        : sourceImage;
    if (!frame.isValid() && image.isNull())
    {
        return;
    }

    const GraphicsRangeResource* range = selectedFrame.firstRange();
    const bool hasPlyExport = selectedFrame.hasSurfaceMesh()
        || selectedFrame.hasPointCloud()
        || (range != nullptr && range->payload.canDerivePointCloud());
    const bool hasRangeExport = range != nullptr && range->payload.canDerivePointCloud();
    const bool hasRegularVti = hasRangeExport && range->payload.hasUniformPhysicalXY();
    const QStringList imageFilters = image.isNull()
        ? QStringList{}
        : GraphicsImageFileWriter::saveFileFilterEntries();

    GraphicsSaveFormatPlan::Offer offer;
    offer.hasGraphicsFrame = frame.isValid();
    offer.hasImage = !imageFilters.isEmpty();
    offer.hasPly = hasPlyExport;
    offer.hasVtp = hasPlyExport;
    offer.hasVts = hasRangeExport;
    offer.hasVti = hasRegularVti;

    const QString defaultExtension = GraphicsSaveFormatPlan::defaultExtension(m_displayMode, offer);
    QString selectedFilter;
    const QString selectedPath = GraphicsEngineFileDialog::saveFileName(
        this,
        tr("Save data"),
        QDir::current().filePath(QStringLiteral("untitled.%1").arg(defaultExtension)),
        GraphicsSaveFormatPlan::filters(m_displayMode, offer, imageFilters).join(QStringLiteral(";;")),
        &selectedFilter);
    if (selectedPath.isEmpty())
    {
        return;
    }

    QString extension = QFileInfo(selectedPath).suffix().toLower();
    if (extension.isEmpty())
    {
        extension = GraphicsSaveFormatPlan::extensionForFilter(selectedFilter);
        if (extension.isEmpty())
        {
            extension = defaultExtension;
        }
    }
    GraphicsSceneFileIO::SaveResult sceneResult;
    GraphicsImageFileWriter::SaveResult imageResult;
    if (extension == QStringLiteral("gfd"))
    {
        sceneResult = GraphicsSceneFileIO::saveGraphicsFrame(frame, selectedPath);
    }
    else if (extension == QStringLiteral("ply"))
    {
        sceneResult = GraphicsSceneFileIO::savePly(selectedFrame, selectedPath, m_displayMode);
    }
    else if (extension == QStringLiteral("vtp"))
    {
        sceneResult = GraphicsSceneFileIO::saveVtp(selectedFrame, selectedPath, m_displayMode);
    }
    else if (extension == QStringLiteral("vti"))
    {
        sceneResult = GraphicsSceneFileIO::saveVti(selectedFrame, selectedPath);
    }
    else if (extension == QStringLiteral("vts"))
    {
        sceneResult = GraphicsSceneFileIO::saveVts(selectedFrame, selectedPath);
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
    const QString key = AnalysisSourceResolver::canonicalSourceId(sourceId);
    std::uint64_t& generation = m_measurementGenerations[key];
    if (generation < (std::numeric_limits<std::uint64_t>::max)())
    {
        ++generation;
    }
    return generation;
}

std::uint64_t GraphicsEngine::measurementGeneration(const QString& sourceId) const noexcept
{
    const auto it = m_measurementGenerations.constFind(AnalysisSourceResolver::canonicalSourceId(sourceId));
    return it == m_measurementGenerations.cend() ? 0 : it.value();
}

AnalysisSourceResolver GraphicsEngine::analysisSourceResolver() const
{
    return AnalysisSourceResolver({
        m_displayMode,
        &m_sceneState,
        m_imageBackend->activeSource(),
        measurementGeneration(AnalysisSourceResolver::canonicalSourceId(m_imageBackend->activeSource())),
        m_imageSourcePixelText,
        m_imageBackend->analysisRangeChannel(),
        m_activeChannel,
        !m_sceneState.hasValidImage()
            && !m_sceneState.hasValidRangeFrame()
            && (hasSurfaceMeshPayload()
                || m_pointCloudData != nullptr
                || m_hasStandalonePointCloudGeometryData)
    });
}

AnalysisData GraphicsEngine::calculateAnalysisData(
    const MeasurementSnapshot& snapshot,
    AnalysisRequest& request, std::optional<GraphicsLengthDisplayUnit> lengthUnit,
    const bool liveRecalculation) const
{
    return calculateSnapshotAnalysisData(snapshot, request,
        lengthUnit.value_or(m_displayOptions.lengthDisplayUnit), liveRecalculation);
}

AnalysisData GraphicsEngine::calculateSnapshotAnalysisData(
    const MeasurementSnapshot& snapshot, AnalysisRequest& request,
    const GraphicsLengthDisplayUnit lengthUnit, const bool liveRecalculation)
{
    if (!request.sourceKind.has_value())
    {
        request.sourceKind = snapshot.kind;
    }
    else if (*request.sourceKind != snapshot.kind)
    {
        throw std::runtime_error("The analysis request payload kind does not match its captured source.");
    }
    if (!request.rangeChannel.has_value())
    {
        request.rangeChannel = snapshot.rangeChannel;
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

        if (!liveRecalculation)
        {
            qInfo().nospace() << "[GraphicsEngine] Range analysis requested: mode="
                              << static_cast<int>(request.mode)
                              << ", channel=" << static_cast<int>(*request.rangeChannel)
                              << ", frame=" << frame.width << 'x' << frame.height
                              << ", center=" << request.region.center
                              << ", size=" << request.region.width << 'x' << request.region.height
                              << ", angle=" << request.region.angle
                              << ", generation=" << snapshot.generation;
        }
        return AnalysisDataBuilder::fromRangeFrame(
            frame,
            *snapshot.rangeChannel,
            request,
            lengthUnit);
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

const GraphicsFrame* GraphicsEngine::liveSourceFrame(const QString& sourceId) const noexcept
{
    const QString canonicalSource = AnalysisSourceResolver::canonicalSourceId(sourceId);
    if (m_namedImagePreviewActive)
    {
        const auto it = m_sourceFrames.constFind(canonicalSource);
        return it == m_sourceFrames.cend() ? nullptr : it.value().get();
    }
    return m_currentFrame.get();
}

const GraphicsFrame* GraphicsEngine::sourceProvenanceFrame(const QString& resourceId) const noexcept
{
    if (m_namedImagePreviewActive) return liveSourceFrame(resourceId);
    for (auto it = m_sourceFrames.cbegin(); it != m_sourceFrames.cend(); ++it)
    {
        const QString prefix = QStringLiteral("source.%1:%2/")
            .arg(it.key().toUtf8().size())
            .arg(it.key());
        if (resourceId.startsWith(prefix)) return it.value().get();
    }
    return liveSourceFrame(resourceId);
}

std::optional<MeasurementSnapshot> GraphicsEngine::captureLiveSnapshot(
    const QString& sourceId,
    const AnalysisSourceKind kind,
    const std::optional<RangeFrameChannel> rangeChannel) const
{
    const QString canonicalSource = AnalysisSourceResolver::canonicalSourceId(sourceId);
    const GraphicsFrame* const frame = liveSourceFrame(canonicalSource);
    if (frame == nullptr)
    {
        return std::nullopt;
    }

    bool matched = false;
    std::optional<MeasurementSnapshot> snapshot;
    const std::uint64_t generation = measurementGeneration(canonicalSource);
    if (kind == AnalysisSourceKind::Image)
    {
        for (const GraphicsImageResource& resource : frame->images)
        {
            if (QString::fromStdString(resource.descriptor.id) == canonicalSource
                || (canonicalSource == QStringLiteral("__default__") && frame->images.size() == 1)
                || (m_namedImagePreviewActive && frame->images.size() == 1))
            {
                snapshot = MeasurementSnapshot::fromGraphicsImage(
                    canonicalSource, generation, resource.payload);
                const GraphicsFrame* const sourceFrame = sourceProvenanceFrame(canonicalSource);
                if (sourceFrame != nullptr)
                {
                    snapshot->producerFrameId = QString::fromStdString(sourceFrame->metadata.frameId);
                }
                matched = true;
                break;
            }
        }
    }
    else
    {
        for (const GraphicsRangeResource& resource : frame->ranges)
        {
            if ((QString::fromStdString(resource.descriptor.id) == canonicalSource
                 || (canonicalSource == QStringLiteral("__default__") && frame->ranges.size() == 1))
                && rangeChannel.has_value()
                && rangeFrameHasChannel(resource.payload, *rangeChannel))
            {
                snapshot = MeasurementSnapshot::fromRangeFrame(
                    canonicalSource,
                    generation,
                    resource.payload,
                    resource.payload.sensorType.empty()
                        ? QStringLiteral("RangeFrame")
                        : QString::fromStdString(resource.payload.sensorType),
                    rangeChannel);
                matched = true;
                break;
            }
        }
    }
    if (!matched)
    {
        return std::nullopt;
    }

    return snapshot;
}

bool GraphicsEngine::liveBindingAvailable(const LiveAnalysisBinding& binding) const
{
    if (binding.fieldUnavailable
        || binding.sourceRegistryEpoch != m_liveSourceRegistryEpoch
        || binding.sourceEpoch != m_liveSourceEpochs.value(binding.sourceId, 0)
        || binding.regionEpoch != m_liveRegionEpochs.value(binding.request.region.key(), 0))
    {
        return false;
    }
    if (binding.request.region.id != 0)
    {
        const QVector<AnalysisRegion> regions = m_imageBackend->analysisRegions(binding.sourceId);
        if (std::none_of(regions.cbegin(), regions.cend(), [&binding](const AnalysisRegion& region)
                         { return region.id == binding.request.region.id; }))
        {
            return false;
        }
    }
    const GraphicsFrame* const frame = liveSourceFrame(binding.sourceId);
    if (frame == nullptr)
    {
        return false;
    }
    if (binding.sourceKind == AnalysisSourceKind::Image)
    {
        return std::any_of(frame->images.cbegin(), frame->images.cend(), [this, &binding, frame](const GraphicsImageResource& resource)
        {
            return resource.payload.isValid()
                && (QString::fromStdString(resource.descriptor.id) == binding.sourceId
                    || (binding.sourceId == QStringLiteral("__default__") && frame->images.size() == 1)
                    || (m_namedImagePreviewActive && frame->images.size() == 1));
        });
    }
    return binding.rangeChannel.has_value()
        && std::any_of(frame->ranges.cbegin(), frame->ranges.cend(), [&binding, frame](const GraphicsRangeResource& resource)
        {
            return (QString::fromStdString(resource.descriptor.id) == binding.sourceId
                    || (binding.sourceId == QStringLiteral("__default__") && frame->ranges.size() == 1))
                && rangeFrameHasChannel(resource.payload, *binding.rangeChannel);
        });
}

void GraphicsEngine::handleAnalysisPresented(AnalysisResultPtr result, QWidget* view)
{
    ++m_livePresentationRevision;
    if (result == nullptr || !result->isReady())
    {
        return;
    }
    auto* plot = qobject_cast<PlotViewWidget*>(view);
    if (plot == nullptr || isMeasurementMode(result->mode))
    {
        return;
    }

    auto existing = std::find_if(m_liveAnalysisBindings.begin(), m_liveAnalysisBindings.end(),
                                 [plot](const LiveAnalysisBinding& binding)
                                 { return binding.plot == plot; });
    if (existing == m_liveAnalysisBindings.end())
    {
        LiveAnalysisBinding binding;
        binding.plot = plot;
        m_liveAnalysisBindings.push_back(std::move(binding));
        existing = std::prev(m_liveAnalysisBindings.end());
        existing->plotDestroyedConnection = connect(plot, &QObject::destroyed, this, [this, plot]()
        {
            m_liveAnalysisBindings.erase(
                std::remove_if(m_liveAnalysisBindings.begin(), m_liveAnalysisBindings.end(),
                               [plot](const LiveAnalysisBinding& binding)
                               { return binding.statisticsRow < 0 && (binding.plot.isNull() || binding.plot.data() == plot); }),
                m_liveAnalysisBindings.end());
        });
    }
    existing->request = result->request;
    existing->displayedRequest = result->request;
    existing->sourceId = AnalysisSourceResolver::canonicalSourceId(result->source.sourceId);
    existing->sourceKind = result->source.kind;
    existing->rangeChannel = result->source.rangeChannel;
    existing->fieldIds = result->compatibilityData != nullptr
        ? analysisSourceFieldIds(*result->compatibilityData) : QVector<QString>{};
    existing->statisticsRow = -1;
    const auto epochIt = m_queuedResultEpochs.find(result->resultId);
    const LiveBindingEpochs epochs = epochIt == m_queuedResultEpochs.end()
        ? LiveBindingEpochs{existing->sourceId,
                            m_liveSourceEpochs.value(existing->sourceId, 0),
                            m_liveRegionEpochs.value(result->region.key(), 0),
                            m_liveSourceRegistryEpoch}
        : epochIt.value();
    if (epochIt != m_queuedResultEpochs.end()) m_queuedResultEpochs.erase(epochIt);
    existing->sourceEpoch = epochs.sourceEpoch;
    existing->regionEpoch = epochs.regionEpoch;
    existing->sourceRegistryEpoch = epochs.sourceRegistryEpoch;
    existing->displayedGeneration = result->source.generation;
    existing->fieldUnavailable = false;
    plot->setLiveControlVisible(true);
    plot->setLiveControlState(existing->live, liveBindingAvailable(*existing));
}

void GraphicsEngine::handleLivePlotModeRequested(PlotViewWidget* const plot, const bool live)
{
    auto it = std::find_if(m_liveAnalysisBindings.begin(), m_liveAnalysisBindings.end(),
                           [plot](const LiveAnalysisBinding& binding) { return binding.plot == plot; });
    if (it == m_liveAnalysisBindings.end() || !liveBindingAvailable(*it))
    {
        if (plot != nullptr && it != m_liveAnalysisBindings.end())
        {
            plot->setLiveControlState(false, false);
        }
        return;
    }
    setLiveAnalysisBinding(it->bindingId, live);
}

void GraphicsEngine::handleLiveStatisticsModeRequested(const int row, const bool live)
{
    auto it = std::find_if(m_liveAnalysisBindings.begin(), m_liveAnalysisBindings.end(),
                           [row](const LiveAnalysisBinding& binding)
                           { return binding.statisticsRow == row; });
    if (it == m_liveAnalysisBindings.end() || !liveBindingAvailable(*it))
    {
        m_analysisPanelManager->setStatisticsLiveModeState(row, false, false);
        return;
    }
    setLiveAnalysisBinding(it->bindingId, live);
}

QJsonArray GraphicsEngine::liveAnalysisBindings() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    QJsonArray copied;
    for (const auto& binding : m_liveAnalysisBindings)
    {
        if (binding.statisticsRow < 0 && binding.plot.isNull()) continue;
        const auto mode = binding.statisticsRow >= 0 ? QStringLiteral("measure")
            : binding.request.mode == AnalysisMode::Histogram ? QStringLiteral("histogram")
            : binding.request.mode == AnalysisMode::ProjectionProfile ? QStringLiteral("projection") : QStringLiteral("line-profile");
        QJsonArray fields;
        if (binding.statisticsRow >= 0) fields.append(binding.fieldId);
        else for (const auto& field : binding.fieldIds) fields.append(field);
        const bool available = liveBindingAvailable(binding);
        copied.append(QJsonObject{{"bindingId", binding.bindingId.toString(QUuid::WithoutBraces)},
            {"kind", binding.statisticsRow >= 0 ? "measure-row" : "plot"}, {"mode", mode},
            {"sourceId", binding.sourceId}, {"sourceKind", binding.sourceKind == AnalysisSourceKind::Image ? "image" : "range"},
            {"rangeChannel", binding.rangeChannel ? QJsonValue(*binding.rangeChannel == RangeFrameChannel::Range ? "range"
                : *binding.rangeChannel == RangeFrameChannel::Intensity ? "intensity" : "confidence") : QJsonValue(QJsonValue::Null)},
            {"roiId", QString::number(binding.request.region.id)}, {"fieldIds", fields},
            {"live", binding.live && available}, {"available", available},
            {"displayedGeneration", QString::number(binding.displayedGeneration)}, {"refreshPending", binding.refreshPending}});
    }
    return copied;
}

bool GraphicsEngine::setLiveAnalysisBinding(const QUuid& bindingId, const bool live)
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto it = std::find_if(m_liveAnalysisBindings.begin(), m_liveAnalysisBindings.end(),
        [&bindingId](const LiveAnalysisBinding& binding) { return binding.bindingId == bindingId; });
    if (it == m_liveAnalysisBindings.end() || !liveBindingAvailable(*it)) return false;
    ++m_livePresentationRevision;
    it->live = live;
    if (it->plot) it->plot->setLiveControlState(live, true);
    else if (it->statisticsRow >= 0) m_analysisPanelManager->setStatisticsLiveModeState(it->statisticsRow, live, true);
    if (live) recalculateLiveBinding(*it);
    return !live || (it->live && liveBindingAvailable(*it));
}

void GraphicsEngine::handleHistogramBinSettingsRequested(
    PlotViewWidget* const plot,
    const QUuid& resultId,
    AnalysisRequest request)
{
    ++m_livePresentationRevision;
    auto it = std::find_if(m_liveAnalysisBindings.begin(), m_liveAnalysisBindings.end(),
                           [plot](const LiveAnalysisBinding& binding) { return binding.plot == plot; });
    if (it == m_liveAnalysisBindings.end())
    {
        recalculateHistogramFromPlot(resultId, std::move(request));
        return;
    }
    request.sourceKind = it->sourceKind;
    request.rangeChannel = it->rangeChannel;
    request.region.sourceId = it->sourceId;
    if (it->live)
    {
        it->request = std::move(request);
        recalculateLiveBinding(*it);
        return;
    }

    if (!resultId.isNull())
    {
        if (!liveBindingAvailable(*it))
        {
            plot->setLiveControlState(false, false);
            return;
        }
        // Preserve the existing explicit, linked result path while the original
        // immutable snapshot is still the one displayed by this Static plot.
        recalculateHistogramFromPlot(resultId, std::move(request));
        return;
    }

    const auto snapshot = captureLiveSnapshot(it->sourceId, it->sourceKind, it->rangeChannel);
    if (!snapshot.has_value() || snapshot->generation != it->displayedGeneration
        || it->regionEpoch != m_liveRegionEpochs.value(it->request.region.key(), 0)
        || it->sourceEpoch != m_liveSourceEpochs.value(it->sourceId, 0)
        || it->sourceRegistryEpoch != m_liveSourceRegistryEpoch)
    {
        AnalysisResult stale = AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::UnsupportedSource,
            QStringLiteral("The source frame changed; Histogram bin settings were not applied to a different frame."));
        queueAnalysisResult(std::move(stale));
        return;
    }
    try
    {
        AnalysisData analysisData = calculateAnalysisData(*snapshot, request);
        const QVector<QString> currentFieldIds = analysisSourceFieldIds(analysisData);
        QVector<QString> expectedFieldIds = it->fieldIds;
        std::sort(expectedFieldIds.begin(), expectedFieldIds.end());
        if (!currentFieldIds.isEmpty() && !expectedFieldIds.isEmpty()
            && currentFieldIds != expectedFieldIds)
        {
            queueAnalysisResult(AnalysisCompatibilityAdapter::error(
                request,
                snapshot,
                AnalysisErrorCode::UnsupportedSource,
                QStringLiteral("The source field changed; Histogram bin settings were not applied to a different field.")));
            return;
        }
        if (plot != nullptr)
        {
            plot->refreshAnalysisData(analysisData);
            plot->setAnalysisRequest(request);
            plot->setAnalysisResultId({});
        }
        it->request = request;
        it->displayedRequest = request;
        it->displayedGeneration = snapshot->generation;
    }
    catch (const std::exception& exception)
    {
        queueAnalysisResult(AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Histogram recalculation failed: %1").arg(QString::fromUtf8(exception.what()))));
    }
}

void GraphicsEngine::handleLiveRegionChanged(AnalysisRegion region)
{
    ++m_livePresentationRevision;
    const AnalysisRegionKey key = region.key();
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        if (binding.request.region.key() != key
            || binding.regionEpoch != m_liveRegionEpochs.value(key, 0))
        {
            continue;
        }
        binding.request.region = region;
        if (binding.live)
        {
            recalculateLiveBinding(binding);
        }
        else if (binding.plot != nullptr)
        {
            binding.plot->setLiveControlState(false, liveBindingAvailable(binding));
        }
        else if (binding.statisticsRow >= 0)
        {
            m_analysisPanelManager->setStatisticsLiveModeState(
                binding.statisticsRow, false, liveBindingAvailable(binding));
        }
    }
}

void GraphicsEngine::handleLiveRegionRemoved(const AnalysisRegionKey& regionKey)
{
    ++m_livePresentationRevision;
    std::uint64_t& epoch = m_liveRegionEpochs[regionKey];
    if (epoch < (std::numeric_limits<std::uint64_t>::max)())
    {
        ++epoch;
    }
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        if (binding.request.region.key() != regionKey)
        {
            continue;
        }
        binding.live = false;
        if (binding.plot != nullptr)
        {
            binding.plot->setLiveControlState(false, false);
        }
        else if (binding.statisticsRow >= 0)
        {
            m_analysisPanelManager->setStatisticsLiveModeState(
                binding.statisticsRow, false, false);
        }
    }
}

void GraphicsEngine::refreshLiveAnalysisForSource(const QString& sourceId)
{
    const QString canonicalSource = AnalysisSourceResolver::canonicalSourceId(sourceId);
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        if (binding.sourceId == canonicalSource && binding.live)
        {
            if (m_diagnosticsEnabled)
            {
                ++m_liveAnalysisRequests;
            }
            binding.refreshPending = true;
        }
    }
    refreshLiveAnalysisAvailability();

}

void GraphicsEngine::setLiveAnalysisMaxHz(int maxHz)
{
    Q_ASSERT(QThread::currentThread() == thread());
    m_liveAnalysisMaxHz = std::clamp(maxHz, 0, 1000);
}

void GraphicsEngine::flushLiveAnalysis()
{
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        if (!binding.refreshPending) continue;
        binding.refreshPending = false;
        if (binding.live && liveBindingAvailable(binding)) recalculateLiveBinding(binding);
        else if (m_diagnosticsEnabled) ++m_liveAnalysisSkipped;
    }
    refreshLiveAnalysisAvailability();
}

void GraphicsEngine::refreshLiveAnalysisAvailability()
{
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        const bool available = liveBindingAvailable(binding);
        if (!available)
        {
            binding.live = false;
        }
        if (binding.plot != nullptr)
        {
            binding.plot->setLiveControlState(binding.live && available, available);
        }
        else if (binding.statisticsRow >= 0)
        {
            m_analysisPanelManager->setStatisticsLiveModeState(
                binding.statisticsRow, binding.live && available, available);
        }
    }
}

void GraphicsEngine::clearLiveAnalysisBindings()
{
    ++m_livePresentationRevision;
    m_liveAnalysisBindings.clear();
    m_liveRegionEpochs.clear();
    m_liveSourceEpochs.clear();
    m_queuedResultEpochs.clear();
    m_analysisPanelManager->setStatisticsLiveControlsVisible(false);
}

void GraphicsEngine::invalidateLiveSource(const QString& sourceId)
{
    std::uint64_t& epoch = m_liveSourceEpochs[AnalysisSourceResolver::canonicalSourceId(sourceId)];
    if (epoch < (std::numeric_limits<std::uint64_t>::max)())
    {
        ++epoch;
    }
    refreshLiveAnalysisAvailability();
}

void GraphicsEngine::recalculateLiveBinding(LiveAnalysisBinding& binding)
{
    if (!binding.live || !liveBindingAvailable(binding))
    {
        refreshLiveAnalysisAvailability();
        return;
    }
    QElapsedTimer liveTimer;
    if (m_diagnosticsEnabled) liveTimer.start();
    const auto recordLiveTiming = qScopeGuard([this, &liveTimer]()
    {
        if (liveTimer.isValid()) m_diagnosticLiveAnalysis.add(liveTimer.nsecsElapsed() / 1000);
    });
    auto snapshot = captureLiveSnapshot(binding.sourceId, binding.sourceKind, binding.rangeChannel);
    if (!snapshot.has_value())
    {
        refreshLiveAnalysisAvailability();
        return;
    }
    AnalysisRequest request = binding.request;
    request.sourceKind = binding.sourceKind;
    request.rangeChannel = binding.rangeChannel;
    request.region.sourceId = binding.sourceId;
    if (request.region.id == 0 && request.region.shape == AnalysisRegionShape::Rectangle)
    {
        const int width = snapshot->nativeImage.has_value() ? snapshot->nativeImage->width
            : (snapshot->rangeFrame.has_value() ? snapshot->rangeFrame->width : 0);
        const int height = snapshot->nativeImage.has_value() ? snapshot->nativeImage->height
            : (snapshot->rangeFrame.has_value() ? snapshot->rangeFrame->height : 0);
        if (width > 0 && height > 0)
        {
            request.region.center = QPointF((static_cast<double>(width) - 1.0) / 2.0,
                                            (static_cast<double>(height) - 1.0) / 2.0);
            request.region.width = static_cast<double>(width);
            request.region.height = static_cast<double>(height);
            request.region.angle = 0.0;
        }
    }
    if (request.region.id != 0)
    {
        const QVector<AnalysisRegion> regions = m_imageBackend->analysisRegions(binding.sourceId);
        const auto region = std::find_if(regions.cbegin(), regions.cend(), [&request](const AnalysisRegion& candidate)
                                         { return candidate.id == request.region.id; });
        if (region == regions.cend())
        {
            refreshLiveAnalysisAvailability();
            return;
        }
        request.region = *region;
        request.region.sourceId = binding.sourceId;
    }
    try
    {
        AnalysisData analysisData = calculateAnalysisData(*snapshot, request, {}, true);
        if (liveTimer.isValid())
        {
            m_diagnosticLiveAnalysis.add(liveTimer.nsecsElapsed() / 1000);
            liveTimer.invalidate();
        }
        applyLiveAnalysisData(binding, std::move(request), std::move(analysisData), snapshot->generation);
    }
    catch (const std::exception&)
    {
        // A live view keeps its last valid data until its source can be measured again.
    }
    catch (...)
    {
        // Keep accepted-frame presentation free of per-frame error tabs and log spam.
    }
}

void GraphicsEngine::applyLiveAnalysisData(LiveAnalysisBinding& binding,
    AnalysisRequest request, AnalysisData analysisData, const std::uint64_t generation)
{
    QElapsedTimer elapsed;
    if (m_diagnosticsEnabled) elapsed.start();
    const auto timing = qScopeGuard([this, &elapsed]()
    { if (elapsed.isValid()) m_diagnosticLiveAnalysisGui.add(elapsed.nsecsElapsed() / 1000); });
    if (binding.statisticsRow >= 0)
    {
        const auto statistic = std::find_if(analysisData.statistics.cbegin(), analysisData.statistics.cend(),
                                            [&binding](const AnalysisStatistics& value)
                                            { return QString::fromStdString(value.field.id) == binding.fieldId; });
        if (statistic == analysisData.statistics.cend())
        {
            if (analysisSourceFieldIds(analysisData).isEmpty()) return;
            binding.fieldUnavailable = true;
            binding.live = false;
            m_analysisPanelManager->setStatisticsLiveModeState(
                binding.statisticsRow, false, false);
            refreshLiveAnalysisAvailability();
            return;
        }
        analysisData.statistics = {*statistic};
        analysisData.resultTime = QDateTime::currentDateTime();
        m_analysisPanelManager->updateStatisticsEntryAt(binding.statisticsRow, analysisData);
        binding.request = request;
        binding.displayedRequest = request;
        binding.displayedGeneration = generation;
    }
    else if (binding.plot != nullptr)
    {
        const QVector<QString> currentFieldIds = analysisSourceFieldIds(analysisData);
        QVector<QString> expectedFieldIds = binding.fieldIds;
        std::sort(expectedFieldIds.begin(), expectedFieldIds.end());
        if (!currentFieldIds.isEmpty() && !expectedFieldIds.isEmpty()
            && currentFieldIds != expectedFieldIds)
        {
            binding.fieldUnavailable = true;
            binding.live = false;
            binding.plot->setLiveControlState(false, false);
            refreshLiveAnalysisAvailability();
            return;
        }
        binding.plot->refreshAnalysisData(analysisData);
        binding.plot->setAnalysisRequest(request);
        binding.plot->setAnalysisResultId({});
        if (expectedFieldIds.isEmpty() && !currentFieldIds.isEmpty())
        {
            binding.fieldIds = currentFieldIds;
        }
        binding.request = request;
        binding.displayedRequest = request;
        binding.displayedGeneration = generation;
    }
}

void GraphicsEngine::showAnalysisFromRequest(AnalysisRequest request)
{
    queueAnalysisResult(calculateAnalysisRequest(std::move(request)));
}

AnalysisResultPtr GraphicsEngine::requestAnalysis(AnalysisRequest request, bool present)
{
    Q_ASSERT(QThread::currentThread() == thread());
    return queueAnalysisResult(calculateAnalysisRequest(std::move(request)), present);
}

QVector<AnalysisResultPtr> GraphicsEngine::analysisResults() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    return m_analysisResultStore.results();
}

AnalysisResultPtr GraphicsEngine::analysisResult(const QUuid& id) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    for (const auto& result : m_analysisResultStore.results())
        if (result && result->resultId == id) return result;
    return {};
}

std::optional<PlotInteractionState> GraphicsEngine::analysisInteraction(const QUuid& resultId) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    return plot ? std::optional<PlotInteractionState>(plot->interactionState()) : std::nullopt;
}
bool GraphicsEngine::setAnalysisInteraction(const QUuid& resultId, const PlotInteractionState& state)
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    return plot && plot->setInteractionState(state);
}
bool GraphicsEngine::clearAnalysisInteraction(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    if (!plot) return false;
    plot->clearInteractionState(); return true;
}

std::optional<PlotViewSettings> GraphicsEngine::analysisViewSettings(const QUuid& resultId) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    return plot ? std::optional<PlotViewSettings>(plot->viewSettings()) : std::nullopt;
}
bool GraphicsEngine::setAnalysisViewSettings(const QUuid& resultId, const PlotViewSettings& settings)
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    return plot && plot->setViewSettings(settings);
}
bool GraphicsEngine::fitAnalysisView(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    if (!plot) return false;
    plot->fitToData(); return true;
}

AnalysisResultPtr GraphicsEngine::requestAnalysis(AnalysisRequest request, MeasurementSnapshot snapshot, bool present)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const auto unit = snapshot.rangeFrame ? std::optional<GraphicsLengthDisplayUnit>(GraphicsLengthDisplayUnit::Automatic) : std::nullopt;
    return queueAnalysisResult(calculateCapturedAnalysis(std::move(request), std::move(snapshot), unit), present);
}

AnalysisResult GraphicsEngine::calculateAnalysisRequest(AnalysisRequest request)
{
    const QString unsupportedReason = AnalysisDataBuilder::unsupportedReason(request);
    if (!unsupportedReason.isEmpty())
    {
        return (AnalysisCompatibilityAdapter::error(
            request,
            std::nullopt,
            AnalysisErrorCode::InvalidRequest,
            unsupportedReason));
    }

    const AnalysisSourceResolver resolver = analysisSourceResolver();
    std::optional<MeasurementSnapshot> snapshot = resolver.capture(request);
    if (!snapshot.has_value())
    {
        return (resolver.missingSource(
            request,
            QStringLiteral("No accepted GraphicsFrame source is available for this analysis.")));
    }

    if (request.region.sourceId.trimmed().isEmpty())
    {
        request.region.sourceId = snapshot->sourceId;
    }
    else if (AnalysisSourceResolver::canonicalSourceId(request.region.sourceId) != snapshot->sourceId)
    {
        return (AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::UnsupportedSource,
            QStringLiteral("The requested source is not the active accepted source.")));
    }

    if (snapshot->kind == AnalysisSourceKind::Image)
    {
        const GraphicsFrame* const sourceFrame = sourceProvenanceFrame(snapshot->sourceId);
        if (sourceFrame != nullptr)
        {
            snapshot->producerFrameId = QString::fromStdString(sourceFrame->metadata.frameId);
        }
    }

    return calculateCapturedAnalysis(std::move(request), std::move(snapshot));
}

AnalysisResult GraphicsEngine::calculateCapturedAnalysis(AnalysisRequest request, std::optional<MeasurementSnapshot> snapshot,
                                                       std::optional<GraphicsLengthDisplayUnit> lengthUnit)
{
    Q_ASSERT(snapshot.has_value());
    const auto& source = *snapshot;
    const auto reason = AnalysisDataBuilder::unsupportedReason(request);
    if (!reason.isEmpty()) return AnalysisCompatibilityAdapter::error(request, snapshot, AnalysisErrorCode::InvalidRequest, reason);
    if (!source.isValid()) return AnalysisCompatibilityAdapter::error(request, snapshot, AnalysisErrorCode::EmptySource, QStringLiteral("Captured analysis source is invalid."));
    if (!request.region.sourceId.isEmpty() && request.region.sourceId != source.sourceId)
        return AnalysisCompatibilityAdapter::error(request, snapshot, AnalysisErrorCode::UnsupportedSource, QStringLiteral("The request does not identify the captured source."));
    request.region.sourceId = source.sourceId;
    try
    {
        QElapsedTimer diagnosticTiming;
        if (graphicsDiagnosticLog().isDebugEnabled()) diagnosticTiming.start();
        AnalysisData analysisData = calculateAnalysisData(*snapshot, request, lengthUnit);
        if (diagnosticTiming.isValid()) logGraphicsDiagnostic("analysis_calculation", {
            {"mode", static_cast<int>(request.mode)}, {"sourceId", snapshot->sourceId},
            {"generation", QString::number(snapshot->generation)}, {"elapsedUs", diagnosticTiming.nsecsElapsed() / 1000.0}});

        qInfo().nospace() << "[GraphicsEngine] Analysis calculated: mode="
                          << static_cast<int>(analysisData.mode)
                          << ", series=" << analysisData.series.size()
                          << ", statistics=" << analysisData.statistics.size()
                          << ", generation=" << snapshot->generation;
        return (AnalysisCompatibilityAdapter::fromLegacy(
            std::move(analysisData),
            request,
            *snapshot));
    }
    catch (const std::invalid_argument& exception)
    {
        return (AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::InvalidRequest,
            QStringLiteral("Analysis request is unsupported: %1").arg(
                QString::fromUtf8(exception.what()))));
    }
    catch (const std::exception& exception)
    {
        return (AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Analysis calculation failed: %1").arg(QString::fromUtf8(exception.what()))));
    }
    catch (...)
    {
        return (AnalysisCompatibilityAdapter::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Analysis calculation failed with an unknown error.")));
    }
}

void GraphicsEngine::recalculateHistogramFromPlot(const QUuid& resultId, AnalysisRequest request)
{
    recalculateAnalysis(resultId, std::move(request), std::nullopt, true);
}

AnalysisResultPtr GraphicsEngine::recalculateAnalysis(const QUuid& resultId, AnalysisRequest request,
    std::optional<MeasurementSnapshot> snapshot, bool present)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const auto parent = analysisResult(resultId); if (!parent) return nullptr;
    const auto refuse = [&](AnalysisErrorCode code, const QString& diagnostic) {
        auto result = AnalysisCompatibilityAdapter::error(request, snapshot, code, diagnostic);
        result.parentResultId = resultId;
        return queueAnalysisResult(std::move(result), present);
    };
    if (request.mode != parent->request.mode || request.sourceKind.value_or(parent->source.kind) != parent->source.kind
        || request.rangeChannel.value_or(parent->source.rangeChannel.value_or(RangeFrameChannel::Range)) != parent->source.rangeChannel.value_or(RangeFrameChannel::Range))
        return refuse(AnalysisErrorCode::InvalidRequest, "Linked recalculation must retain the original mode, source kind and field/channel.");
    request.colorView = parent->request.colorView;
    if (!request.sourceKind) request.sourceKind = parent->source.kind;
    if (!request.rangeChannel) request.rangeChannel = parent->source.rangeChannel;
    const auto unsupported = AnalysisDataBuilder::unsupportedReason(request);
    if (!unsupported.isEmpty()) return refuse(AnalysisErrorCode::InvalidRequest, unsupported);
    const bool explicitCapture = snapshot.has_value();
    if (!snapshot) snapshot = analysisSourceResolver().capture(request);
    if (!snapshot) return refuse(AnalysisErrorCode::EmptySource, "The original analysis input is unavailable.");
    if (parent->source.sourceId != snapshot->sourceId || parent->source.generation != snapshot->generation
        || parent->source.kind != snapshot->kind || parent->source.rangeChannel != snapshot->rangeChannel
        || parent->source.inputId != snapshot->inputId || parent->source.resourceId != snapshot->resourceId)
        return refuse(AnalysisErrorCode::UnsupportedSource, "The original input changed; recalculation was not applied to a different frame/resource.");
    if (AnalysisSourceResolver::canonicalSourceId(request.region.sourceId) != snapshot->sourceId)
        return refuse(AnalysisErrorCode::UnsupportedSource, "Recalculation geometry must belong to the original source.");
    auto result = calculateCapturedAnalysis(std::move(request), std::move(snapshot),
        explicitCapture ? std::optional<GraphicsLengthDisplayUnit>(GraphicsLengthDisplayUnit::Automatic) : std::nullopt);
    if (result.isReady() && !parent->source.fieldIds.isEmpty() && result.source.fieldIds != parent->source.fieldIds) {
        auto error = AnalysisCompatibilityAdapter::error(result.request, std::nullopt, AnalysisErrorCode::UnsupportedSource,
            "The original source field changed; recalculation was refused.");
        error.source = result.source; result = std::move(error);
    }
    result.parentResultId = resultId;
    return queueAnalysisResult(std::move(result), present);
}

bool GraphicsEngine::presentAnalysisResult(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const auto result = analysisResult(resultId);
    if (!result) return false;
    queueAnalysisPresentation(result);
    return true;
}

bool GraphicsEngine::closeAnalysisResultViews(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const bool pending = m_pendingAnalysisPresentations.remove(resultId);
    return m_analysisPanelManager->closeResultViews(resultId) || pending;
}

bool GraphicsEngine::removeAnalysisResult(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!m_analysisResultStore.contains(resultId)) return false;
    closeAnalysisResultViews(resultId);
    return m_analysisResultStore.remove(resultId);
}

AnalysisResultPtr GraphicsEngine::queueAnalysisResult(AnalysisResult result, bool present)
{
    const auto published = m_analysisResultStore.append(std::move(result));
    const QString sourceId = AnalysisSourceResolver::canonicalSourceId(published->source.sourceId);
    m_queuedResultEpochs.insert(published->resultId, {
        sourceId, m_liveSourceEpochs.value(sourceId, 0),
        m_liveRegionEpochs.value(published->region.key(), 0), m_liveSourceRegistryEpoch});
    if (present) queueAnalysisPresentation(published);
    return published;
}

void GraphicsEngine::queueAnalysisPresentation(AnalysisResultPtr published)
{
    if (m_pendingAnalysisPresentations.contains(published->resultId)) return;
    const auto ticket = ++m_analysisPresentationSequence;
    m_pendingAnalysisPresentations.insert(published->resultId, ticket);
    // Opening an analysis tab changes the splitter layout. Queue that work so
    // a context-menu/overlay event finishes before it can resize the active
    // Range2D view or receive another live frame.
    QMetaObject::invokeMethod(this, [this, published, ticket]()
    {
        if (m_pendingAnalysisPresentations.value(published->resultId) != ticket || !m_analysisResultStore.contains(published->resultId))
        {
            qInfo().nospace() << "[GraphicsEngine] Skipping removed analysis result: result="
                              << published->resultId.toString(QUuid::WithoutBraces);
            return;
        }
        m_pendingAnalysisPresentations.remove(published->resultId);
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
    const auto liveBinding = std::find_if(
        m_liveAnalysisBindings.begin(), m_liveAnalysisBindings.end(),
        [source](const LiveAnalysisBinding& binding) { return binding.plot == source; });
    if (liveBinding != m_liveAnalysisBindings.end())
    {
        if (liveBinding->live)
        {
            if (liveBindingAvailable(*liveBinding) && liveBinding->request.region.id != 0)
            {
                // The native source-qualified geometry signal refreshes this binding
                // in place; do not resolve against whichever source is active now.
                m_imageBackend->setLineProfileLine(
                    liveBinding->sourceId, liveBinding->request.region.id, line);
            }
            return;
        }

        AnalysisRequest request = liveBinding->displayedRequest;
        request.mode = AnalysisMode::LineProfile;
        request.sourceKind = liveBinding->sourceKind;
        request.rangeChannel = liveBinding->rangeChannel;
        request.region.sourceId = liveBinding->sourceId;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = line;
        const auto snapshot = liveBindingAvailable(*liveBinding)
            ? captureLiveSnapshot(liveBinding->sourceId, liveBinding->sourceKind, liveBinding->rangeChannel)
            : std::optional<MeasurementSnapshot>{};
        if (!snapshot.has_value() || snapshot->generation != liveBinding->displayedGeneration)
        {
            queueAnalysisResult(AnalysisCompatibilityAdapter::error(
                request,
                snapshot,
                AnalysisErrorCode::UnsupportedSource,
                QStringLiteral("The displayed source frame is no longer available for this line edit.")));
            return;
        }
        try
        {
            AnalysisData analysisData = calculateAnalysisData(*snapshot, request);
            if (!analysisData.region.line.isNull())
            {
                m_imageBackend->setLineProfileLine(
                    liveBinding->sourceId, liveBinding->request.region.id, analysisData.region.line);
            }
            const std::optional<QUuid> parentResultId = source->analysisResultId().isNull()
                ? std::nullopt : std::optional<QUuid>(source->analysisResultId());
            queueAnalysisResult(AnalysisCompatibilityAdapter::fromLegacy(
                std::move(analysisData), request, *snapshot, parentResultId));
        }
        catch (const std::exception& exception)
        {
            queueAnalysisResult(AnalysisCompatibilityAdapter::error(
                request,
                snapshot,
                AnalysisErrorCode::CalculationFailed,
                QStringLiteral("Line profile recalculation failed: %1").arg(QString::fromUtf8(exception.what()))));
        }
        return;
    }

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
        ? AnalysisRegionKey{AnalysisSourceResolver::canonicalSourceId(m_imageBackend->activeSource()), 0}
        : source->analysisRegionKey();
    request.region.sourceId = sourceKey.sourceId.isEmpty()
        ? AnalysisSourceResolver::canonicalSourceId(m_imageBackend->activeSource())
        : sourceKey.sourceId;
    request.region.id = sourceKey.regionId;
    request.region.shape = AnalysisRegionShape::Line;
    request.region.line = line;
    const AnalysisSourceResolver resolver = analysisSourceResolver();
    request.sourceKind = parentResult != nullptr && parentResult->request.sourceKind.has_value()
        ? parentResult->request.sourceKind
        : std::optional<AnalysisSourceKind>(resolver.defaultKind());
    request.rangeChannel = parentResult != nullptr && parentResult->request.rangeChannel.has_value()
        ? parentResult->request.rangeChannel
        : resolver.resolveChannel(request);

    const std::optional<MeasurementSnapshot> snapshot = resolver.capture(request);
    const std::optional<QUuid> parentResultId = source == nullptr || source->analysisResultId().isNull()
        ? std::nullopt
        : std::optional<QUuid>(source->analysisResultId());
    if (!snapshot.has_value())
    {
        queueAnalysisResult(resolver.missingSource(
            request,
            QStringLiteral("No accepted GraphicsFrame source is available for this line profile.")));
        return;
    }

    if (AnalysisSourceResolver::canonicalSourceId(request.region.sourceId) != snapshot->sourceId)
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
        AnalysisData analysisData;
        if (snapshot->kind == MeasurementSnapshotKind::RangeFrame
            && snapshot->rangeFrame.has_value())
        {
            analysisData = AnalysisDataBuilder::fromRangeFrame(
                *snapshot->rangeFrame,
                m_activeChannel,
                request,
                m_displayOptions.lengthDisplayUnit);
        }
        else if (snapshot->kind == MeasurementSnapshotKind::Image
                 && snapshot->nativeImage.has_value())
        {
            analysisData = AnalysisDataBuilder::fromGraphicsImage(*snapshot->nativeImage, request);
        }
        else if (snapshot->kind == MeasurementSnapshotKind::Image
                 && snapshot->image.has_value())
        {
            analysisData = AnalysisDataBuilder::fromImage(*snapshot->image, request);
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

        if (!analysisData.region.line.isNull())
        {
            m_imageBackend->setLineProfileLine(analysisData.region.sourceId, analysisData.region.id, analysisData.region.line);
        }
        queueAnalysisResult(AnalysisCompatibilityAdapter::fromLegacy(
            std::move(analysisData),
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
    clearLiveAnalysisBindings();
    m_analysisPanelManager->closeAll();
    m_pendingAnalysisPresentations.clear();
    m_analysisResultStore.clear();
}

bool GraphicsEngine::has2DData() const noexcept
{
    return hasImageDisplayResource() || m_sceneState.hasValidRangeFrame();
}

bool GraphicsEngine::has3DData() const noexcept
{
    return m_sceneState.hasValidRangeFrame()
        || m_sceneState.canDeriveImageSurface()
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

void GraphicsEngine::setDiagnosticsEnabled(bool enabled)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (enabled && !m_diagnosticsEnabled)
    {
        m_diagnosticApply = {};
        ++m_diagnosticEpoch;
        m_diagnosticLiveAnalysis = {};
        m_diagnosticLiveAnalysisGui = {};
        m_diagnosticLivePresentation = {};
        m_liveFrameCoalescedBaseline = presentationStats().coalesced;
        m_liveAnalysisRequests = m_liveAnalysisSkipped = 0;
    }
    m_diagnosticsEnabled = enabled;
    m_vtkBackend->setDiagnosticsEnabled(enabled);
}

QJsonObject GraphicsEngine::diagnosticSnapshot() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!m_diagnosticsEnabled) return {};
    GraphicsDiagnosticBuffers buffers;
    GraphicsDiagnosticBuffers::addFrame(buffers.spans, *m_currentFrame, false);
    for (auto it = m_sourceFrames.cbegin(); it != m_sourceFrames.cend(); ++it)
        GraphicsDiagnosticBuffers::addFrame(buffers.spans, *it.value(), false);
    if (m_sceneState.nativeImage) GraphicsDiagnosticBuffers::addImage(buffers.spans, *m_sceneState.nativeImage, false);
    if (m_sceneState.rangeFrame) GraphicsDiagnosticBuffers::addRange(buffers.spans, *m_sceneState.rangeFrame, false);
    if (m_pointCloudData) GraphicsDiagnosticBuffers::addCloud(buffers.spans, *m_pointCloudData, false);
    if (m_surfaceMeshData) GraphicsDiagnosticBuffers::addSurface(buffers.spans, *m_surfaceMeshData, false);
    if (m_displayedPointCloudSource) GraphicsDiagnosticBuffers::addRange(buffers.spans, *m_displayedPointCloudSource, false);

    m_vtkBackend->appendDiagnosticBuffers(buffers);
    const auto totals = buffers.totals();
    QJsonArray dimensions;
    for (const auto& image : m_currentFrame->images)
        dimensions.append(QJsonObject{{"kind", "image"}, {"id", QString::fromStdString(image.descriptor.id)},
            {"width", image.payload.width}, {"height", image.payload.height}});
    for (const auto& range : m_currentFrame->ranges)
        dimensions.append(QJsonObject{{"kind", "range"}, {"id", QString::fromStdString(range.descriptor.id)},
            {"width", range.payload.width}, {"height", range.payload.height}});
    return {{"scope", "debug-epoch"}, {"currentRevisionDimensions", dimensions},
        {"currentRevisionResources", QJsonObject{
            {"images", static_cast<qint64>(m_currentFrame->images.size())},
            {"ranges", static_cast<qint64>(m_currentFrame->ranges.size())},
            {"pointClouds", static_cast<qint64>(m_currentFrame->pointClouds.size())},
            {"surfaces", static_cast<qint64>(m_currentFrame->surfaces.size())}}}, {"applyCpuWall", m_diagnosticApply.json()},
        {"vtkRenderCpuWall", m_vtkBackend->diagnosticRenderTiming()},
        {"liveAnalysisCpuWall", m_diagnosticLiveAnalysis.json()},
        {"liveAnalysisGuiWall", m_diagnosticLiveAnalysisGui.json()},
        {"livePresentationWall", m_diagnosticLivePresentation.json()},
        {"livePresentation", QJsonObject{
            {"adaptive", true}, {"inFlight", m_livePresentationWork.has_value()},
            {"lastProcessingWallUs", QString::number(m_livePresentationLastCostUs)},
            {"uiSlackMs", m_livePresentationDelayMs}}},
        {"liveAnalysis", QJsonObject{
            {"maxHz", m_liveAnalysisMaxHz},
            {"requests", QString::number(m_liveAnalysisRequests)},
            {"coalescedFrames", QString::number(presentationStats().coalesced >= m_liveFrameCoalescedBaseline
                ? presentationStats().coalesced - m_liveFrameCoalescedBaseline : 0)},
            {"skipped", QString::number(m_liveAnalysisSkipped)},
            {"pending", static_cast<int>(std::count_if(m_liveAnalysisBindings.cbegin(), m_liveAnalysisBindings.cend(),
                [](const LiveAnalysisBinding& binding) { return binding.refreshPending; }))}}},
        {"sourcePayloadBytes", QString::number(totals.sourceBytes)},
        {"derivedExclusivePayloadBytes", QString::number(totals.derivedExclusiveBytes)},
        {"observedPayloadBytes", QString::number(totals.totalBytes)},
        {"reservedVectorCapacityBytes", QString::number(totals.reservedVectorCapacityBytes)},
        {"memoryScope", "sampled-retained-cpu-spans"},
        {"timingScope", "CPU apply/Render calls include rejected/failed attempts; not GPU completion"},
        {"exclusions", "GPU, allocator metadata, image staging, VTK spare capacity, non-contiguous VTK arrays, pending ingress, workers, analysis snapshots, transient peaks"},
        {"activeMode", static_cast<int>(m_displayMode)}, {"namedSourceCount", m_sourceFrames.size()}};
}
