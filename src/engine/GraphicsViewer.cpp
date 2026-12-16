#include "GraphicsViewer.h"
#include "graphics/vtk/surface/RangeSurfaceGeometry.h"
#include "GraphicsDiagnosticBuffers.h"
#include "GraphicsFrameAccounting.h"
#include "GraphicsFrameBuilder.h"
#include "engine/presentation/PresentationScheduler.h"

#include "engine/backends/ImageViewBackend.h"
#include "engine/backends/MultiSourceImageBackend.h"
#include "engine/backends/VtkViewBackend.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/chrome/GraphicsEngineFrame.h"
#include "graphics/ViewportOverlay.h"
#include "engine/color/ColorLayerCatalog.h"
#include "engine/analysis/AnalysisResultFactory.h"
#include "engine/analysis/AnalysisSourceResolver.h"
#include "engine/analysis/AnalysisCalculator.h"
#include "engine/analysis/AnalysisPanelManager.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/io/GraphicsInputFileLoader.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/io/GraphicsSaveCoordinator.h"
#include "engine/io/GraphicsSaveFormatPlan.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/io/GraphicsSaveSnapshot.h"
#include "engine/io/GraphicsLoadFormatPlan.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/GraphicsFileDialog.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/GraphicsMessageBox.h"
#include "engine/VtkOutputRouting.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "engine/settings/GraphicsSettingsPanel.h"
#include "graphics/image/ImageViewWidget.h"
#include <cmath>
#include "graphics/plot/PlotViewWidget.h"

#include <QCoreApplication>
#include <QDir>
#include <QPointer>
#include <QDebug>
#include <QColorSpace>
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
#include <QHideEvent>
#include <QTabBar>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QPromise>
#include <QMetaObject>
#include <QPalette>
#include <QStackedLayout>
#include <QStringList>
#include <QSplitter>
#include <QStatusBar>
#include <QScopeGuard>
#include <QShowEvent>
#include <QSurfaceFormat>
#include <QThread>
#include <QTimer>
#include <QToolBar>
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

namespace
{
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
/** @brief Applies an explicit renderer color edit to the existing global display authority. */
GraphicsDisplayOptions displayWithMapping(GraphicsDisplayOptions display, const ColorMappingSettings& mapping)
{
    display.colorOptions = static_cast<const GraphicsColorOptions&>(mapping);
    display.rainbowRangeMode = mapping.scalarRangeMode == ScalarRangeMode::Fixed
        ? GraphicsDisplayOptions::RainbowRangeMode::Manual : GraphicsDisplayOptions::RainbowRangeMode::Automatic;
    if (mapping.scalarRangeMode != ScalarRangeMode::Fixed)
    {
        display.rainbowRangeFirstFrame = mapping.scalarRangeMode == ScalarRangeMode::FirstFrame;
    }
    display.rainbowManualRanges = mapping.rainbowRanges;
    return display;
}
constexpr QEvent::Type kLatestPresentationEventType =
    static_cast<QEvent::Type>(QEvent::User + 10);
constexpr QEvent::Type kOrderedPresentationEventType =
    static_cast<QEvent::Type>(QEvent::User + 12);

/** @brief Reports admission samples that presentation counters already own. */
static bool presentationOutcomeIsCounterOnly(const char* outcome, const char* reason)
{
    if (QLatin1String(outcome) == QLatin1String("coalesced")
        && QLatin1String(reason) == QLatin1String("latest-only-replaced-by-newer-frame"))
        return true;
    return QLatin1String(outcome) == QLatin1String("skipped")
        && QLatin1String(reason) == QLatin1String("live-presentation-invalidated-before-commit");
}

/**
 * @brief Records a non-presented outcome that is not already a presentation counter.
 *
 * LatestOnly replacement stays in GraphicsPresentationStats.
 * Those samples are not operational log records.
 */
const GraphicsFrame& representativeFrame(const graphics::presentation::PresentationItem& item)
{
    return item.request.isDocument() ? item.request.document.front().frame : item.request.frame;
}

void logPresentationDrop(const graphics::presentation::PresentationItem& item, const char* outcome, const char* reason)
{
    const GraphicsFrame& frame = representativeFrame(item);
    if (QLatin1String(reason) == QLatin1String("invalid-graphics-frame")
        || QLatin1String(reason) == QLatin1String("source-frame-rejected"))
        qWarning().noquote() << "[GraphicsFrame]" << QString::fromStdString(frame.validationFailureReason());
    if (presentationOutcomeIsCounterOnly(outcome, reason))
        return;
    qInfo().noquote() << QStringLiteral("[GraphicsEngine] outcome=%1 reason=%2 slot=%3 sequence=%4 frameId=%5 images=%6 ranges=%7 pointClouds=%8 surfaces=%9")
        .arg(QString::fromLatin1(outcome), QString::fromLatin1(reason))
        .arg(item.request.source.slot).arg(item.admissionSequence)
        .arg(QString::fromStdString(frame.metadata().frameId))
        .arg(frame.images().size()).arg(frame.ranges().size())
        .arg(frame.pointClouds().size()).arg(frame.surfaces().size());
}

/**
 * @brief Delivers one scheduler item's terminal outcome exactly once.
 * @details Touches only item-owned state and never dereferences a viewer, so a caller
 * holding an already-claimed item on its stack can settle it after a commit callback
 * destroyed the viewer (#844). This is the single place that builds the terminal
 * event: `committed` and `root` are attached for `Applied` only.
 */
void deliverSchedulerItemOutcome(graphics::presentation::PresentationItem& item, const GraphicsFrameOutcome outcome,
                                 std::optional<GraphicsSourceRevision> committed,
                                 std::shared_ptr<const GraphicsFrame> root)
{
    if (!item.request.onOutcome) return;
    // Move the observer out first: a reentrant call can then never deliver a second terminal event.
    auto handler = std::move(item.request.onOutcome);
    item.request.onOutcome = nullptr;
    GraphicsFrameEvent event;
    event.ticket = GraphicsFrameTicket{item.request.source, item.admissionSequence};
    event.outcome = outcome;
    // The public contract carries the committed revision and root for Applied only: a
    // commit that failed after a callback destroyed the viewer or replaced the binding
    // may have produced a partial receipt, which never reaches the observer.
    if (outcome == GraphicsFrameOutcome::Applied)
    {
        event.committed = std::move(committed);
        event.root = std::move(root);
    }
    handler(event);
}

/**
 * @brief Delivers one terminal outcome to every not-yet-delivered cancelled item.
 * @details Touches only item-owned completion state (the handler is moved out before
 * invocation, so delivery is exactly-once) and never dereferences a viewer: callers
 * hold the items in a local vector across callback-running steps, and a completion
 * callback may destroy the viewer before the normal dispatch point is reached.
 */
void deliverCancelledSchedulerItems(std::vector<graphics::presentation::PresentationItem>& items,
                                    const GraphicsFrameOutcome outcome, const char* reason)
{
    for (graphics::presentation::PresentationItem& item : items)
    {
        if (!item.request.onOutcome)
        {
            continue;
        }
        logPresentationDrop(item, "cancelled", reason);
        deliverSchedulerItemOutcome(item, outcome, std::nullopt, nullptr);
    }
}

/** Logs a refused admission; the refused request has already been consumed by the scheduler. */
void logPresentationRefusal(const char* outcome, const char* reason, const std::uint32_t slot)
{
    if (outcome == nullptr || reason == nullptr || presentationOutcomeIsCounterOnly(outcome, reason))
        return;
    qInfo().noquote() << QStringLiteral("[GraphicsEngine] outcome=%1 reason=%2 slot=%3")
        .arg(QString::fromLatin1(outcome), QString::fromLatin1(reason)).arg(slot);
}

/** True for a root holding exactly one image and nothing else: it is shown as one named page. */
[[nodiscard]] bool isImageOnlyRoot(const GraphicsFrame& root) noexcept
{
    return root.images().size() == 1 && root.ranges().empty()
        && root.pointClouds().empty() && root.surfaces().empty();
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

struct FileLoadResult
{
    GraphicsSceneFileLoadResult scene;
};

/** Wraps one decoded frame as a one-source scene with an empty descriptor ID. */
[[nodiscard]] GraphicsSceneFileLoadResult wrapSingleSource(GraphicsFrameFileLoadResult&& single)
{
    GraphicsSceneFileLoadResult scene;
    scene.kind = single.kind;
    scene.error = single.error;
    scene.frameError = single.frameError;
    scene.diagnostic = single.diagnostic;
    if (single.succeeded())
    {
        scene.sources.push_back({GraphicsSourceDescriptor{},
                                 std::make_shared<const GraphicsFrame>(std::move(single.frame))});
    }
    return scene;
}

[[nodiscard]] bool hasSurfaceMeshData(const std::shared_ptr<const SurfaceMeshData>& mesh) noexcept
{
    return mesh != nullptr;
}

[[nodiscard]] VtkViewBackend* createVtkBackend(QWidget* parent)
{
    GraphicsViewer::installDefaultSurfaceFormat();
    return new VtkViewBackend(parent);
}

}

struct GraphicsViewer::LivePresentationWork
{
    SchedulerItem item;
    std::shared_ptr<GraphicsFrame> root;
    std::uint64_t epoch = 0;
    std::uint64_t revision = 0;
    std::uint64_t serial = 0;
    quint64 diagnosticEpoch = 0;
    QElapsedTimer elapsed;
    bool applied = false;
    bool hadLiveAnalysis = false;
    std::shared_ptr<LiveBarrierState> barrier;
};

void GraphicsViewer::configureDefaultSurfaceFormat()
{
    QSurfaceFormat surfaceFormat = QVTKOpenGLNativeWidget::defaultFormat();
    surfaceFormat.setSamples(0);
    surfaceFormat.setSwapInterval(0);
    surfaceFormat.setAlphaBufferSize(8);
    // Explicit sRGB: without it, surfaces created from the default before and after a
    // monitor migration can carry different color-space metadata and present with
    // intermittent gamma-shifted flashes (#749).
    surfaceFormat.setColorSpace(QColorSpace::SRgb);
    QSurfaceFormat::setDefaultFormat(surfaceFormat);
}

void GraphicsViewer::installDefaultSurfaceFormat()
{
    static std::once_flag installOnce;
    std::call_once(installOnce, []()
    {
        // OpenGL context failures are reported while the first VTK view initializes.
        VtkOutputRouting::installQtLogging();
        configureDefaultSurfaceFormat();
    });
}

GraphicsViewer::GraphicsViewer(GraphicsFrameContext& frameContext, QWidget* parent)
    : QWidget(parent)
    , m_frameContext(frameContext)
    , m_chrome(new GraphicsEngineChrome(this))
    , m_imageBackend(new MultiSourceImageBackend(this))
    , m_vtkBackend(createVtkBackend(this))
    , m_analysisPanelManager(new AnalysisPanelManager(this, this))
    , m_statusRefreshTimer(new QTimer(this))
    , m_saveCoordinator(std::make_unique<GraphicsSaveCoordinator>(this))
    , m_paintCounters(std::make_shared<graphics::PresentationPaintCounters>())
    , m_presentationScheduler(std::make_unique<graphics::presentation::PresentationScheduler>(
          [this](const graphics::presentation::PresentationScheduler::WakeClass wake)
          {
              if (wake == graphics::presentation::PresentationScheduler::WakeClass::Latest)
              {
                  QCoreApplication::postEvent(
                      this, new LatestPresentationEvent(), Qt::LowEventPriority);
              }
              else
              {
                  QCoreApplication::postEvent(
                      this, new OrderedPresentationEvent(), Qt::LowEventPriority);
              }
          },
          m_paintCounters, frameContext.isManaged() ? frameContext.domainId() : 0U))
{
    {
        // Slot 0 is the implicit source and always exists.
        SourceSlot implicit;
        implicit.binding = m_presentationScheduler->bindingForSlot(0);
        m_sourceState.sourceSlots.push_back(std::move(implicit));
    }
    m_imageBackend->setPaintCounters(m_paintCounters);
    // #854 F2b: this host owns the attached-tab strip and Grid claims; the
    // backend renders only the tab list and cells this viewer supplies.
    m_imageBackend->setHostManaged(true);
    // A new viewer is hidden: 2D pages keep their payloads without converting until it is shown.
    m_imageBackend->setPresentationSuspended(true);
    m_vtkBackend->setPaintCounters(m_paintCounters);
    m_settingsPanel = new GraphicsSettingsPanel(m_displayOptions,
                                                 rangeDisplayOptions(),
                                                 surfaceRenderOptions(),
                                                 pointCloudRenderOptions(),
                                                 this);
    m_settingsPanel->setVisible(false);

    const GraphicsEngineFrame frame = composeGraphicsEngineFrame(
        this, m_chrome, m_analysisPanelManager->widget(), m_settingsPanel,
        m_imageBackend->sourceControlsWidget());
    m_stackedLayout = frame.backendStack;
    m_backendHost = frame.backendHost;
    m_viewSplitter = frame.viewSplitter;
    m_contentSplitter = frame.contentSplitter;
    m_stackedLayout->addWidget(m_imageBackend);
    m_stackedLayout->addWidget(m_vtkBackend);
    // One status bubble over every backend: pointer readout plus engine
    // messages (save progress, info, errors) share the viewport corner.
    m_viewportOverlay = new GraphicsViewportOverlay(m_backendHost);
    m_viewportOverlay->raise();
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

    m_imageBackend->setAnalysisAvailabilityCallback([this]()
    {
        return m_analysisPanelManager->hasAnalysis();
    });

    connect(m_chrome, &GraphicsEngineChrome::openFileRequested, this, &GraphicsViewer::openFileFromDialog);
    connect(m_chrome, &GraphicsEngineChrome::saveImageRequested, this, &GraphicsViewer::saveCurrentData);
    connect(m_saveCoordinator.get(), &GraphicsSaveCoordinator::finished,
            this, &GraphicsViewer::handleSaveFinished);
    connect(m_chrome, &GraphicsEngineChrome::displayModeRequested, this, &GraphicsViewer::setDisplayMode);
    connect(m_chrome, &GraphicsEngineChrome::colorViewRequested, this, &GraphicsViewer::setColorView);
    connect(m_chrome, &GraphicsEngineChrome::rangeChannelRequested, this, &GraphicsViewer::setActiveChannel);
    connect(m_chrome,
            &GraphicsEngineChrome::settingsPanelVisibilityRequested,
            this,
            &GraphicsViewer::setSettingsPanelVisible);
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
                if (applySettings(displayOptions, rangeOptions, surfaceOptions, pointCloudOptions))
                    emit displayOptionsApplied(appliedDisplayOptions);
                m_settingsPanel->setPresentationConfigState(presentationConfigState());
            });

    connect(m_settingsPanel, &GraphicsSettingsPanel::frameResourceRequestApplied,
        this, &GraphicsViewer::frameResourceRequestApplied);

    connect(m_settingsPanel, &GraphicsSettingsPanel::presentationStatsResetRequested, this, [this]()
    {
        resetPresentationStats();
        m_settingsPanel->setPresentationStats(presentationStats());
    });

    connect(m_imageBackend, &MultiSourceImageBackend::hoverInfoChanged, this, [this](const QString& text)
    {
        if (isTwoDimensionalMode())
        {
            setPointerStatusText(text);
        }
    });
    connect(m_imageBackend, &MultiSourceImageBackend::zoomChanged, this, [this](const qreal)
    {
        if (isTwoDimensionalMode())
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
    connect(m_imageBackend, &MultiSourceImageBackend::fitSamplingDisplayedChanged, this, [this]
    {
        if (m_displayMode == GraphicsDisplayMode::Image2D)
            refreshStatusBar();
    });
    connect(m_imageBackend, &MultiSourceImageBackend::analysisRequestCreated, this, &GraphicsViewer::showAnalysisFromRequest);
    connect(m_imageBackend,
            &MultiSourceImageBackend::analysisResultsClearRequested,
            this,
            &GraphicsViewer::clearAnalysisResults);
    connect(m_imageBackend, &MultiSourceImageBackend::attachedTabActivated, this,
            [this](const QString& tabId) { activateLogicalTab(tabId); });
    // #844 F5: Detach/Close transfer, placement and retirement run host callbacks that
    // may destroy this viewer. Queued delivery keeps that work out of the tab button's
    // own clicked() emission (the button must survive its click); eligibility is
    // rechecked at execution by detach/closeAttachedTabForUserAction.
    connect(m_imageBackend, &MultiSourceImageBackend::attachedTabDetachRequested, this,
            [this](const QString& tabId) { (void)detachDataTabForUserAction(tabId); }, Qt::QueuedConnection);
    connect(m_imageBackend, &MultiSourceImageBackend::attachedTabCloseRequested, this,
            [this](const QString& tabId) { (void)closeAttachedTabForUserAction(tabId); }, Qt::QueuedConnection);
    // #843 reorder: the backend already queues this emission until after
    // QTabBar::mouseReleaseEvent settles, so direct delivery never rebuilds
    // the strip inside the bar's drag handling and avoids a second queued
    // hop that let a stale back-and-forth drag overwrite the newer order.
    // applyAttachedTabReorder revalidates the reported order against the
    // attached set at execution.
    connect(m_imageBackend, &MultiSourceImageBackend::attachedTabStripReordered, this,
            &GraphicsViewer::applyAttachedTabReorder, Qt::DirectConnection);
    connect(m_imageBackend, &MultiSourceImageBackend::sourceLayoutPreferenceRequested, this,
            [this](const GraphicsSourceLayout layout) { applySourceLayoutPreference(layout); });
    connect(m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, this, [this](const QString& pageId)
    {
        // #844: the Selection emission and activation below run host callbacks that may
        // destroy this viewer or replace its topology; recheck liveness after each and
        // never keep a slot reference across them.
        const QPointer<GraphicsViewer> self(this);
        beginDisplayUpdate();
        const auto update = qScopeGuard([self] { if (self) self->endDisplayUpdate(); });
        if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
        {
            // A Grid cell click (or a 2D page command in Grid) retargets host
            // chrome to the cell's tab without leaving effective Grid and
            // without mutating any tab's saved Tabs presentation (#854 F2b).
            if (const auto claim = claimForTab(pageId))
            {
                const bool selectionChanged = !m_activeView.hasActiveSource
                    || m_activeView.activeTabId != claim->tabId
                    || m_activeView.activeFrameResourceId != QString::fromStdString(claim->target.resourceId);
                lightActivateGridClaim(*claim);
                if (!self) return;
                if (selectionChanged && m_activeView.activeSlot < m_sourceState.sourceSlots.size())
                {
                    const SourceSlot& activeSlot = m_sourceState.sourceSlots[m_activeView.activeSlot];
                    if (activeSlot.root != nullptr)
                    {
                        GraphicsPrimaryCommit commit;
                        commit.change = GraphicsPrimaryChange::Selection;
                        commit.snapshot = GraphicsSourceSnapshot{{activeSlot.binding, activeSlot.revision}, activeSlot.descriptor, activeSlot.root};
                        emit primaryFrameCommitted(std::move(commit));
                        if (!self) return;
                    }
                }
                updateModeActions();
                refreshStatusBar();
                refreshLiveAnalysisAvailability();
            }
            return;
        }
        const auto key = pageKey(pageId);
        // Image surfaces expose the same image tabs; other 3D modes keep their selection.
        const bool imageSurface = m_displayMode == GraphicsDisplayMode::Surface3D
            && resolveSurfaceDisplaySource() == SurfaceDisplaySource::ScalarImage;
        const bool namedPage = key.has_value() && key->first < m_sourceState.sourceSlots.size()
            && m_sourceState.sourceSlots[key->first].active
            && m_sourceState.sourceSlots[key->first].root != nullptr && isImageOnlyRoot(*m_sourceState.sourceSlots[key->first].root)
            && m_sourceState.sourceSlots[key->first].binding.slot != 0;
        if (m_displayMode != GraphicsDisplayMode::Image2D
            && m_displayMode != GraphicsDisplayMode::Range2D && !imageSurface && !namedPage) return;
        if (key.has_value() && key->first < m_sourceState.sourceSlots.size()
            && m_sourceState.sourceSlots[key->first].active
            && m_sourceState.sourceSlots[key->first].root != nullptr)
        {
            SourceSlot& slot = m_sourceState.sourceSlots[key->first];
            // A page of the other kind (an image page while Range2D filters, or the reverse) is not a
            // user selection: ignore the backend's transient fallback during a mode change.
            const std::string selectedId = key->second.toStdString();
            const auto page = std::find_if(slot.pages.begin(), slot.pages.end(),
                [&selectedId](const PageEntry& entry) { return entry.resourceId == selectedId; });
            if (page != slot.pages.end())
            {
                if (m_displayMode == GraphicsDisplayMode::Range2D && !page->range) return;
                if ((m_displayMode == GraphicsDisplayMode::Image2D || imageSurface) && page->range) return;
            }
            const bool sameSelection = m_activeView.hasActiveSource && m_activeView.activeSlot == key->first
                && m_activeView.activeFrameResourceId == key->second;
            if (!sameSelection)
            {
                const bool rootChanged = !m_activeView.hasActiveSource || m_activeView.activeSlot != key->first;
                const GraphicsSourceBinding binding = slot.binding;
                activateSlotResource(slot, key->second);
                if (!self) return;
                if (rootChanged || imageSurface || namedPage) reconcileDisplayState();
                if (!self) return;
                const SourceSlot* const current = slotFor(binding);
                if (current == nullptr) return;
                GraphicsPrimaryCommit commit;
                commit.change = GraphicsPrimaryChange::Selection;
                commit.snapshot = GraphicsSourceSnapshot{{current->binding, current->revision}, current->descriptor, current->root};
                emit primaryFrameCommitted(std::move(commit));
                if (!self) return;
            }
        }
        m_cachedFpsText.clear();
        m_lastFpsRefreshMs = -1;
        setPointerStatusText(QString());
        updateModeActions();
        refreshStatusBar();
        refreshLiveAnalysisAvailability();
    });
    connect(m_imageBackend,
            &MultiSourceImageBackend::analysisRegionChanged,
            this,
            &GraphicsViewer::handleLiveRegionChanged);
    connect(m_imageBackend,
            &MultiSourceImageBackend::analysisRegionRemoved,
            this,
            &GraphicsViewer::handleLiveRegionRemoved);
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
                // #854 F2b: Grid availability is mode-independent (the layout
                // action stays reachable from 3D Tabs too), so chrome follows
                // availability in every display mode.
                QMetaObject::invokeMethod(this, [this]()
                {
                    rebuildToolBar();
                }, Qt::QueuedConnection);
            });
    // Measure rows name the page's source, never its opaque page ID.
    m_analysisPanelManager->setSourceLabelResolver([this](const QString& pageId) -> QString
    {
        const auto key = pageKey(pageId);
        if (!key.has_value() || key->first == 0U || key->first >= m_sourceState.sourceSlots.size()) return {};
        for (const PageEntry& page : m_sourceState.sourceSlots[key->first].pages)
            if (page.pageId == pageId) return page.title;
        return {};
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
            &GraphicsViewer::handleHistogramBinSettingsRequested);
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::plotLiveModeRequested,
            this,
            &GraphicsViewer::handleLivePlotModeRequested);
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::statisticsLiveModeRequested,
            this,
            &GraphicsViewer::handleLiveStatisticsModeRequested);
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::statisticsResultAppended,
            this,
            [this](const int firstRow, const AnalysisResultPtr& result)
            {
                if (result == nullptr || !result->isReady() || result->dataset == nullptr)
                {
                    return;
                }
                const AnalysisDataset& data = *result->dataset;
                const QString sourceId = AnalysisSourceResolver::canonicalSourceId(result->source.sourceId);
                const auto epochIt = m_sourceState.queuedResultEpochs.find(result->resultId);
                const LiveBindingEpochs epochs = epochIt == m_sourceState.queuedResultEpochs.end()
                    ? LiveBindingEpochs{sourceId,
                                        m_sourceState.liveSourceEpochs.value(sourceId, 0),
                                        m_sourceState.liveRegionEpochs.value(result->region.key(), 0),
                                        m_sourceState.liveSourceRegistryEpoch}
                    : epochIt.value();
                if (epochIt != m_sourceState.queuedResultEpochs.end()) m_sourceState.queuedResultEpochs.erase(epochIt);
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
                    binding.statisticsEntryId = m_analysisPanelManager->statisticsEntryIdAt(binding.statisticsRow);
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
            &AnalysisPanelManager::statisticsRowsReindexed,
            this,
            [this](const QHash<QUuid, int>& rows)
            {
                for (auto it = m_liveAnalysisBindings.begin(); it != m_liveAnalysisBindings.end();)
                {
                    if (it->statisticsRow < 0) { ++it; continue; }
                    const auto row = rows.constFind(it->statisticsEntryId);
                    if (row == rows.cend()) it = m_liveAnalysisBindings.erase(it);
                    else { it->statisticsRow = row.value(); ++it; }
                }
                refreshLiveAnalysisAvailability();
            });
    connect(m_analysisPanelManager,
            &AnalysisPanelManager::resultPresented,
            this,
            &GraphicsViewer::handleAnalysisPresented);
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
        if (isThreeDimensionalMode())
        {
            setPointerStatusText(text);
        }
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
    // One worker keeps at most one derived build running (D4); the builder
    // itself opens an OpenMP team from that worker.
    m_derivedBuildPool.setMaxThreadCount(1);
    connect(&m_derivedBuildWatcher,
            &QFutureWatcher<DerivedGeometryResult>::finished,
            this,
            [this]() { handleDerivedBuildFinished(); });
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
            // 2 Hz, only while the panel is visible; both reads are short locked copies.
            m_settingsPanel->setPresentationStats(presentationStats());
            m_settingsPanel->setPresentationConfigState(presentationConfigState());
        }
    });
    m_statusRefreshTimer->start();

    setMinimumSize(300, 200);
    applyLightSurfacePolicy();
    setDisplayOptions(m_displayOptions);
    setRangeDisplayOptions(rangeDisplayOptions());
    setSurfaceRenderOptions(surfaceRenderOptions());
    setPointCloudRenderOptions(pointCloudRenderOptions());
    refreshVisibleBackend();
}

GraphicsViewer::~GraphicsViewer()
{
    // #890: a dying detached view must not leave its ghost on the owner.
    if (m_attachDragActive)
    {
        cancelAttachDrag();
    }
    // #854 F3: detach multi-host tracking first so neither a dying Detached GV nor a
    // dying Authoritative Source Owner can leave a dangling host/tab registration.
    if (isDetachedHost())
    {
        if (GraphicsViewer* const owner = m_authoritativeOwner.data())
        {
            // #844 F3: barrier settlement may run callbacks that destroy the owner;
            // never touch the raw owner pointer afterwards.
            const QPointer<GraphicsViewer> ownerGuard(owner);
            ownerGuard->settleLiveBarrierTargetsForHost(this, true);
            if (ownerGuard != nullptr)
            {
                ownerGuard->unregisterDetachedHost(this);
            }
        }
        m_authoritativeOwner = nullptr;
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        m_detachedHostRole.store(false, std::memory_order_release);
    }
    else if (!m_detachedHosts.isEmpty() || !m_detachedTabHosts.isEmpty() || !m_detachedTabBindings.isEmpty())
    {
        const QVector<QPointer<GraphicsViewer>> hosts = m_detachedHosts;
        m_detachedHosts.clear();
        m_detachedTabHosts.clear();
        m_detachedTabBindings.clear();
        for (const QPointer<GraphicsViewer>& host : hosts)
        {
            if (host != nullptr)
            {
                host->handleAuthoritativeTeardown();
            }
        }
    }
    m_vtkBackend->cancelTargetObservations();
    m_imageBackend->cancelTargetObservations();
    {
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        m_presentationDestroying = true;
    }
    // Releases blocked Ordered producers. After this point
    // no worker call depends on the GUI event loop, so the drain below is
    // bounded by the time each call needs to observe shutdown and return.
    beginPresentationShutdown();
    cancelDerivedBuild();
    cancelRangeProjection();

    // An accepted save always completes: reject new submissions and wait for
    // the worker before the rest of the teardown, so the published file is
    // whole and no completion reaches a partly destroyed engine.
    m_saveCoordinator->shutdown();

    // The ingress mutex and condition variable are members; they must outlive
    // every worker call that entered before destruction began.
    std::unique_lock<std::mutex> lock(m_ingressMutex);
    m_ingressCallsChanged.wait(lock, [this]()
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
    if (m_livePresentationWork)
    {
        // The finished callback is disconnected, so no paired commit will run.
        // Release the Live retention explicitly before the scheduler and its
        // byte ledger are destroyed. The normal GUI shutdown path already
        // cleared it through releaseAll(); this also covers teardown that
        // skipped that path.
        if (m_livePresentationWork->root)
        {
            m_presentationScheduler->releaseAnalysis(*m_livePresentationWork->root);
        }
        // Shutdown cancels claimed work too: its ticket still gets exactly one terminal event.
        SchedulerItem claimed = std::move(m_livePresentationWork->item);
        m_livePresentationWork.reset();
        deliverOutcome(claimed, GraphicsFrameOutcome::Cancelled);
    }
    m_liveAnalysisBindings.clear();
}

bool GraphicsViewer::enterIngressCall(const bool workerCall) const
{
    if (!workerCall)
    {
        return true;
    }
    std::lock_guard<std::mutex> lock(m_ingressMutex);
    if (m_presentationDestroying)
    {
        return false;
    }
    ++m_activeIngressCalls;
    return true;
}

void GraphicsViewer::exitIngressCall(const bool workerCall) const
{
    if (!workerCall)
    {
        return;
    }
    // Notify while holding the mutex. Once the count reaches zero, the
    // destructor may destroy the mutex and condition variable as soon as this
    // thread releases the lock, so nothing may touch them afterwards.
    std::lock_guard<std::mutex> lock(m_ingressMutex);
    if (m_activeIngressCalls > 0U)
    {
        --m_activeIngressCalls;
    }
    m_ingressCallsChanged.notify_all();
}

void GraphicsViewer::setFrameResourceBinding(const bool applicable, const std::uint64_t bindingGeneration,
    const std::optional<std::uint64_t> peerEpoch, const std::uint32_t initialCapacity)
{
    m_settingsPanel->setFrameResourceBinding(applicable, bindingGeneration, peerEpoch, initialCapacity);
}

bool GraphicsViewer::setFrameResourceSnapshot(const GraphicsFrameResourceSnapshot& snapshot)
{
    return m_settingsPanel->setFrameResourceSnapshot(snapshot);
}

void GraphicsViewer::setSettingsPanelVisible(const bool visible)
{
    m_settingsPanelRequested = visible;
    if (visible)
    {
        // Every open starts on General; display mode never selects a tab.
        m_settingsPanel->showGeneralPage();
        m_settingsPanel->setPresentationStats(presentationStats());
        m_settingsPanel->setPresentationConfigState(presentationConfigState());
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

void GraphicsViewer::applySettingsPanelVisibility()
{
    const bool visible = m_settingsPanelRequested && !m_viewportOnly;
    m_settingsPanel->setVisible(visible);
    m_chrome->setSettingsPanelVisible(visible);
}

void GraphicsViewer::setViewportOnly(const bool enabled)
{
    if (m_viewportOnly == enabled)
    {
        return;
    }

    m_viewportOnly = enabled;
    if (m_viewportOnly)
    {
        applyViewportOnlyVisibility();
        syncAttachedTabStrip();
        return;
    }

    // Rebuild the normal backend layout so source-control visibility follows
    // the current display mode instead of a stale HMI-era widget state.
    refreshVisibleBackend();
    syncAttachedTabStrip();
}

bool GraphicsViewer::isViewportOnly() const noexcept
{
    return m_viewportOnly;
}

void GraphicsViewer::loadFile(const QString& filePath)
{
    loadFileInternal(filePath, false);
}

void GraphicsViewer::loadFileInternal(const QString& filePath, const bool offerRangeProjection)
{
    const auto route = GraphicsLoadFormatPlan::routeForPath(filePath, GraphicsLoadFormatPlan::Context::File);
    if (route == GraphicsLoadFormatPlan::Route::Unsupported)
    {
        // The scene is untouched: an unsupported selection never clears anything.
        qWarning() << "GraphicsEngine cannot load the selected file format." << filePath;
        return;
    }
    // A newer Open obsoletes every older decode. At most one decode runs and at
    // most one replaceable request waits; the committed scene stays visible meanwhile.
    ++m_sourceState.fileLoadSerial;
    if (m_openDecoding)
    {
        m_pendingOpen = PendingOpen{filePath, offerRangeProjection};
        return;
    }
    beginFileOpen(filePath, offerRangeProjection);
}

void GraphicsViewer::beginFileOpen(const QString& filePath, const bool offerRangeProjection)
{
    const auto route = GraphicsLoadFormatPlan::routeForPath(filePath, GraphicsLoadFormatPlan::Context::File);
    m_openDecoding = true;
    const std::uint64_t loadSerial = m_sourceState.fileLoadSerial;

    beginLongTask(tr("Loading data..."));
    auto* watcher = new QFutureWatcher<FileLoadResult>(this);
    connect(watcher, &QFutureWatcher<FileLoadResult>::finished, this,
            [this, watcher, loadSerial, offerRangeProjection]()
    {
        FileLoadResult result = watcher->result();
        watcher->deleteLater();
        m_openDecoding = false;
        const QPointer<GraphicsViewer> self(this);
        // True while this Open's loading indicator has not been handed to its terminal event.
        bool indicatorOpen = true;
        if (loadSerial != m_sourceState.fileLoadSerial)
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
            indicatorOpen = !submitFileScene(std::move(result.scene), offerRangeProjection);
        }
        if (!self) return;
        if (indicatorOpen) endLongTask();
        if (m_pendingOpen)
        {
            const PendingOpen next = std::move(*m_pendingOpen);
            m_pendingOpen.reset();
            beginFileOpen(next.path, next.offerRangeProjection);
        }
    });
    const bool imageFile = GraphicsLoadFormatPlan::isImageRoute(route);
    watcher->setFuture(QtConcurrent::run([filePath, imageFile, context = m_frameContext]() mutable
    {
        FileLoadResult result;
        result.scene = imageFile
            ? wrapSingleSource(GraphicsInputFileLoader::loadFrame(filePath, context))
            : GraphicsSceneFileLoader::loadScene(filePath, context);
        return result;
    }));
}

bool GraphicsViewer::submitFileScene(GraphicsSceneFileLoadResult&& scene, const bool offerRangeProjection)
{
    if (scene.sources.empty()) return false;
    // Nothing below changes the scene, the topology or the selection: the stored topology of a
    // standalone viewer is adopted only by the document commit, after admission succeeded.
    std::vector<graphics::presentation::PresentationDocumentRoot> roots;
    roots.reserve(scene.sources.size());
    std::vector<std::string> adoptIds;
    std::shared_ptr<std::vector<GraphicsSourceDescriptor>> adoptDescriptors;
    const bool singleImplicit = scene.sources.size() == 1U && scene.sources.front().descriptor.id.empty();
    const bool hasStaticRegistered = std::any_of(
        m_sourceState.sourceSlots.begin() + 1, m_sourceState.sourceSlots.end(),
        [](const SourceSlot& slot) { return slot.active && !slot.dynamic; });
    const bool adopt = !singleImplicit && !hasStaticRegistered;
    if (adopt)
    {
        adoptDescriptors = std::make_shared<std::vector<GraphicsSourceDescriptor>>();
        for (const GraphicsSceneFileSource& source : scene.sources) adoptDescriptors->push_back(source.descriptor);
        std::vector<QString> ids;
        QHash<QString, QString> titles;
        if (!validateSources(*adoptDescriptors, ids, titles))
        {
            qWarning() << "GraphicsEngine cannot register the sources stored in the file; the current scene is kept.";
            return false;
        }
        for (const QString& id : ids) adoptIds.push_back(id.toStdString());
    }
    for (std::size_t index = 0; index < scene.sources.size(); ++index)
    {
        GraphicsSceneFileSource& source = scene.sources[index];
        if (source.root == nullptr) return false;
        std::optional<GraphicsSourceBinding> binding;
        if (adopt) binding = GraphicsSourceBinding{static_cast<std::uint32_t>(index + 1U), 0U};
        else if (singleImplicit) binding = m_sourceState.sourceSlots.front().binding;
        else binding = sourceBinding(source.descriptor.id);
        if (!binding.has_value())
        {
            qWarning() << "GraphicsEngine refused an Open whose source is not registered:"
                       << QString::fromStdString(source.descriptor.id) << "; the current scene is kept.";
            return false;
        }
        roots.push_back({*binding, GraphicsFrame(*source.root)});
    }
    // A commit cannot fail once the topology has been swapped: refuse a scene with nothing to show now.
    const bool displayable = std::any_of(roots.begin(), roots.end(), [](const auto& root)
        { return !firstResourceId(root.frame).isEmpty(); });
    if (!displayable)
    {
        qWarning() << "GraphicsEngine refused an Open without a displayable resource; the current scene is kept.";
        return false;
    }

    graphics::presentation::PresentationRequest request;
    request.source = adopt ? m_sourceState.sourceSlots.front().binding : roots.front().source;
    request.document = std::move(roots);
    request.adoptTopology = std::move(adoptIds);
    request.documentContext = adoptDescriptors;
    const QPointer<GraphicsViewer> guard(this);
    request.onOutcome = [guard, offerRangeProjection](const GraphicsFrameEvent& event)
    {
        if (!guard) return;
        GraphicsViewer* const viewer = guard.data();
        if (event.outcome == GraphicsFrameOutcome::Applied && event.committed.has_value())
        {
            emit viewer->fileFrameDisplayed(viewer->sceneSnapshot());
            if (!guard) return;
            std::optional<GraphicsSourceRevision> projection;
            if (offerRangeProjection && viewer->m_activeView.hasActiveSource
                && viewer->m_activeView.activeSlot < viewer->m_sourceState.sourceSlots.size()
                && viewer->m_sourceState.sourceSlots[viewer->m_activeView.activeSlot].active)
            {
                const SourceSlot& active = viewer->m_sourceState.sourceSlots[viewer->m_activeView.activeSlot];
                if (active.root != nullptr && !active.root->hasRangeFrame() && viewer->canProjectRange())
                    projection = GraphicsSourceRevision{active.binding, active.revision};
            }
            viewer->endLongTask();
            if (guard && projection.has_value() && viewer->m_sourceState.fileOrigin.has_value()
                && *viewer->m_sourceState.fileOrigin == *projection)
                emit viewer->rangeProjectionRequested(*projection);
            return;
        }
        qWarning() << "GraphicsEngine did not display the opened file; the current scene is kept. outcome="
                   << static_cast<int>(event.outcome);
        viewer->endLongTask();
    };
    const GraphicsSubmitResult admitted = submitRequest(std::move(request));
    if (!admitted.admitted())
    {
        qWarning() << "GraphicsEngine refused the opened file; the current scene is kept. status="
                   << static_cast<int>(admitted.status);
        return false;
    }
    return true;
}

bool GraphicsViewer::projectionUsesSurface() const noexcept
{
    return !m_activeView.activeSurfaceResourceId.isEmpty()
        && (m_displayMode != GraphicsDisplayMode::PointCloud3D || m_activeView.activePointCloudResourceId.isEmpty());
}

QString GraphicsViewer::projectionResourceId() const
{
    if (!canProjectRange()) return {};
    return projectionUsesSurface() ? m_activeView.activeSurfaceResourceId : m_activeView.activePointCloudResourceId;
}

bool GraphicsViewer::canProjectRange() const noexcept
{
    return !m_viewportOnly
        && (!m_activeView.activeSurfaceResourceId.isEmpty() || !m_activeView.activePointCloudResourceId.isEmpty());
}

std::optional<GraphicsRangeProjectionSource> GraphicsViewer::rangeProjectionSource() const
{
    const auto resourceId = projectionResourceId();
    if (resourceId.isEmpty()) return std::nullopt;
    const bool surface = projectionUsesSurface();
    const auto from = [&](const auto& resources) -> std::optional<GraphicsRangeProjectionSource> {
        const auto id = resourceId.toStdString();
        const auto entry = std::find_if(resources.begin(), resources.end(), [&](const auto& resource) {
            return resource.descriptor.id == id;
        });
        if (entry == resources.end()) return std::nullopt;
        const auto bounds = GeometryRangeBuilder::projectionBounds(entry->payload.xyz);
        if (!bounds) return std::nullopt;
        const auto label = QFileInfo(QString::fromStdString(m_activeView.root->metadata().sourceName)).fileName();
        return GraphicsRangeProjectionSource{resourceId,
            label.isEmpty() ? QString::fromStdString(entry->descriptor.displayName) : label,
            surface, entry->payload.coordinateUnit, *bounds};
    };
    return surface ? from(m_activeView.root->surfaces()) : from(m_activeView.root->pointClouds());
}

void GraphicsViewer::cancelRangeProjection()
{
    if (m_rangeProjectionCancellation)
        m_rangeProjectionCancellation->store(true, std::memory_order_relaxed);
}

QFuture<GraphicsRangeProjectionResult> GraphicsViewer::projectRange(
    const GeometryRangeBuilder::ProjectionOptions& options)
{
    using Error = GraphicsRangeProjectionError;
    using Result = GraphicsRangeProjectionResult;
    const auto fail = [](const Error error) { return QtFuture::makeReadyValueFuture(Result{error}); };
    Q_ASSERT(QThread::currentThread() == thread());
    if (m_rangeProjectionCancellation) return fail(Error::Busy);
    const auto resourceId = projectionResourceId();
    if (resourceId.isEmpty()) return fail(Error::NoGeometry);

    struct Work
    {
        Result result;
        std::shared_ptr<GraphicsFrame> frame;
    };
    if (!m_activeView.hasActiveSource || m_activeView.activeSlot >= m_sourceState.sourceSlots.size()
        || !m_sourceState.sourceSlots[m_activeView.activeSlot].active) return fail(Error::NoGeometry);
    const auto current = m_activeView.root;
    const GraphicsSourceBinding projectionSource = m_sourceState.sourceSlots[m_activeView.activeSlot].binding;
    const GraphicsSourceRevision sourceRevision{projectionSource, m_sourceState.sourceSlots[m_activeView.activeSlot].revision};
    const bool fileOrigin = m_sourceState.fileOrigin.has_value() && *m_sourceState.fileOrigin == sourceRevision;
    const auto mesh = projectionUsesSurface() ? m_activeView.surfaceMeshData : nullptr;
    const auto cloud = !mesh ? m_activeView.pointCloudData : nullptr;
    if (!mesh && !cloud) return fail(Error::NoGeometry);
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    m_rangeProjectionCancellation = cancelled;
    auto promise = std::make_shared<QPromise<Result>>();
    auto completed = std::make_shared<bool>(false);
    // Complete the returned future exactly once, also when the viewer is
    // destroyed while the worker is still running.
    const auto complete = [promise, completed](const bool canceled) {
        if (*completed) return;
        *completed = true;
        if (canceled) promise->future().cancel();
        promise->finish();
    };
    bool taskStarted = false;

    try
    {
        auto future = QtConcurrent::run([current, resourceId, options, mesh, cloud, cancelled
#ifdef GRAPHICSENGINE_TESTING
            , hook = m_projectionWorkerHookForTest
#endif
            , context = m_frameContext]() mutable -> Work {
#ifdef GRAPHICSENGINE_TESTING
            if (hook) hook();
#endif
            try
            {
                const auto& xyz = mesh ? mesh->xyz : cloud->xyz;
                if (cancelled->load(std::memory_order_relaxed)) return {{Error::SourceChanged}, {}};
                const auto grid = GeometryRangeBuilder::projectionGrid(xyz, options);
                if (!grid) return {{Error::InvalidGrid}, {}};
                auto frame = std::make_shared<GraphicsFrame>(*current);
                const auto output = GeometryRangeBuilder::projectIntoFrame(
                    context, *frame, resourceId.toStdString(), options, cancelled.get());
                if (!output)
                {
                    const Error error = output.error() == GraphicsFrameError::InvalidInput
                        ? Error::Empty : Error::Failed;
                    return {{error}, {}};
                }
                return {{Error::None, QString::fromStdString(output.value()), grid->width, grid->height}, std::move(frame)};
            }
            catch (...)
            {
                return {{Error::Failed}, {}};
            }
        });
        promise->start();
        auto completion = promise->future();
        auto* watcher = new QFutureWatcher<Work>(this);
        connect(this, &QObject::destroyed, watcher, [complete] { complete(true); });
        connect(watcher, &QFutureWatcher<Work>::finished, this,
                [this, watcher, promise, completed, complete, resourceId, cancelled, fileOrigin,
                 projectionSource, sourceRevision] {
            const QPointer<GraphicsViewer> self(this);
            Result result{Error::Failed};
            try {
                const auto apply = [&]() -> Result {
                    Work work = watcher->result();
                    if (cancelled->load(std::memory_order_relaxed) || !self
                        || !m_activeView.hasActiveSource
                        || m_activeView.activeSlot >= m_sourceState.sourceSlots.size()
                        || !m_sourceState.sourceSlots[m_activeView.activeSlot].active
                        || m_sourceState.sourceSlots[m_activeView.activeSlot].binding != projectionSource
                        || projectionResourceId() != resourceId) return Result{Error::SourceChanged};
                    if (work.result.error != Error::None) return work.result;
                    const auto accounting = GraphicsFrameAccounting::measure(*work.frame);
                    if (!accounting.valid)
                        return Result{Error::InvalidGrid};
                    // The projected frame replaces its source through the single ingress with a
                    // conditional request: only the revision this projection was built from may be replaced.
                    GraphicsSubmitOptions submit;
                    submit.source = projectionSource;
                    submit.expectedRevision = sourceRevision;
                    const std::string rangeId = work.result.rangeResourceId.toStdString();
                    submit.onOutcome = [self, rangeId, fileOrigin](const GraphicsFrameEvent& event)
                    {
                        if (!self || event.outcome != GraphicsFrameOutcome::Applied
                            || !event.committed.has_value()) return;
                        // The post-projection selection, Reset and file origin are fenced by this ticket.
                        (void)self->setActiveFrameResource(GraphicsResourceKey{event.committed->source, rangeId});
                        if (!self) return;
                        self->requestViewReset();
                        if (fileOrigin)
                        {
                            self->m_sourceState.fileOrigin = event.committed;
                            emit self->fileFrameDisplayed(self->sceneSnapshot());
                        }
                    };
                    const GraphicsSubmitResult admitted = setFrame(std::move(*work.frame), std::move(submit));
                    switch (admitted.status)
                    {
                    case GraphicsSubmitStatus::Accepted:
                    case GraphicsSubmitStatus::ReplacedPending:
                        return work.result;
                    case GraphicsSubmitStatus::RejectedCapacity:
                    case GraphicsSubmitStatus::Oversize:
                        return Result{Error::Capacity};
                    case GraphicsSubmitStatus::InvalidPayload:
                    case GraphicsSubmitStatus::WrongStorageDomain:
                        return Result{Error::InvalidGrid};
                    case GraphicsSubmitStatus::UnregisteredSource:
                    case GraphicsSubmitStatus::StaleBinding:
                    case GraphicsSubmitStatus::StaleRoute:
                    case GraphicsSubmitStatus::RevisionConflict:
                        return Result{Error::SourceChanged};
                    case GraphicsSubmitStatus::ShuttingDown:
                        break;
                    }
                    return Result{Error::Failed};
                };
                result = apply();
            } catch (...) {
                result = Result{Error::Failed};
            }
            // Drop the busy admission before publishing completion: signals
            // raised by apply() still observe a busy viewer, while a
            // continuation on the returned future can start a new projection.
            if (self) {
                self->m_rangeProjectionCancellation.reset();
                self->endLongTask();
            }
            if (!self || *completed) {
                complete(true);
            } else {
                promise->addResult(result);
                complete(false);
            }
            if (self) watcher->deleteLater();
        }, Qt::QueuedConnection);
        taskStarted = true;
        beginLongTask(tr("Creating 2D Range..."));
#ifdef GRAPHICSENGINE_TESTING
        if (m_waitForProjectionWorkerForTest) future.waitForFinished();
#endif
        watcher->setFuture(future);
        return completion;
    }
    catch (...)
    {
        if (taskStarted) endLongTask();
        complete(true);
        m_rangeProjectionCancellation.reset();
        return fail(Error::Failed);
    }
}

void GraphicsViewer::observeCommitted(GraphicsSourceRevision revision, GraphicsResourceKey key,
                                      std::function<void()> done)
{
    if (!done) return;
    if (!isVisible())
    {
        done();
        return;
    }
    // Derived geometry still being built has not been rendered yet: park the observation so it
    // captures the exact target of the derived render, never the previous content (D4).
    if (isThreeDimensionalMode() && derivedBuildInFlight())
    {
        m_derivedBuildCompletions.push_back(
            [this, revision, key = std::move(key), done = std::move(done)]() mutable
            {
                observeCommitted(revision, std::move(key), std::move(done));
            });
        return;
    }
    const auto target = presentationTarget(revision, key);
    if (!target)
    {
        done();
        return;
    }
    // Cancelled receipts of a destroyed viewer are delivered later; the pacing callback must not outlive it.
    (void)observePresentation(revision, *target,
        [guard = QPointer<GraphicsViewer>(this), done = std::move(done)](GraphicsRenderResult)
        {
            if (guard) done();
        });
}

bool GraphicsViewer::applyPointCloudFromRangeFrame()
{
    return applyDerivedRange(DerivedGeometryKind::PointCloud);
}

bool GraphicsViewer::applyDerivedRange(const DerivedGeometryKind kind)
{
    const bool surface = kind == DerivedGeometryKind::Surface;
    if (surface ? !currentFrameView().canDeriveSurface() : !currentFrameView().canDerivePointCloud())
    {
        cancelDerivedBuild();
        m_activeView.pointCloudPointCount = 0;
        return false;
    }

    const std::uint64_t conversionRevision = submitVtkConversionForResource();
    DerivedGeometryRequest request{currentFrameView().rangeFrame, ++m_derivedBuildGeneration,
                                   kind, m_cachedSurfaceTopology, conversionRevision};
    if (const PageEntry* entry = activeTabEntry())
    {
        request.tabId = entry->pageId;
        request.tabGeneration = entry->tabGeneration;
        request.hostBindingGeneration = entry->hostBindingGeneration;
    }
    if (m_activeView.activeSlot < m_sourceState.sourceSlots.size())
    {
        const SourceSlot& slot = m_sourceState.sourceSlots[m_activeView.activeSlot];
        request.sourceBinding = slot.binding;
        request.sourceRevision = slot.revision;
    }
    // Show progress only while nothing derived is visible (first build or a
    // mode switch); a live stream keeps the previous geometry on screen instead.
    if (!m_derivedBuildTaskActive && m_displayedDerivedSource == nullptr)
    {
        m_derivedBuildTaskActive = true;
        beginLongTask(surface ? tr("Building surface...") : tr("Building point cloud..."));
    }
    if (m_derivedBuildRunning)
    {
        // Latest wins: a newer frame replaces the pending one, so the backlog
        // stays at one running and one pending build.
        if (m_pendingDerivedBuild.has_value())
        {
            m_vtkBackend->discardConversion(m_pendingDerivedBuild->conversionRevision);
        }
        m_pendingDerivedBuild = std::move(request);
        return true;
    }

    startDerivedBuild(std::move(request));
    return true;
}

void GraphicsViewer::startDerivedBuild(DerivedGeometryRequest request)
{
    // Cleared only by handleDerivedBuildFinished(): QFuture reports
    // "finished" before the queued signal reaches the GUI thread.
    m_derivedBuildRunning = true;
    m_derivedBuildCancelled = false;
    m_runningDerivedKind = request.kind;
    m_derivedBuildCancellation = std::make_shared<std::atomic<bool>>(false);
    auto cancellation = m_derivedBuildCancellation;
    // The worker captures shared source/topology data and its stop flag, never the engine.
    m_derivedBuildWatcher.setFuture(QtConcurrent::run(
        &m_derivedBuildPool,
        [request = std::move(request), cancellation, context = m_frameContext]() mutable
        {
            DerivedGeometryResult result;
            result.kind = request.kind;
            if (request.kind == DerivedGeometryKind::Surface) {
                auto surface = RangeSurfaceGeometry::build(*request.source, request.topology, cancellation.get());
                if (surface) result.surface = std::make_shared<RangeSurfaceGeometry>(std::move(*surface));
            } else {
                GraphicsFrameBuilder builder(context);
                auto cloud = RangeFrameGeometryBuilder::buildPointCloud(
                    builder, *request.source, true, &result.rowPointStarts, cancellation.get());
                if (cloud)
                {
                    builder.addPointCloud("derived", std::move(cloud).value(), "Derived Point Cloud");
                    auto published = std::move(builder).publish();
                    if (published)
                    {
                        result.cloud = published.value().pointClouds().front().payload;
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
            result.generation = request.generation;
            result.conversionRevision = request.conversionRevision;
            result.tabId = request.tabId;
            result.tabGeneration = request.tabGeneration;
            result.hostBindingGeneration = request.hostBindingGeneration;
            result.sourceBinding = request.sourceBinding;
            result.sourceRevision = request.sourceRevision;
            return result;
        }));
}

void GraphicsViewer::handleDerivedBuildFinished()
{
    const bool cancelledRunning = m_derivedBuildCancelled;
    m_derivedBuildCancelled = false;
    m_derivedBuildRunning = false;
    m_derivedBuildCancellation.reset();
    // Move the result out: result() would copy cloud arrays on the GUI thread.
    QFuture<DerivedGeometryResult> future = m_derivedBuildWatcher.future();
    DerivedGeometryResult result = future.isValid() && future.resultCount() > 0
        ? future.takeResult()
        : DerivedGeometryResult{};
    // The build applies only to the exact tab that requested it: a mode switch or
    // tab switch away fences it, and the outgoing result never mutates the new tab.
    const bool tabCurrent = [&]() {
        if (result.tabId.isEmpty())
        {
            return true;
        }
        if (result.tabId != m_activeView.activeTabId)
        {
            return false;
        }
        const PageEntry* entry = activeTabEntry();
        if (entry == nullptr || entry->tabGeneration != result.tabGeneration
            || entry->hostBindingGeneration != result.hostBindingGeneration)
        {
            return false;
        }
        if (m_activeView.activeSlot >= m_sourceState.sourceSlots.size())
        {
            return false;
        }
        const SourceSlot& slot = m_sourceState.sourceSlots[m_activeView.activeSlot];
        return slot.binding == result.sourceBinding && slot.revision == result.sourceRevision;
    }();
    const bool current = tabCurrent && result.generation == m_derivedBuildGeneration
        && result.source == currentFrameView().rangeFrame
        && (result.kind == DerivedGeometryKind::Surface
            ? m_displayMode == GraphicsDisplayMode::Surface3D
                && resolveSurfaceDisplaySource() == SurfaceDisplaySource::RangeFrame
            : m_displayMode == GraphicsDisplayMode::PointCloud3D && m_activeView.pointCloudData == nullptr);
    if (result.surface && m_displayMode == GraphicsDisplayMode::Surface3D)
        m_cachedSurfaceTopology = result.surface->topology;
    if (current)
    {
        if (result.kind == DerivedGeometryKind::Surface && result.surface)
        {
            m_displayedDerivedSource = result.source;
            m_vtkBackend->setInitialViewHint(m_activeView.surfaceInitialView);
            beginVtkRenderTask(tr("Displaying surface..."));
            m_vtkBackend->setPreparedRange(std::move(*result.surface), result.conversionRevision);
        }
        else if (result.cloud.isValid())
        {
            m_activeView.pointCloudPointCount = result.cloud.xyz.size() / 3U;
            m_displayedDerivedSource = result.source;
            m_vtkBackend->setInitialViewHint(m_activeView.pointCloudInitialView);
            beginVtkRenderTask(tr("Displaying point cloud..."));
            // The source grid lets a 3D pick follow its row/column across frames.
            m_vtkBackend->setPointCloud(
                std::move(result.cloud),
                std::move(result.source),
                std::move(result.rowPointStarts),
                result.conversionRevision);
        }
        else
        {
            m_vtkBackend->discardConversion(
                result.conversionRevision,
                graphics::PresentationPaintCounters::ContributionOutcome::StaleDiscarded);
            // A failed newest build must not leave older geometry presented as current.
            qWarning() << "[GraphicsEngine] outcome=not-rendered stage=derived-geometry reason=no-derived-geometry generation="
                << result.generation << "frameError=" << static_cast<int>(result.cloudError);
            m_activeView.pointCloudPointCount = 0;
            m_displayedDerivedSource.reset();
            m_vtkBackend->clearData();
        }
    }

    if (!current)
    {
        m_vtkBackend->discardConversion(
            result.conversionRevision,
            cancelledRunning
                ? graphics::PresentationPaintCounters::ContributionOutcome::Cancelled
                : graphics::PresentationPaintCounters::ContributionOutcome::StaleDiscarded);
        qInfo() << "[GraphicsEngine] outcome=stale-discarded stage=derived-geometry reason=generation-mode-or-source-changed generation="
            << result.generation << "currentGeneration=" << m_derivedBuildGeneration;
    }

    if (m_pendingDerivedBuild.has_value())
    {
        DerivedGeometryRequest next = std::move(*m_pendingDerivedBuild);
        m_pendingDerivedBuild.reset();
        const bool pendingForActiveTab = next.tabId.isEmpty() || next.tabId == m_activeView.activeTabId;
        if (!pendingForActiveTab)
        {
            m_vtkBackend->discardConversion(
                next.conversionRevision,
                graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
            if (m_derivedBuildTaskActive)
            {
                m_derivedBuildTaskActive = false;
                endLongTask();
            }
            releaseDerivedBuildCompletions();
            return;
        }
        if (next.kind == DerivedGeometryKind::Surface) next.topology = m_cachedSurfaceTopology;
        startDerivedBuild(std::move(next));
        return;
    }

    if (m_derivedBuildTaskActive)
    {
        m_derivedBuildTaskActive = false;
        endLongTask();
    }
    releaseDerivedBuildCompletions();
    if (current)
    {
        refreshStatusBar();
    }
}

void GraphicsViewer::cancelDerivedBuild()
{
    // Cancel only existing invalidation paths, preserving normal latest-pending
    // behavior. The worker observes this without accessing the engine or VTK.
    if (m_derivedBuildRunning)
    {
        m_derivedBuildCancelled = true;
    }
    if (m_derivedBuildCancellation)
        m_derivedBuildCancellation->store(true, std::memory_order_relaxed);
    ++m_derivedBuildGeneration;
    if (m_pendingDerivedBuild)
    {
        m_vtkBackend->discardConversion(
            m_pendingDerivedBuild->conversionRevision,
            graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
        qInfo() << "[GraphicsEngine] outcome=cancelled stage=derived-geometry reason=clear-mode-change-or-shutdown generation="
            << m_pendingDerivedBuild->generation;
    }
    m_pendingDerivedBuild.reset();
    m_cachedSurfaceTopology.reset();
    m_displayedDerivedSource.reset();
}

void GraphicsViewer::deferDerivedBuildsWhileHidden()
{
    // A hidden viewer builds derived geometry only on reveal or an explicit request. Drop the
    // queued build and make the running one stale so neither is converted further or uploaded;
    // the cached topology and the displayed geometry stay for the reveal, which rebuilds the
    // latest committed range once.
    if (!derivedBuildInFlight()) return;
    if (m_derivedBuildRunning)
    {
        m_derivedBuildCancelled = true;
        if (m_derivedBuildCancellation)
            m_derivedBuildCancellation->store(true, std::memory_order_relaxed);
    }
    ++m_derivedBuildGeneration;
    if (m_pendingDerivedBuild)
    {
        m_vtkBackend->discardConversion(
            m_pendingDerivedBuild->conversionRevision,
            graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
        qInfo() << "[GraphicsEngine] outcome=cancelled stage=derived-geometry reason=viewer-hidden generation="
            << m_pendingDerivedBuild->generation;
        m_pendingDerivedBuild.reset();
    }
    m_hiddenRenderPending = true;
}

bool GraphicsViewer::derivedBuildInFlight() const
{
    return m_derivedBuildRunning || m_pendingDerivedBuild.has_value();
}

void GraphicsViewer::releaseDerivedBuildCompletions()
{
    auto observations = std::move(m_derivedBuildCompletions);
    m_derivedBuildCompletions.clear();
    for (auto& observation : observations)
    {
        // Routed again: each observation captures the exact target that is current now.
        observation();
    }
}

void GraphicsViewer::presentPointCloud(const PointCloudData& cloud, const bool notifyTask)
{
    if (notifyTask)
    {
        beginVtkRenderTask(tr("Displaying point cloud..."));
    }
    m_vtkBackend->setPointCloud(cloud, submitVtkConversionForResource());
}

void GraphicsViewer::presentPointCloud(PointCloudData&& cloud, const bool notifyTask)
{
    if (notifyTask)
    {
        beginVtkRenderTask(tr("Displaying point cloud..."));
    }
    m_vtkBackend->setPointCloud(
        std::move(cloud), submitVtkConversionForResource());
}

void GraphicsViewer::presentSurfaceMesh(const SurfaceMeshData& mesh, const bool notifyTask)
{
    if (notifyTask)
    {
        beginVtkRenderTask(tr("Displaying surface mesh..."));
    }
    m_vtkBackend->setSurfaceMesh(mesh, submitVtkConversionForResource());
}

void GraphicsViewer::presentSurfaceMesh(SurfaceMeshData&& mesh, const bool notifyTask)
{
    if (notifyTask)
    {
        beginVtkRenderTask(tr("Displaying surface mesh..."));
    }
    m_vtkBackend->setSurfaceMesh(
        std::move(mesh), submitVtkConversionForResource());
}

void GraphicsViewer::beginVtkRenderTask(const QString& text)
{
    if (m_pendingVtkRenderTasks > 0)
    {
        return;
    }

    m_pendingVtkRenderTasks = 1;
    beginLongTask(text);
}

void GraphicsViewer::setLongTaskOverlaySuppressed(const bool suppressed)
{
    if (m_longTaskOverlaySuppressed == suppressed)
    {
        return;
    }
    m_longTaskOverlaySuppressed = suppressed;
    syncViewportOverlayMessage();
}

void GraphicsViewer::syncViewportOverlayMessage()
{
    if (m_viewportOverlay == nullptr) return;
    if (!m_saveOverlayText.isEmpty())
    {
        m_viewportOverlay->setMessage(m_saveOverlayText, GraphicsViewportOverlay::Kind::Info, true);
        return;
    }
    if (!m_longTaskOverlaySuppressed && m_longTaskDepth > 0 && !m_longTaskOverlayText.isEmpty())
    {
        m_viewportOverlay->setMessage(m_longTaskOverlayText, GraphicsViewportOverlay::Kind::Info, true);
        return;
    }
    if (!m_viewportMessageText.isEmpty())
    {
        const auto overlayKind = m_viewportMessageKind == ViewportMessageKind::Error
            ? GraphicsViewportOverlay::Kind::Error
            : (m_viewportMessageKind == ViewportMessageKind::Warning
                ? GraphicsViewportOverlay::Kind::Warning
                : GraphicsViewportOverlay::Kind::Info);
        m_viewportOverlay->setMessage(m_viewportMessageText, overlayKind, false);
        return;
    }
    m_viewportOverlay->clearMessage();
}

void GraphicsViewer::beginLongTask(const QString& text)
{
    ++m_longTaskDepth;
    m_longTaskOverlayText = text;
    if (!m_longTaskOverlaySuppressed)
    {
        syncViewportOverlayMessage();
        // Paint immediately before synchronous VTK geometry upload starts.
        if (m_viewportOverlay != nullptr && m_viewportOverlay->isVisible())
        {
            m_viewportOverlay->repaint();
        }
    }
    emit longTaskStarted(text);
}

void GraphicsViewer::endLongTask()
{
    if (m_longTaskDepth <= 0)
    {
        m_longTaskDepth = 0;
        return;
    }

    --m_longTaskDepth;
    if (m_longTaskDepth == 0)
    {
        m_longTaskOverlayText.clear();
        syncViewportOverlayMessage();
        emit longTaskFinished();
    }
}

GraphicsSubmitResult GraphicsViewer::setFrame(GraphicsFrame frame, GraphicsSubmitOptions options)
{
    graphics::presentation::PresentationRequest request;
    request.frame = std::move(frame);
    // A null source selects the implicit source; the scheduler resolves it to the current binding.
    if (options.source.has_value()) request.source = *options.source;
    request.expectedRevision = std::move(options.expectedRevision);
    request.routeToken = std::move(options.routeToken);
    request.onOutcome = std::move(options.onOutcome);
    return submitRequest(std::move(request));
}

GraphicsSubmitResult GraphicsViewer::submitRequest(graphics::presentation::PresentationRequest&& request)
{
    const bool workerCall = QThread::currentThread() != thread();
    if (workerCall)
    {
        GraphicsSubmitResult submission;
        std::optional<SchedulerItem> displaced;
        if (!enterIngressCall(true))
        {
            return {};
        }
        {
            const auto exitCall = qScopeGuard([this]() { exitIngressCall(true); });
            if (m_detachedHostRole.load(std::memory_order_acquire))
            {
                logPresentationRefusal("rejected", "detached-presentation-host", request.source.slot);
                GraphicsSubmitResult refusal;
                refusal.status = GraphicsSubmitStatus::UnregisteredSource;
                return refusal;
            }
            // Worker ingress requires a Qt event loop for the GUI wake.
            if (QCoreApplication::instance() == nullptr)
            {
                logPresentationRefusal("rejected", "shutdown-or-no-application", request.source.slot);
                return {};
            }
            const std::uint32_t slot = request.source.slot;
            auto result = m_presentationScheduler->submitWorker(std::move(request));
            if (result.outcome != nullptr)
            {
                logPresentationRefusal(result.outcome, result.reason, slot);
            }
            if (result.submission.status == GraphicsSubmitStatus::InvalidPayload && !request.isDocument())
                qWarning().noquote() << "[GraphicsFrame] rejected by setFrame:"
                    << QString::fromStdString(request.frame.validationFailureReason());
            submission = result.submission;
            displaced = std::move(result.replaced);
        }
        // The displaced ticket's terminal event runs on this ingress thread with no
        // lock and no ingress guard held, so a handler that waits on GUI teardown
        // cannot deadlock the destructor.
        if (displaced)
        {
            logPresentationDrop(*displaced, "coalesced", "latest-only-replaced-by-newer-frame");
            deliverOutcome(*displaced, GraphicsFrameOutcome::Superseded);
        }
        return submission;
    }

    if (m_detachedHostRole.load(std::memory_order_acquire))
    {
        logPresentationRefusal("rejected", "detached-presentation-host", request.source.slot);
        GraphicsSubmitResult refusal;
        refusal.status = GraphicsSubmitStatus::UnregisteredSource;
        return refusal;
    }
    const QPointer<GraphicsViewer> self(this);
    const std::uint32_t slot = request.source.slot;
    auto result = m_presentationScheduler->submitGui(std::move(request));
    if (result.outcome != nullptr)
    {
        logPresentationRefusal(result.outcome, result.reason, slot);
    }
    if (result.submission.status == GraphicsSubmitStatus::InvalidPayload && !request.isDocument())
        qWarning().noquote() << "[GraphicsFrame] rejected by setFrame:"
            << QString::fromStdString(request.frame.validationFailureReason());
    // #844: applyNow items left this method's scheduler, so the destructor cannot
    // see them. When a callback destroys this viewer, every item not yet claimed is
    // delivered Cancelled exactly once from item state.
    std::size_t nextUnclaimed = 0;
    const auto cancelUnclaimed = qScopeGuard([&result, &nextUnclaimed]() {
        for (std::size_t index = nextUnclaimed; index < result.applyNow.size(); ++index)
        {
            deliverSchedulerItemOutcome(result.applyNow[index], GraphicsFrameOutcome::Cancelled, std::nullopt, nullptr);
        }
    });
    if (result.replaced)
    {
        logPresentationDrop(*result.replaced, "coalesced", "latest-only-replaced-by-newer-frame");
        deliverOutcome(*result.replaced, GraphicsFrameOutcome::Superseded);
        if (!self) return result.submission;
    }
    while (nextUnclaimed < result.applyNow.size())
    {
        auto& item = result.applyNow[nextUnclaimed++];
        // The new GUI frame applies directly, even for a hidden viewer; queued older
        // worker frames keep their hidden-view skip contract.
        const bool isNewGuiFrame = result.submission.ticket.has_value()
            && item.admissionSequence == result.submission.ticket->admissionSequence;
        claimItem(std::move(item), false, isNewGuiFrame);
        if (!self) return result.submission;
    }
    return result.submission;
}

std::optional<GraphicsSourceBinding> GraphicsViewer::sourceBinding(const std::string_view sourceId) const
{
    // The scheduler owns the binding table under its own lock, so any thread may resolve a name.
    const QString id = QString::fromUtf8(sourceId.data(), static_cast<qsizetype>(sourceId.size())).trimmed();
    return m_presentationScheduler->bindingForId(id.toStdString());
}

std::vector<GraphicsSourceDescriptor> GraphicsViewer::sources() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    std::vector<GraphicsSourceDescriptor> result;
    result.reserve(activeRegisteredSourceCount());
    for (std::size_t index = 1; index < m_sourceState.sourceSlots.size(); ++index)
    {
        if (!m_sourceState.sourceSlots[index].active)
        {
            continue;
        }
        result.push_back(m_sourceState.sourceSlots[index].descriptor);
    }
    return result;
}

std::size_t GraphicsViewer::activeRegisteredSourceCount() const noexcept
{
    std::size_t count = 0;
    for (std::size_t index = 1; index < m_sourceState.sourceSlots.size(); ++index)
    {
        if (m_sourceState.sourceSlots[index].active)
        {
            ++count;
        }
    }
    return count;
}

GraphicsViewer* GraphicsViewer::detachedHostForBinding(const GraphicsSourceBinding binding) const noexcept
{
    if (isDetachedHost())
    {
        return nullptr;
    }
    for (const auto& [tabId, record] : m_detachedTabBindings.asKeyValueRange())
    {
        if (!(record.binding == binding))
        {
            continue;
        }
        GraphicsViewer* const host = m_detachedTabHosts.value(tabId).data();
        if (host != nullptr)
        {
            return host;
        }
    }
    return nullptr;
}

GraphicsViewer::SourceSlot* GraphicsViewer::slotFor(const GraphicsSourceBinding& binding) noexcept
{
    if (!binding.valid() || binding.slot >= m_sourceState.sourceSlots.size()
        || !m_sourceState.sourceSlots[binding.slot].active
        || m_sourceState.sourceSlots[binding.slot].binding != binding)
        return nullptr;
    return &m_sourceState.sourceSlots[binding.slot];
}

const GraphicsViewer::SourceSlot* GraphicsViewer::slotFor(const GraphicsSourceBinding& binding) const noexcept
{
    if (!binding.valid() || binding.slot >= m_sourceState.sourceSlots.size()
        || !m_sourceState.sourceSlots[binding.slot].active
        || m_sourceState.sourceSlots[binding.slot].binding != binding)
        return nullptr;
    return &m_sourceState.sourceSlots[binding.slot];
}

std::optional<GraphicsSourceSnapshot> GraphicsViewer::activeSourceSnapshot() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!m_activeView.hasActiveSource || m_activeView.activeSlot >= m_sourceState.sourceSlots.size()
        || !m_sourceState.sourceSlots[m_activeView.activeSlot].active
        || m_sourceState.sourceSlots[m_activeView.activeSlot].root == nullptr)
        return std::nullopt;
    const SourceSlot& slot = m_sourceState.sourceSlots[m_activeView.activeSlot];
    return GraphicsSourceSnapshot{{slot.binding, slot.revision}, slot.descriptor, slot.root};
}

std::optional<GraphicsSourceSnapshot> GraphicsViewer::sourceSnapshot(const GraphicsSourceBinding binding) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    const SourceSlot* slot = slotFor(binding);
    if (slot == nullptr || slot->root == nullptr) return std::nullopt;
    return GraphicsSourceSnapshot{{slot->binding, slot->revision}, slot->descriptor, slot->root};
}

GraphicsSceneSnapshot GraphicsViewer::sceneSnapshot() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    GraphicsSceneSnapshot scene;
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active || slot.root == nullptr) continue;
        scene.sources.push_back({{slot.binding, slot.revision}, slot.descriptor, slot.root});
    }
    if (m_activeView.hasActiveSource && m_activeView.activeSlot < m_sourceState.sourceSlots.size()
        && m_sourceState.sourceSlots[m_activeView.activeSlot].active
        && m_sourceState.sourceSlots[m_activeView.activeSlot].root != nullptr
        && !m_activeView.activeFrameResourceId.isEmpty())
        scene.active = GraphicsResourceKey{m_sourceState.sourceSlots[m_activeView.activeSlot].binding, m_activeView.activeFrameResourceId.toStdString()};
    return scene;
}

bool GraphicsViewer::setActiveFrameResource(const GraphicsResourceKey& key)
{
    SourceSlot* slot = slotFor(key.source);
    if (slot == nullptr || slot->root == nullptr) return false;
    const GraphicsFrame& root = *slot->root;
    const std::string& id = key.resourceId;
    const auto matches = [&id](const auto& resource) { return resource.descriptor.id == id; };
    const bool isImage = std::any_of(root.images().begin(), root.images().end(), matches);
    const bool isRange = std::any_of(root.ranges().begin(), root.ranges().end(), matches);
    const bool isPointCloud = std::any_of(root.pointClouds().begin(), root.pointClouds().end(), matches);
    const bool isSurface = std::any_of(root.surfaces().begin(), root.surfaces().end(), matches);
    if (!isImage && !isRange && !isPointCloud && !isSurface) return false;

    // #844: activation, mode change, backend selection and the Selection emission run
    // callbacks that may destroy this viewer or replace its topology: recheck
    // liveness after each and re-resolve the slot by binding.
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = key.source;
    beginDisplayUpdate();
    const auto update = qScopeGuard([self] { if (self) self->endDisplayUpdate(); });
    const GraphicsDisplayMode resourceMode = isImage ? GraphicsDisplayMode::Image2D
        : (isRange ? GraphicsDisplayMode::Range2D
            : (isPointCloud ? GraphicsDisplayMode::PointCloud3D
                            : GraphicsDisplayMode::Surface3D));
    const bool modeChanged = m_displayMode != resourceMode;
    const bool rootChanged = !m_activeView.hasActiveSource || m_activeView.activeSlot != key.source.slot;
    const bool selectionChanged = rootChanged || m_activeView.activeFrameResourceId != QString::fromStdString(id);
    if (m_sourceLayoutPreference == GraphicsSourceLayout::Grid)
    {
        // #854 F2b: check the existing Grid claim map before changing selection.
        // A participating tab stays in effective Grid only for its assigned 2D
        // target; any other representation (including an explicit 3D resource)
        // temporarily exits to Tabs without writing the stored preference.
        // Selection itself never recomputes or reassigns Grid claims.
        const auto [targetTabId, targetResourceId] = resolveTabForResource(*slot, QString::fromStdString(id));
        Q_UNUSED(targetResourceId);
        const GridClaim* const claim = targetTabId.isEmpty() ? nullptr : claimForTab(targetTabId);
        const bool compatible = claim != nullptr && claim->target.binding == key.source
            && claim->target.resourceId == id && claim->mode() == resourceMode;
        m_gridSelectionIncompatible = !compatible;
        updateEffectiveSourceLayout();
        syncEffectiveLayoutToBackend();
        if (!self) return false;
        slot = slotFor(binding);
        if (slot == nullptr) return false;
    }
    activateSlotResource(*slot, QString::fromStdString(id));
    if (!self) return false;
    // Apply the target mode filter before selecting its 2D page.
    (void)setDisplayModeInternal(resourceMode, true);
    if (!self) return false;
    slot = slotFor(binding);
    if (slot == nullptr) return false;
    if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
    {
        if (!m_activeView.activeTabId.isEmpty() && m_imageBackend->activeSource() != m_activeView.activeTabId)
            m_imageBackend->setActiveSource(m_activeView.activeTabId);
    }
    else if (isImage || isRange)
    {
        const QString page = pageIdOf(*slot, id);
        if (!page.isEmpty() && m_imageBackend->activeSource() != page)
            m_imageBackend->setActiveSource(page);
    }
    if (!self) return false;
    slot = slotFor(binding);
    if (slot == nullptr) return false;
    if (!modeChanged)
    {
        requestDisplayRefresh(false, true);
    }
    if (selectionChanged)
    {
        GraphicsPrimaryCommit commit;
        commit.change = GraphicsPrimaryChange::Selection;
        commit.snapshot = GraphicsSourceSnapshot{{slot->binding, slot->revision}, slot->descriptor, slot->root};
        emit primaryFrameCommitted(std::move(commit));
    }
    return true;
}

std::optional<GraphicsResourceKey> GraphicsViewer::activeFrameResource() const
{
    if (!m_activeView.hasActiveSource || m_activeView.activeSlot >= m_sourceState.sourceSlots.size()
        || !m_sourceState.sourceSlots[m_activeView.activeSlot].active
        || m_activeView.activeFrameResourceId.isEmpty())
        return std::nullopt;
    return GraphicsResourceKey{m_sourceState.sourceSlots[m_activeView.activeSlot].binding, m_activeView.activeFrameResourceId.toStdString()};
}

void GraphicsViewer::setSteppedRoute(const GraphicsSourceBinding source,
                                     const GraphicsPresentationRouteToken& token, const bool active)
{
    if (m_detachedHostRole.load(std::memory_order_acquire) || isDetachedHost())
    {
        return;
    }
    // The scheduler lock orders this against admission; a host calls it at stepped acquisition start and end.
    m_presentationScheduler->setSteppedRoute(source, token, active);
}

bool GraphicsViewer::validateSources(const std::vector<GraphicsSourceDescriptor>& sources,
                                     std::vector<QString>& ids, QHash<QString, QString>& titles)
{
    if (sources.empty()) return false;
    QSet<unsigned int> indices;
    ids.clear();
    titles.clear();
    ids.reserve(sources.size());
    for (const GraphicsSourceDescriptor& source : sources)
    {
        const QString id = QString::fromStdString(source.id).trimmed();
        if (id.isEmpty() || titles.contains(id) || indices.contains(source.index)) return false;
        indices.insert(source.index);
        const QString title = QString::fromStdString(source.displayName).trimmed();
        titles.insert(id, title.isEmpty() ? id : title);
        ids.push_back(id);
    }
    return true;
}

bool GraphicsViewer::replaceTopology(const std::vector<GraphicsSourceDescriptor>& sources,
                                     const std::vector<QString>& ids,
                                     const QHash<QString, QString>& titles,
                                     std::vector<SchedulerItem>& cancelled)
{
    const QPointer<GraphicsViewer> self(this);
    if (isDetachedHost())
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        if (m_presentationScheduler->isShuttingDown()) return false;
    }
    // #844 P1-a: liveness is not validity. Capture the presentation generation before
    // the first callback-running call; a reentrant replacement/clear that completes
    // during this operation bumps it, and this stale outer operation must then abort
    // without overwriting the newer configuration.
    const std::uint64_t entryGeneration = m_presentationGeneration;
    if (m_sourceState.liveSourceRegistryEpoch < (std::numeric_limits<std::uint64_t>::max)())
    {
        ++m_sourceState.liveSourceRegistryEpoch;
    }
    QSet<QString> registeredEpochs;
    for (const LiveAnalysisBinding& binding : std::as_const(m_liveAnalysisBindings))
    {
        if (registeredEpochs.contains(binding.sourceId)) continue;
        registeredEpochs.insert(binding.sourceId);
        std::uint64_t& epoch = m_sourceState.liveSourceEpochs[binding.sourceId];
        if (epoch < (std::numeric_limits<std::uint64_t>::max)()) ++epoch;
    }
    refreshLiveAnalysisAvailability();
    if (!self || m_presentationGeneration != entryGeneration)
    {
        return false;
    }
    // #844 P1-a: validate-then-commit. Every callback-running teardown step runs on
    // the current topology first; the replacement is committed only afterwards, in
    // one section that runs no callback. A reentrant operation that completes during
    // teardown therefore always finds a consistent viewer/scheduler pair, and this
    // stale outer operation aborts without having registered anything, so there is
    // nothing to roll back.
    // The old slots still own their pages: drop payload, pages and selection first.
    // #854 F3: the replacement invalidates every binding, so mirrored tabs retire
    // cleanly on their Detached GVs before the authoritative slots are rebuilt.
    if (!m_detachedHosts.isEmpty() || !m_detachedTabHosts.isEmpty() || !m_detachedTabBindings.isEmpty())
    {
        const QVector<QPointer<GraphicsViewer>> hosts = m_detachedHosts;
        m_detachedHosts.clear();
        m_detachedTabHosts.clear();
        m_detachedTabBindings.clear();
        // The owner no longer tracks these hosts, so every captured host is retired
        // even when a reentrant operation overtakes this replacement midway; aborting
        // inside the loop would orphan the remaining hosts' mirrored bindings.
        for (const QPointer<GraphicsViewer>& host : hosts)
        {
            if (host != nullptr)
            {
                host->handleAuthoritativeTeardown();
            }
            if (!self)
            {
                return false;
            }
        }
        if (m_presentationGeneration != entryGeneration)
        {
            return false;
        }
    }
    if (!resetScenePayload() || !self || m_presentationGeneration != entryGeneration)
    {
        return false;
    }
    // Teardown must have quiesced: a callback that committed data or detached a tab
    // on the old topology after its withdrawal overtook this replacement. Abort and
    // leave that newer, consistent state in place.
    if (!m_detachedHosts.isEmpty() || !m_detachedTabHosts.isEmpty() || !m_detachedTabBindings.isEmpty())
    {
        return false;
    }
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (slot.active && (!slot.pages.empty() || slot.root != nullptr))
        {
            return false;
        }
    }
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        if (m_presentationScheduler->isShuttingDown()) return false;
        std::vector<std::string> registeredIds;
        registeredIds.reserve(ids.size());
        for (const QString& id : ids) registeredIds.push_back(id.toStdString());
        m_presentationScheduler->setRegisteredSources(registeredIds, cancelled);
        generation = ++m_presentationGeneration;
    }
    m_sourceState.sourceSlots.clear();
    SourceSlot implicit;
    implicit.binding = m_presentationScheduler->bindingForSlot(0);
    m_sourceState.sourceSlots.push_back(std::move(implicit));
    QVector<QPair<QString, QString>> backendSources;
    backendSources.reserve(static_cast<qsizetype>(sources.size()));
    for (std::size_t index = 0; index < sources.size(); ++index)
    {
        SourceSlot slot;
        slot.binding = m_presentationScheduler->bindingForSlot(static_cast<std::uint32_t>(index + 1U));
        slot.descriptor = sources[index];
        slot.id = ids[index];
        slot.title = titles.value(slot.id);
        m_sourceState.sourceSlots.push_back(std::move(slot));
    }
    for (std::size_t index = 1; index < m_sourceState.sourceSlots.size(); ++index)
    {
        SourceSlot& slot = m_sourceState.sourceSlots[index];
        // The reserved tab keeps the stable source order before any payload arrives.
        slot.reservedPageId = newPageId(slot);
        m_imageBackend->setSourceSlotIndex(slot.reservedPageId, producerSlotOf(slot));
        backendSources.push_back({slot.reservedPageId, slot.title});
    }
    const QPointer<MultiSourceImageBackend> imageBackendGuard(m_imageBackend);
    m_imageBackend->setSources(backendSources);
    // setSources() drains completions synchronously (via clearData()); one may
    // destroy the image backend or this viewer, so never dereference either after.
    if (!self || !imageBackendGuard)
    {
        return false;
    }
    if (m_presentationGeneration != generation)
    {
        // Overtaken after this replacement committed: the newer operation ran on a
        // consistent topology and owns the final state.
        return false;
    }
    m_imageBackend->setSourceControlsAllowed(activeRegisteredSourceCount() > 1U);
    return true;
}

bool GraphicsViewer::setSources(std::vector<GraphicsSourceDescriptor> sources)
{
    if (thread() != QThread::currentThread()) return false;
    const QPointer<GraphicsViewer> self(this);
    std::vector<QString> ids;
    QHash<QString, QString> titles;
    if (!validateSources(sources, ids, titles)) return false;
    std::vector<SchedulerItem> cancelled;
    // #844 P1-b: items cancelled by the re-registration below must be delivered
    // exactly once on every exit, including exits where a completion callback
    // destroyed this viewer or a reentrant operation overtook this one. The
    // normal dispatch moves each handler out first, so the guard cannot
    // double-deliver.
    const auto deliverCancelledOnExit = qScopeGuard([&cancelled]() {
        deliverCancelledSchedulerItems(cancelled, GraphicsFrameOutcome::Cancelled,
                                       "source-reregistration");
    });
    const bool hadScene = m_activeView.hasActiveSource;
    if (!replaceTopology(sources, ids, titles, cancelled)) return false;
    if (!self)
    {
        return false;
    }
    const std::uint64_t generation = m_presentationGeneration;
    dispatchSchedulerCancelled(cancelled, GraphicsFrameOutcome::Cancelled, "source-reregistration");
    if (!self || m_presentationGeneration != generation)
    {
        return false;
    }
    if (hadScene)
    {
        GraphicsPrimaryCommit commit;
        commit.change = GraphicsPrimaryChange::Cleared;
        emit primaryFrameCommitted(std::move(commit));
        if (!self || m_presentationGeneration != generation)
        {
            return false;
        }
    }
    if (m_livePresentationWork && m_livePresentationWork->applied)
        finishLivePresentation(false);
    return self != nullptr && m_presentationGeneration == generation;
}

std::optional<GraphicsSourceBinding> GraphicsViewer::addSource(GraphicsSourceDescriptor source)
{
    if (thread() != QThread::currentThread())
    {
        return std::nullopt;
    }
    if (isDetachedHost())
    {
        return std::nullopt;
    }
    const QString trimmedId = QString::fromStdString(source.id).trimmed();
    const QString trimmedDisplayName = QString::fromStdString(source.displayName).trimmed();
    if (trimmedId.isEmpty())
    {
        return std::nullopt;
    }
    for (std::size_t index = 1; index < m_sourceState.sourceSlots.size(); ++index)
    {
        const SourceSlot& slot = m_sourceState.sourceSlots[index];
        if (!slot.active)
        {
            continue;
        }
        if (slot.id == trimmedId || slot.descriptor.index == source.index)
        {
            return std::nullopt;
        }
    }
    std::optional<GraphicsSourceBinding> binding;
    {
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        binding = m_presentationScheduler->addRegisteredSource(trimmedId.toStdString());
    }
    if (!binding.has_value())
    {
        return std::nullopt;
    }
    while (m_sourceState.sourceSlots.size() <= binding->slot)
    {
        m_sourceState.sourceSlots.push_back(SourceSlot{});
    }
    SourceSlot& slot = m_sourceState.sourceSlots[binding->slot];
    slot = SourceSlot{};
    slot.active = true;
    slot.dynamic = true;
    slot.binding = *binding;
    source.id = trimmedId.toStdString();
    source.displayName = trimmedDisplayName.toStdString();
    slot.descriptor = source;
    slot.id = trimmedId;
    slot.title = trimmedDisplayName.isEmpty() ? trimmedId : trimmedDisplayName;
    slot.revision = 0;
    slot.root.reset();
    slot.producerSlot = static_cast<std::size_t>(-1);
    slot.reservedPageId.clear();
    return binding;
}

bool GraphicsViewer::removeSource(const GraphicsSourceBinding binding)
{
    if (thread() != QThread::currentThread())
    {
        return false;
    }
    if (isDetachedHost() || binding.slot == 0U)
    {
        return false;
    }
    SourceSlot* slot = slotFor(binding);
    if (slot == nullptr)
    {
        return false;
    }

    const QPointer<GraphicsViewer> self(this);
    std::vector<SchedulerItem> cancelled;
    const auto deliverCancelledOnExit = qScopeGuard([&cancelled]() {
        deliverCancelledSchedulerItems(cancelled, GraphicsFrameOutcome::Cancelled, "source-removed");
    });
    const bool wasActive = m_activeView.hasActiveSource && m_activeView.activeSlot == binding.slot;

    // Phase A: retire the scheduler entry (no callbacks), then remove the
    // logical slot state, page keys, active projection and Live sources with
    // zero external callbacks. Every later step rechecks liveness.
    {
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        if (!m_presentationScheduler->removeRegisteredSource(binding, cancelled))
        {
            return false;
        }
    }
    slot = slotFor(binding);
    if (slot == nullptr)
    {
        return false;
    }
    QVector<QString> attachedPageIds;
    attachedPageIds.reserve(static_cast<qsizetype>(slot->pages.size()));
    for (const PageEntry& page : slot->pages)
    {
        attachedPageIds.push_back(page.pageId);
    }
    if (!slot->reservedPageId.isEmpty())
    {
        attachedPageIds.push_back(slot->reservedPageId);
    }
    struct DetachedClose
    {
        QString tabId;
        QPointer<GraphicsViewer> host;
    };
    QVector<DetachedClose> detachedTabs;
    for (const auto& [tabId, record] : m_detachedTabBindings.asKeyValueRange())
    {
        if (record.binding == binding)
        {
            detachedTabs.push_back(DetachedClose{tabId, m_detachedTabHosts.value(tabId)});
        }
    }
    const QString removedId = slot->id;
    for (const QString& pageId : attachedPageIds)
    {
        m_sourceState.pageKeys.remove(pageId);
        m_userTabOrder.removeAll(pageId);
    }
    for (const DetachedClose& detached : detachedTabs)
    {
        m_sourceState.pageKeys.remove(detached.tabId);
        m_userTabOrder.removeAll(detached.tabId);
    }
    slot->root.reset();
    slot->pages.clear();
    slot->cohortRepresentatives.clear();
    slot->closedIndependentRoles.clear();
    slot->reservedPageId.clear();
    slot->id.clear();
    slot->title.clear();
    slot->descriptor = {};
    slot->binding = {};
    slot->active = false;
    slot->dynamic = false;
    slot->revision = 0;
    slot->producerSlot = static_cast<std::size_t>(-1);
    for (const DetachedClose& detached : detachedTabs)
    {
        if (detached.host != nullptr)
        {
            detached.host->cancelDerivedBuildForTab(detached.tabId);
        }
        else
        {
            m_detachedTabHosts.remove(detached.tabId);
            m_detachedTabBindings.remove(detached.tabId);
        }
    }
    if (wasActive)
    {
        clearActiveViewProjection();
        m_pendingTabCameraRestore.reset();
    }
    if (!self)
    {
        return true;
    }
    for (const QString& pageId : attachedPageIds)
    {
        invalidateLiveSource(pageId);
        if (!self)
        {
            return true;
        }
    }
    for (const DetachedClose& detached : detachedTabs)
    {
        invalidateLiveSource(detached.tabId);
        if (!self)
        {
            return true;
        }
    }
    if (!removedId.isEmpty())
    {
        invalidateLiveSource(removedId);
        if (!self)
        {
            return true;
        }
    }

    // Phase B: retire detached tabs through their host's two-phase withdrawal,
    // then settle and withdraw every attached page with liveness rechecks.
    for (const DetachedClose& detached : detachedTabs)
    {
        if (!self)
        {
            return true;
        }
        if (const QPointer<GraphicsViewer> host = detached.host; host != nullptr)
        {
            (void)host->retireMirroredTabForWithdrawal(detached.tabId);
        }
        if (!self)
        {
            return true;
        }
    }
    if (!self)
    {
        return true;
    }
    for (auto it = m_detachedTabBindings.begin(); it != m_detachedTabBindings.end();)
    {
        if (it->binding == binding)
        {
            m_detachedTabHosts.remove(it.key());
            it = m_detachedTabBindings.erase(it);
        }
        else
        {
            ++it;
        }
    }
    for (const QString& pageId : attachedPageIds)
    {
        settleLiveBarrierTargetsForTab(pageId);
        if (!self)
        {
            return true;
        }
        withdrawSourcePage(pageId);
        if (!self)
        {
            return true;
        }
    }
    dispatchSchedulerCancelled(cancelled, GraphicsFrameOutcome::Cancelled, "source-removed");
    if (!self)
    {
        return true;
    }
    if (wasActive && (!m_activeView.hasActiveSource || m_activeView.activeSlot == binding.slot))
    {
        const bool selected = activateFirstRemainingTab();
        if (!self)
        {
            return true;
        }
        if (!selected)
        {
            clearActiveViewProjection();
        }
        GraphicsPrimaryCommit commit;
        if (selected && m_activeView.hasActiveSource
            && m_activeView.activeSlot < m_sourceState.sourceSlots.size()
            && m_sourceState.sourceSlots[m_activeView.activeSlot].active
            && m_sourceState.sourceSlots[m_activeView.activeSlot].root != nullptr)
        {
            const SourceSlot& active = m_sourceState.sourceSlots[m_activeView.activeSlot];
            commit.change = GraphicsPrimaryChange::Selection;
            commit.snapshot = GraphicsSourceSnapshot{
                {active.binding, active.revision}, active.descriptor, active.root};
        }
        else
        {
            commit.change = GraphicsPrimaryChange::Cleared;
        }
        emit primaryFrameCommitted(std::move(commit));
        if (!self)
        {
            return true;
        }
    }
    recomputeGridClaims();
    if (!self)
    {
        return true;
    }
    evaluateGridAfterTopology();
    if (!self)
    {
        return true;
    }
    syncAttachedTabStrip();
    if (!self)
    {
        return true;
    }
    requestDisplayRefresh(true, true);
    return true;
}

bool GraphicsViewer::setSourceTitle(const GraphicsSourceBinding binding, const QString& title)
{
    if (thread() != QThread::currentThread())
    {
        return false;
    }
    if (isDetachedHost())
    {
        return false;
    }
    SourceSlot* slot = slotFor(binding);
    if (slot == nullptr)
    {
        return false;
    }
    const QString trimmed = title.trimmed();
    const QString effectiveTitle = binding.slot == 0U
        ? trimmed : (trimmed.isEmpty() ? slot->id : trimmed);
    slot->title = effectiveTitle;
    slot->descriptor.displayName = effectiveTitle.toStdString();
    const QPointer<GraphicsViewer> self(this);
    const bool hasRoot = slot->root != nullptr;
    if (hasRoot)
    {
        for (PageEntry& entry : slot->pages)
        {
            entry.title = pageTitle(*slot, *slot->root, entry.resourceId, entry.displayName);
        }
    }
    if (hasRoot)
    {
        syncAttachedTabStrip();
        if (!self)
        {
            return true;
        }
    }
    const QVector<QPointer<GraphicsViewer>> hosts = m_detachedHosts;
    for (const QPointer<GraphicsViewer>& hostGuard : hosts)
    {
        if (!self)
        {
            return true;
        }
        if (hostGuard == nullptr)
        {
            continue;
        }
        GraphicsViewer* const host = hostGuard.data();
        SourceSlot* const mirrored = host->slotFor(binding);
        if (mirrored == nullptr)
        {
            continue;
        }
        mirrored->title = effectiveTitle;
        mirrored->descriptor.displayName = effectiveTitle.toStdString();
        QVector<QString> changedTitles;
        if (mirrored->root != nullptr)
        {
            for (PageEntry& entry : mirrored->pages)
            {
                const QString updated = host->pageTitle(
                    *mirrored, *mirrored->root, entry.resourceId, entry.displayName);
                if (updated != entry.title)
                {
                    entry.title = updated;
                    changedTitles.push_back(updated);
                }
            }
        }
        if (!changedTitles.isEmpty())
        {
            host->syncAttachedTabStrip();
            if (!self || hostGuard == nullptr)
            {
                continue;
            }
            for (const QString& changedTitle : changedTitles)
            {
                if (!self || hostGuard == nullptr)
                {
                    break;
                }
                emit hostGuard->detachedTabTitleChanged(changedTitle);
            }
        }
    }
    return true;
}

GraphicsViewer* GraphicsViewer::hostViewerForSource(const GraphicsSourceBinding binding) const noexcept
{
    if (const SourceSlot* slot = slotFor(binding); slot != nullptr && !slot->pages.empty())
    {
        return const_cast<GraphicsViewer*>(this);
    }
    return detachedHostForBinding(binding);
}

QStringList GraphicsViewer::pageIdsForSource(const GraphicsSourceBinding binding) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (const GraphicsViewer* const owner = authoritativeOwner(); owner != nullptr && owner != this)
    {
        return owner->pageIdsForSource(binding);
    }
    if (slotFor(binding) == nullptr)
    {
        return {};
    }
    QStringList ids;
    QSet<QString> seen;
    auto collectHost = [&](const GraphicsViewer* host) {
        const SourceSlot* const hostSlot = host != nullptr ? host->slotFor(binding) : nullptr;
        if (hostSlot == nullptr)
        {
            return;
        }
        for (const PageEntry& entry : hostSlot->pages)
        {
            if (!seen.contains(entry.pageId))
            {
                seen.insert(entry.pageId);
                ids.append(entry.pageId);
            }
        }
    };
    collectHost(this);
    for (const QPointer<GraphicsViewer>& host : m_detachedHosts)
    {
        if (host != nullptr && host.data() != this)
        {
            collectHost(host.data());
        }
    }
    return ids;
}

bool GraphicsViewer::activateSource(const GraphicsSourceBinding binding)
{
    if (thread() != QThread::currentThread())
    {
        return false;
    }
    SourceSlot* slot = slotFor(binding);
    if (slot == nullptr || slot->pages.empty())
    {
        return false;
    }
    const QString tabId = slot->pages.front().pageId;
    if (m_activeView.hasActiveSource && m_activeView.activeSlot == binding.slot
        && m_activeView.activeTabId == tabId)
    {
        return true;
    }
    const QPointer<GraphicsViewer> self(this);
    activateLogicalTab(tabId);
    return self != nullptr;
}

std::optional<GraphicsViewState> GraphicsViewer::viewStateForSource(const GraphicsSourceBinding binding) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (QThread::currentThread() != thread())
    {
        return std::nullopt;
    }
    const SourceSlot* slot = slotFor(binding);
    if (slot == nullptr)
    {
        return std::nullopt;
    }
    const auto emptyState = [this]() {
        GraphicsViewState state;
        state.mode = m_displayMode;
        state.preferredMode = m_displayModePreference;
        state.displayOptions = m_displayOptions;
        state.surfaceOptions = surfaceRenderOptions();
        state.pointCloudOptions = pointCloudRenderOptions();
        state.rangeChannel = m_activeChannel;
        state.sourceLayout = m_effectiveSourceLayout;
        state.sourceLayoutAvailable = hostSourceLayoutAvailable();
        return state;
    };
    if (slot->pages.empty())
    {
        if (GraphicsViewer* const host = detachedHostForBinding(binding); host != nullptr)
        {
            return host->viewState();
        }
        return emptyState();
    }
    if (slot->root == nullptr)
    {
        return emptyState();
    }
    if (m_activeView.hasActiveSource && m_activeView.activeSlot == binding.slot)
    {
        GraphicsViewState state = viewState();
        QSet<QString> slotPages;
        slotPages.reserve(static_cast<qsizetype>(slot->pages.size()));
        for (const PageEntry& entry : slot->pages)
        {
            slotPages.insert(entry.pageId);
        }
        std::vector<Graphics2DPageState> filtered;
        filtered.reserve(state.pages.size());
        for (Graphics2DPageState& page : state.pages)
        {
            const QString pageId = QString::fromStdString(page.id);
            if (!slotPages.contains(pageId))
            {
                continue;
            }
            for (const PageEntry& entry : slot->pages)
            {
                if (entry.pageId == pageId)
                {
                    page.title = entry.title.toStdString();
                    break;
                }
            }
            filtered.push_back(std::move(page));
        }
        state.pages = std::move(filtered);
        return state;
    }

    const GraphicsFrame& root = *slot->root;
    const PageEntry& front = slot->pages.front();
    GraphicsViewState state;
    state.mode = front.displayMode;
    state.preferredMode = front.tabModePreference;
    GraphicsDisplayOptions display = m_displayOptions;
    if (front.presentationCustomized)
    {
        copyTabVisualFields(display, front.visualOptions);
    }
    state.displayOptions = display;
    ColorMappingSettings mapping;
    static_cast<GraphicsColorOptions&>(mapping) = display.colorOptions;
    mapping.scalarRangeMode = display.rainbowRangeMode == GraphicsDisplayOptions::RainbowRangeMode::Manual
        ? ScalarRangeMode::Fixed
        : (display.rainbowRangeFirstFrame ? ScalarRangeMode::FirstFrame : ScalarRangeMode::FrameAuto);
    mapping.rainbowRanges = display.rainbowManualRanges;
    SurfaceRenderOptions surface;
    static_cast<ColorMappingSettings&>(surface) = mapping;
    static_cast<SurfaceAppearance&>(surface) = front.presentationCustomized
        ? front.surfaceAppearance : m_surfaceAppearance;
    state.surfaceOptions = surface;
    PointCloudRenderOptions pointCloud;
    static_cast<ColorMappingSettings&>(pointCloud) = mapping;
    static_cast<PointCloudAppearance&>(pointCloud) = front.presentationCustomized
        ? front.pointCloudAppearance : m_pointCloudAppearance;
    state.pointCloudOptions = pointCloud;
    state.rangeChannel = front.activeChannel;
    state.sourceLayout = m_effectiveSourceLayout;
    state.sourceLayoutAvailable = hostSourceLayoutAvailable();
    state.activeResourceId = front.resourceId;

    const std::array<std::string, 4> cohort = resolveTabCohort(*slot, front);
    const GraphicsImageResource* image = nullptr;
    if (!cohort[0].empty())
    {
        const auto found = std::find_if(root.images().begin(), root.images().end(),
            [&cohort](const GraphicsImageResource& resource) {
                return resource.descriptor.id == cohort[0];
            });
        if (found != root.images().end()) image = &*found;
    }
    const GraphicsRangeResource* range = nullptr;
    if (!cohort[1].empty())
    {
        const auto found = std::find_if(root.ranges().begin(), root.ranges().end(),
            [&cohort](const GraphicsRangeResource& resource) {
                return resource.descriptor.id == cohort[1];
            });
        if (found != root.ranges().end()) range = &*found;
    }
    const GraphicsPointCloudResource* cloud = nullptr;
    if (!cohort[2].empty())
    {
        const auto found = std::find_if(root.pointClouds().begin(), root.pointClouds().end(),
            [&cohort](const GraphicsPointCloudResource& resource) {
                return resource.descriptor.id == cohort[2];
            });
        if (found != root.pointClouds().end()) cloud = &*found;
    }
    const GraphicsSurfaceResource* surfaceResource = nullptr;
    if (!cohort[3].empty())
    {
        const auto found = std::find_if(root.surfaces().begin(), root.surfaces().end(),
            [&cohort](const GraphicsSurfaceResource& resource) {
                return resource.descriptor.id == cohort[3];
            });
        if (found != root.surfaces().end()) surfaceResource = &*found;
    }
    const bool hasImage = image != nullptr;
    const bool hasRange = range != nullptr;
    const bool hasSurface = surfaceResource != nullptr
        || (range != nullptr && range->payload.canDeriveSurface())
        || (image != nullptr && graphicsImageCanFormSurface(image->payload));
    const bool hasPointCloud = cloud != nullptr
        || (range != nullptr && range->payload.canDerivePointCloud());
    if (hasImage) state.availableModes.push_back(GraphicsDisplayMode::Image2D);
    if (hasRange) state.availableModes.push_back(GraphicsDisplayMode::Range2D);
    if (hasSurface) state.availableModes.push_back(GraphicsDisplayMode::Surface3D);
    if (hasPointCloud) state.availableModes.push_back(GraphicsDisplayMode::PointCloud3D);
    if (range != nullptr)
    {
        for (const RangeFrameChannel channel :
             {RangeFrameChannel::Range, RangeFrameChannel::Intensity, RangeFrameChannel::Confidence})
        {
            if (rangeFrameHasChannel(range->payload, channel))
            {
                state.availableRangeChannels.push_back(channel);
            }
        }
    }

    QHash<QString, Graphics2DPageState> backendPages;
    for (const Graphics2DPageState& page : m_imageBackend->pageStates())
    {
        backendPages.insert(QString::fromStdString(page.id), page);
    }
    QHash<QString, QString> entryTitles;
    for (const PageEntry& entry : slot->pages)
    {
        entryTitles.insert(entry.pageId, entry.title);
    }
    if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
    {
        for (const Graphics2DPageState& page : m_imageBackend->pageStates())
        {
            const QString pageId = QString::fromStdString(page.id);
            if (!entryTitles.contains(pageId))
            {
                continue;
            }
            Graphics2DPageState copy = page;
            copy.title = entryTitles.value(pageId).toStdString();
            state.pages.push_back(std::move(copy));
        }
    }
    else if (state.mode == GraphicsDisplayMode::Image2D)
    {
        for (const PageEntry& entry : slot->pages)
        {
            if (entry.anchorKind != DataTabAnchorKind::Image)
            {
                continue;
            }
            const auto backend = backendPages.constFind(entry.pageId);
            state.pages.push_back({entry.pageId.toStdString(), entry.title.toStdString(),
                backend != backendPages.cend() ? backend->range : false});
        }
    }
    else if (state.mode == GraphicsDisplayMode::Range2D)
    {
        for (const PageEntry& entry : slot->pages)
        {
            if (entry.anchorKind != DataTabAnchorKind::Range)
            {
                continue;
            }
            state.pages.push_back({entry.pageId.toStdString(), entry.title.toStdString(), true});
        }
    }

    if (front.anchorKind == DataTabAnchorKind::Image || front.anchorKind == DataTabAnchorKind::Range)
    {
        state.active2DSourceId = front.pageId.toStdString();
    }
    else
    {
        const QString imagePage = cohort[0].empty() ? QString() : pageIdOf(*slot, cohort[0]);
        const QString rangePage = cohort[1].empty() ? QString() : pageIdOf(*slot, cohort[1]);
        const QString activePage = !imagePage.isEmpty() ? imagePage
            : (!rangePage.isEmpty() ? rangePage
                : (state.pages.empty() ? QString() : QString::fromStdString(state.pages.front().id)));
        state.active2DSourceId = activePage.toStdString();
    }
    if ((state.mode == GraphicsDisplayMode::Image2D || state.mode == GraphicsDisplayMode::Range2D)
        && !state.active2DSourceId.empty())
    {
        if (const auto viewport = m_imageBackend->viewportStateForSource(
                QString::fromStdString(state.active2DSourceId)))
        {
            state.viewport2D = *viewport;
            state.zoomPercent = viewport->zoomPercent;
        }
    }
    if ((state.mode == GraphicsDisplayMode::Surface3D || state.mode == GraphicsDisplayMode::PointCloud3D)
        && front.saved3DCamera.has_value())
    {
        state.camera3D = front.saved3DCamera;
    }
    return state;
}

std::size_t GraphicsViewer::producerSlotOf(SourceSlot& slot)
{
    if (slot.producerSlot == static_cast<std::size_t>(-1))
        slot.producerSlot = resolveProducerSlot(slot.id.toStdString());
    return slot.producerSlot;
}

QString GraphicsViewer::pageIdOf(const SourceSlot& slot, QStringView resourceId) const
{
    for (const PageEntry& page : slot.pages)
        if (resourceId.compare(QUtf8StringView(page.resourceId.data(), static_cast<qsizetype>(page.resourceId.size()))) == 0)
            return page.pageId;
    return {};
}

QString GraphicsViewer::pageIdOf(const SourceSlot& slot, const std::string& resourceId) const
{
    for (const PageEntry& page : slot.pages)
        if (page.resourceId == resourceId) return page.pageId;
    return {};
}

QString GraphicsViewer::newPageId(const SourceSlot& slot)
{
    // Numeric slot plus a never-reused serial: no resource ID, source ID or shape is encoded.
    return QStringLiteral("page.%1.%2").arg(slot.binding.slot).arg(++m_sourceState.pageSerial);
}

QString GraphicsViewer::pageTitle(const SourceSlot& slot, const GraphicsFrame& root,
                                  const std::string& resourceId, const std::string& displayName) const
{
    // Labels are titles only; they never take part in identity.
    const QString name = QString::fromStdString(displayName.empty() ? resourceId : displayName);
    const bool singleResource = (root.images().size() + root.ranges().size()
        + root.pointClouds().size() + root.surfaces().size()) <= 1U;
    if (slot.dynamic)
    {
        return singleResource
            ? slot.title : slot.title + QStringLiteral(": ") + name;
    }
    if (slot.binding.slot == 0U)
    {
        if (!slot.title.isEmpty())
        {
            if (singleResource) return slot.title;
            return activeRegisteredSourceCount() > 0U
                ? slot.title + QStringLiteral(": ") + name : name;
        }
        return name;
    }
    if (isImageOnlyRoot(root)) return slot.title;
    return activeRegisteredSourceCount() > 1U
        ? slot.title + QStringLiteral(": ") + name : name;
}

bool GraphicsViewer::namedImagePage(const SourceSlot& slot) const noexcept
{
    return slot.binding.slot != 0U && slot.root != nullptr && isImageOnlyRoot(*slot.root);
}

void GraphicsViewer::seedTabState(PageEntry& entry, DataTabAnchorKind anchorKind) const
{
    entry.displayMode = anchorKind == DataTabAnchorKind::Image ? GraphicsDisplayMode::Image2D
        : anchorKind == DataTabAnchorKind::Range ? GraphicsDisplayMode::Range2D
        : anchorKind == DataTabAnchorKind::PointCloud ? GraphicsDisplayMode::PointCloud3D
        : GraphicsDisplayMode::Surface3D;
    entry.tabModePreference.reset();
    entry.activeChannel = RangeFrameChannel::Range;
    entry.visualOptions = m_displayOptions;
    entry.rangeDisplayOptions = rangeDisplayOptions();
    entry.surfaceAppearance = m_surfaceAppearance;
    entry.pointCloudAppearance = m_pointCloudAppearance;
}

void GraphicsViewer::copyTabVisualFields(GraphicsDisplayOptions& target, const GraphicsDisplayOptions& source)
{
    target.fitOnUpdate = source.fitOnUpdate;
    target.imageScalarAutoRange = source.imageScalarAutoRange;
    target.imageScalarMinimum = source.imageScalarMinimum;
    target.imageScalarMaximum = source.imageScalarMaximum;
    target.lengthDisplayUnit = source.lengthDisplayUnit;
    target.colorOptions = source.colorOptions;
    target.rainbowRangeMode = source.rainbowRangeMode;
    target.rainbowRangeFirstFrame = source.rainbowRangeFirstFrame;
    target.rainbowManualRanges = source.rainbowManualRanges;
}

GraphicsViewer::PageEntry* GraphicsViewer::findTabEntry(SourceSlot& slot, const QString& tabId) noexcept
{
    const auto found = std::find_if(slot.pages.begin(), slot.pages.end(),
                                    [&tabId](const PageEntry& entry) { return entry.pageId == tabId; });
    return found == slot.pages.end() ? nullptr : &*found;
}

const GraphicsViewer::PageEntry* GraphicsViewer::findTabEntry(const SourceSlot& slot, const QString& tabId) noexcept
{
    const auto found = std::find_if(slot.pages.begin(), slot.pages.end(),
                                    [&tabId](const PageEntry& entry) { return entry.pageId == tabId; });
    return found == slot.pages.end() ? nullptr : &*found;
}

const GraphicsViewer::PageEntry* GraphicsViewer::tabEntryFor(const QString& tabId) const
{
    if (tabId.isEmpty())
    {
        return nullptr;
    }
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        if (const PageEntry* entry = findTabEntry(slot, tabId); entry != nullptr)
        {
            return entry;
        }
    }
    return nullptr;
}

GraphicsViewer::PageEntry* GraphicsViewer::activeTabEntry()
{
    if (m_activeView.activeTabId.isEmpty() || m_activeView.activeSlot >= m_sourceState.sourceSlots.size()
        || !m_sourceState.sourceSlots[m_activeView.activeSlot].active)
    {
        return nullptr;
    }
    return findTabEntry(m_sourceState.sourceSlots[m_activeView.activeSlot], m_activeView.activeTabId);
}

const GraphicsViewer::PageEntry* GraphicsViewer::activeTabEntry() const
{
    if (m_activeView.activeTabId.isEmpty() || m_activeView.activeSlot >= m_sourceState.sourceSlots.size()
        || !m_sourceState.sourceSlots[m_activeView.activeSlot].active)
    {
        return nullptr;
    }
    return findTabEntry(m_sourceState.sourceSlots[m_activeView.activeSlot], m_activeView.activeTabId);
}

GraphicsLengthDisplayUnit GraphicsViewer::tabLengthDisplayUnit(const QString& tabId) const
{
    if (const PageEntry* entry = tabEntryFor(tabId); entry != nullptr && entry->presentationCustomized)
    {
        return entry->visualOptions.lengthDisplayUnit;
    }
    return m_displayOptions.lengthDisplayUnit;
}

std::uint64_t GraphicsViewer::allocateTargetFenceToken() noexcept
{
    GraphicsViewer* const owner = authoritativeOwner();
    return ++(owner != nullptr ? owner->m_targetFenceSerial : m_targetFenceSerial);
}

void GraphicsViewer::bumpActiveTabGeneration()
{
    if (PageEntry* entry = activeTabEntry(); entry != nullptr)
    {
        ++entry->tabGeneration;
        entry->targetFenceToken = allocateTargetFenceToken();
    }
}

void GraphicsViewer::syncActiveTabState(bool presentationCustomized)
{
    if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
    {
        // #854 F2b: Grid renders a temporary 2D target through host mirrors;
        // writing those mirrors back would overwrite the tab's saved Tabs
        // mode/preference/camera. Saved state is restored from the tab entry
        // when effective presentation leaves Grid.
        return;
    }
    if (m_activeView.activeTabId.isEmpty() || m_activeView.activeSlot >= m_sourceState.sourceSlots.size())
    {
        return;
    }
    SourceSlot& slot = m_sourceState.sourceSlots[m_activeView.activeSlot];
    PageEntry* entry = findTabEntry(slot, m_activeView.activeTabId);
    if (entry == nullptr)
    {
        return;
    }
    entry->displayMode = m_displayMode;
    entry->tabModePreference = m_displayModePreference;
    entry->activeChannel = m_activeChannel;
    copyTabVisualFields(entry->visualOptions, m_displayOptions);
    entry->rangeDisplayOptions = rangeDisplayOptions();
    entry->surfaceAppearance = m_surfaceAppearance;
    entry->pointCloudAppearance = m_pointCloudAppearance;
    if (presentationCustomized)
    {
        entry->presentationCustomized = true;
    }
}

void GraphicsViewer::saveActiveTabCameraState()
{
    if (m_activeView.activeTabId.isEmpty() || m_activeView.activeSlot >= m_sourceState.sourceSlots.size()
        || !isThreeDimensionalMode() || m_vtkBackend == nullptr)
    {
        return;
    }
    SourceSlot& slot = m_sourceState.sourceSlots[m_activeView.activeSlot];
    PageEntry* entry = findTabEntry(slot, m_activeView.activeTabId);
    if (entry == nullptr)
    {
        return;
    }
    if (const auto camera = m_vtkBackend->cameraState())
    {
        entry->saved3DCamera = camera;
    }
    entry->saved3DInitialView = m_vtkBackend->establishedView();
    entry->saved3DScreenProjection = m_vtkBackend->screenProjection();
}

void GraphicsViewer::loadTabState(PageEntry& entry)
{
    // Selecting another named image page while its scalar surface is shown is a
    // source retarget, not a mode switch: the host Surface3D mode and preference
    // carry over (baseline named-image-surface path).
    const bool scalarImageRetarget = entry.anchorKind == DataTabAnchorKind::Image
        && m_displayMode == GraphicsDisplayMode::Surface3D
        && resolveSurfaceDisplaySource() == SurfaceDisplaySource::ScalarImage;
    if (!scalarImageRetarget)
    {
        m_displayModePreference = entry.tabModePreference;
        if (m_displayMode != entry.displayMode)
        {
            m_tabModePendingPayload = true;
        }
        m_displayMode = entry.displayMode;
    }
    m_activeChannel = entry.activeChannel;
    if (entry.presentationCustomized)
    {
        copyTabVisualFields(m_displayOptions, entry.visualOptions);
        m_surfaceAppearance = entry.surfaceAppearance;
        m_pointCloudAppearance = entry.pointCloudAppearance;
    }
    else
    {
        // Never edited while active: follow the current host seed defaults.
        copyTabVisualFields(entry.visualOptions, m_displayOptions);
        entry.surfaceAppearance = m_surfaceAppearance;
        entry.pointCloudAppearance = m_pointCloudAppearance;
        entry.rangeDisplayOptions = rangeDisplayOptions();
    }
    m_pendingTabCameraRestore = entry.saved3DCamera;

    QString pageId = entry.pageId;
    if (entry.anchorKind == DataTabAnchorKind::PointCloud
        || entry.anchorKind == DataTabAnchorKind::Surface)
    {
        pageId.clear();
        if (!entry.rangeResourceId.empty())
        {
            pageId = pageIdOf(m_sourceState.sourceSlots[m_activeView.activeSlot], entry.rangeResourceId);
        }
        if (pageId.isEmpty() && !entry.imageResourceId.empty())
        {
            pageId = pageIdOf(m_sourceState.sourceSlots[m_activeView.activeSlot], entry.imageResourceId);
        }
    }
    if (!pageId.isEmpty())
    {
        const QPointer<GraphicsViewer> self(this);
        const RangeFrameChannel channel = entry.activeChannel;
        m_imageBackend->setDisplayOptions(m_displayOptions, pageId);
        if (!self)
        {
            return;
        }
        m_imageBackend->setRangeChannel(channel, pageId);
        if (!self)
        {
            return;
        }
    }
    applyRenderOptions();
}

void GraphicsViewer::switchActiveTab(SourceSlot& slot, const QString& tabId)
{
    Q_UNUSED(slot);
    syncActiveTabState();
    saveActiveTabCameraState();
    // Switching away settles only the outgoing tab's pending barrier targets.
    // Settlement may run callbacks that destroy this host (#844 F2 chain).
    const QPointer<GraphicsViewer> self(this);
    settleLiveBarrierTargetsForTab(m_activeView.activeTabId);
    if (!self)
    {
        return;
    }
    m_pendingTabCameraRestore.reset();
    m_tabModePendingPayload = false;
    m_activeView.activeTabId = tabId;
}

const GraphicsViewer::GridClaim* GraphicsViewer::claimForTab(const QString& tabId) const
{
    const auto found = m_gridClaimsByTab.find(tabId);
    return found == m_gridClaimsByTab.end() ? nullptr : &found->second;
}

QStringList GraphicsViewer::userOrderedAttachedTabIds() const
{
    QStringList ordered;
    const QSet<QString> attached = attachedTabIds();
    QSet<QString> placed;
    for (const QString& tabId : m_userTabOrder)
    {
        if (attached.contains(tabId) && !placed.contains(tabId))
        {
            ordered.push_back(tabId);
            placed.insert(tabId);
        }
    }
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        for (const PageEntry& entry : slot.pages)
        {
            if (!placed.contains(entry.pageId))
            {
                ordered.push_back(entry.pageId);
                placed.insert(entry.pageId);
            }
        }
    }
    return ordered;
}

std::vector<std::pair<const GraphicsViewer::SourceSlot*, const GraphicsViewer::PageEntry*>>
GraphicsViewer::userOrderedTabEntries() const
{
    std::vector<std::pair<const SourceSlot*, const PageEntry*>> materialized;
    QHash<QString, std::size_t> indexByTabId;
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        for (const PageEntry& entry : slot.pages)
        {
            indexByTabId.insert(entry.pageId, materialized.size());
            materialized.push_back({&slot, &entry});
        }
    }
    std::vector<std::pair<const SourceSlot*, const PageEntry*>> ordered;
    ordered.reserve(materialized.size());
    QSet<QString> placed;
    for (const QString& tabId : userOrderedAttachedTabIds())
    {
        const auto found = indexByTabId.constFind(tabId);
        if (found != indexByTabId.cend() && !placed.contains(tabId))
        {
            ordered.push_back(materialized.at(found.value()));
            placed.insert(tabId);
        }
    }
    return ordered;
}

void GraphicsViewer::applyAttachedTabReorder(const QStringList& tabIdsInOrder)
{
    const QSet<QString> attached = attachedTabIds();
    QStringList nextOrder;
    QSet<QString> placed;
    for (const QString& tabId : tabIdsInOrder)
    {
        if (attached.contains(tabId) && !placed.contains(tabId))
        {
            nextOrder.push_back(tabId);
            placed.insert(tabId);
        }
    }
    if (nextOrder == userOrderedAttachedTabIds())
    {
        return;
    }
    m_userTabOrder = nextOrder;
    const QPointer<GraphicsViewer> self(this);
    recomputeGridClaims();
    if (!self)
    {
        return;
    }
    syncAttachedTabStrip();
}

void GraphicsViewer::recomputeGridClaims()
{
    m_previousGridClaims = m_gridClaimsByTab;
    std::map<QString, GridClaim> claims;
    std::set<GridTargetKey> claimed;

    const auto claimTab = [&claims, &claimed](const QString& tabId, const GridTargetKey& target) {
        claims[tabId] = GridClaim{tabId, target};
        claimed.insert(target);
    };

    // #843: claim passes and the claims-in-strip-order list follow the
    // effective (user) strip order, so Grid cells follow a reordered strip.
    const auto orderedEntries = userOrderedTabEntries();
    // Pass 1: every attached Image/Range-anchored tab claims its own anchor.
    for (const auto& [slot, entry] : orderedEntries)
    {
        if (entry->anchorKind == DataTabAnchorKind::Image || entry->anchorKind == DataTabAnchorKind::Range)
        {
            claimTab(entry->pageId,
                     GridTargetKey{slot->binding, entry->anchorKind == DataTabAnchorKind::Range, entry->resourceId});
        }
    }
    // Pass 2: 3D-anchored tabs in stable strip order claim at most one unclaimed
    // cohort 2D target, Image2D before Range2D. Genuinely 3D-only tabs (no Image
    // or Range in their resolved cohort) are always excluded (D-854-4).
    for (const auto& [slot, entry] : orderedEntries)
    {
        if (entry->anchorKind == DataTabAnchorKind::Image || entry->anchorKind == DataTabAnchorKind::Range)
        {
            continue;
        }
        const std::array<std::string, 4> cohort = resolveTabCohort(*slot, *entry);
        const std::array<GridTargetKey, 2> candidates{
            GridTargetKey{slot->binding, false, cohort[0]},
            GridTargetKey{slot->binding, true, cohort[1]}};
        for (const GridTargetKey& candidate : candidates)
        {
            if (candidate.resourceId.empty() || claimed.count(candidate) != 0)
            {
                continue;
            }
            claimTab(entry->pageId, candidate);
            break;
        }
    }

    std::vector<GridClaim> ordered;
    ordered.reserve(claims.size());
    for (const auto& [slot, entry] : orderedEntries)
    {
        (void)slot;
        const auto found = claims.find(entry->pageId);
        if (found != claims.end())
        {
            ordered.push_back(found->second);
        }
    }
    const bool stripOrderChanged = ordered.size() != m_gridClaimsInStripOrder.size()
        || std::any_of(ordered.begin(), ordered.end(), [this, &ordered](const GridClaim& item) {
               const auto position = std::find_if(m_gridClaimsInStripOrder.begin(),
                   m_gridClaimsInStripOrder.end(),
                   [&item](const GridClaim& previous) { return previous.tabId == item.tabId; });
               return position == m_gridClaimsInStripOrder.end()
                   || !(position->target == item.target)
                   || (position - m_gridClaimsInStripOrder.begin())
                       != (&item - ordered.data());
           });
    m_gridClaimsChanged = stripOrderChanged || claims.size() != m_gridClaimsByTab.size()
        || std::any_of(claims.begin(), claims.end(), [this](const auto& item) {
               const auto previous = m_gridClaimsByTab.find(item.first);
               return previous == m_gridClaimsByTab.end() || !(previous->second.target == item.second.target);
           });
    m_gridClaimsByTab = std::move(claims);
    m_gridClaimsInStripOrder = std::move(ordered);
    m_gridEligibleCount = static_cast<int>(m_gridClaimsByTab.size());
}

void GraphicsViewer::syncAttachedTabStrip()
{
    ++m_tabStripSyncCount;
    // Strip order is the effective user order (#843): tabs the user pinned by
    // reordering first, then the rest in materialization order. The stored
    // order is pruned to attached tabs here so detached/closed/withdrawn tabs
    // never linger (a later Attach Back appends at the end instead).
    const QStringList orderedTabIds = userOrderedAttachedTabIds();
    {
        const QSet<QString> attached(orderedTabIds.begin(), orderedTabIds.end());
        QStringList pruned;
        pruned.reserve(m_userTabOrder.size());
        for (const QString& tabId : m_userTabOrder)
        {
            if (attached.contains(tabId) && !pruned.contains(tabId))
            {
                pruned.push_back(tabId);
            }
        }
        m_userTabOrder = pruned;
    }
    QHash<QString, QString> titleByTabId;
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        for (const PageEntry& entry : slot.pages)
        {
            titleByTabId.insert(entry.pageId, entry.title);
        }
    }
    QVector<MultiSourceImageBackend::AttachedTab> tabs;
    tabs.reserve(orderedTabIds.size());
    for (const QString& tabId : orderedTabIds)
    {
        tabs.push_back({tabId, titleByTabId.value(tabId)});
    }
    // #844: per-tab Detach/Close buttons exist only on an opted-in originating
    // viewer in Tabs mode with a visible strip's worth of tabs; the backend
    // rechecks its own layout/suppression state before creating any button.
    const bool tabActionsEnabled = !isDetachedHost() && m_detachedViewPlacement != nullptr
        && m_effectiveSourceLayout == GraphicsSourceLayout::Tabs && !m_viewportOnly
        && attachedTabCount() >= 2;
    // Backend setters may run callbacks that destroy this viewer (#844 F2 chain);
    // recheck liveness between them instead of touching the backend again.
    const QPointer<GraphicsViewer> self(this);
    const QPointer<MultiSourceImageBackend> backendGuard(m_imageBackend);
    const QString activeTabId = m_activeView.activeTabId;
    m_imageBackend->setAttachedTabActionsEnabled(tabActionsEnabled);
    if (!self || !backendGuard)
    {
        return;
    }
    m_imageBackend->setAttachedTabs(tabs, activeTabId);
    if (!self || !backendGuard)
    {
        return;
    }
    QStringList cells;
    cells.reserve(static_cast<qsizetype>(m_gridClaimsInStripOrder.size()));
    for (const GridClaim& claim : m_gridClaimsInStripOrder)
    {
        cells.push_back(claim.tabId);
    }
    m_imageBackend->setGridCells(cells);
}

void GraphicsViewer::updateEffectiveSourceLayout()
{
    if (m_sourceLayoutPreference != GraphicsSourceLayout::Grid || m_gridEligibleCount < 2
        || m_gridSelectionIncompatible)
    {
        m_effectiveSourceLayout = GraphicsSourceLayout::Tabs;
        return;
    }
    m_effectiveSourceLayout = GraphicsSourceLayout::Grid;
}

void GraphicsViewer::syncEffectiveLayoutToBackend()
{
    if (m_imageBackend->sourceLayout() != m_effectiveSourceLayout)
    {
        m_imageBackend->setEffectiveLayout(m_effectiveSourceLayout);
    }
    else
    {
        m_imageBackend->syncSourceControlsVisibility();
    }
}

bool GraphicsViewer::gridSelectionCompatible() const
{
    const auto claim = claimForTab(m_activeView.activeTabId);
    if (claim == nullptr || m_activeView.activeTabId.isEmpty()
        || m_activeView.activeSlot >= m_sourceState.sourceSlots.size())
    {
        return false;
    }
    const SourceSlot& slot = m_sourceState.sourceSlots[m_activeView.activeSlot];
    return claim->target.binding == slot.binding
        && m_activeView.activeFrameResourceId == QString::fromStdString(claim->target.resourceId)
        && m_displayMode == claim->mode();
}

void GraphicsViewer::lightActivateGridClaim(const GridClaim& claim)
{
    const QPointer<GraphicsViewer> self(this);
    // Snapshot the claim first: projection sync runs backend callbacks that may
    // recompute (and replace) the claim map the reference points into.
    const QString tabId = claim.tabId;
    const GraphicsSourceBinding binding = claim.target.binding;
    const QString resourceId = QString::fromStdString(claim.target.resourceId);
    const GraphicsDisplayMode mode = claim.mode();
    m_activeView.activeTabId = tabId;
    m_activeView.activeSlot = binding.slot;
    if (SourceSlot* slot = slotFor(binding); slot != nullptr)
    {
        syncActiveViewProjection(*slot, resourceId);
    }
    if (!self)
    {
        return;
    }
    if (PageEntry* entry = slotFor(binding) != nullptr
            ? findTabEntry(*slotFor(binding), tabId)
            : nullptr)
    {
        m_activeChannel = entry->activeChannel;
    }
    // Host mirrors follow the claimed 2D target; the tab entry (saved Tabs
    // mode, preference, camera) is deliberately left untouched.
    m_displayMode = mode;
    m_pendingTabCameraRestore.reset();
    m_tabModePendingPayload = false;
}

void GraphicsViewer::restoreActiveTabSavedPresentation()
{
    if (m_activeView.activeTabId.isEmpty() || m_activeView.activeSlot >= m_sourceState.sourceSlots.size())
    {
        return;
    }
    SourceSlot& slot = m_sourceState.sourceSlots[m_activeView.activeSlot];
    PageEntry* entry = findTabEntry(slot, m_activeView.activeTabId);
    if (entry == nullptr)
    {
        return;
    }
    m_displayModePreference = entry->tabModePreference;
    m_displayMode = entry->displayMode;
    m_activeChannel = entry->activeChannel;
    if (entry->presentationCustomized)
    {
        copyTabVisualFields(m_displayOptions, entry->visualOptions);
        m_surfaceAppearance = entry->surfaceAppearance;
        m_pointCloudAppearance = entry->pointCloudAppearance;
    }
    m_pendingTabCameraRestore = entry->saved3DCamera;
    applyRenderOptions();
}

void GraphicsViewer::applySourceLayoutPreference(const GraphicsSourceLayout layout)
{
    const bool wasGrid = m_effectiveSourceLayout == GraphicsSourceLayout::Grid;
    // #844: activation, strip sync and backend layout/selection run callbacks that
    // may destroy this viewer; recheck liveness after each.
    const QPointer<GraphicsViewer> self(this);
    beginDisplayUpdate();
    const auto update = qScopeGuard([self] { if (self) self->endDisplayUpdate(); });
    m_sourceLayoutPreference = layout;
    if (layout == GraphicsSourceLayout::Grid)
    {
        if (m_gridEligibleCount >= 2)
        {
            if (gridSelectionCompatible())
            {
                m_gridSelectionIncompatible = false;
            }
            else if (const auto claim = claimForTab(m_activeView.activeTabId))
            {
                // Explicit Grid picks the active participating tab's assigned
                // 2D target without overwriting its saved Tabs state.
                syncActiveTabState();
                saveActiveTabCameraState();
                m_gridSelectionIncompatible = false;
                updateEffectiveSourceLayout();
                lightActivateGridClaim(*claim);
                if (!self) return;
            }
            else if (!m_gridClaimsInStripOrder.empty())
            {
                syncActiveTabState();
                saveActiveTabCameraState();
                m_gridSelectionIncompatible = false;
                updateEffectiveSourceLayout();
                const GridClaim first = m_gridClaimsInStripOrder.front();
                lightActivateGridClaim(first);
                if (!self) return;
            }
            else
            {
                m_gridSelectionIncompatible = false;
            }
        }
    }
    else
    {
        m_gridSelectionIncompatible = false;
    }
    updateEffectiveSourceLayout();
    syncAttachedTabStrip();
    if (!self) return;
    syncEffectiveLayoutToBackend();
    if (!self) return;
    if (wasGrid && m_effectiveSourceLayout != GraphicsSourceLayout::Grid)
    {
        restoreActiveTabSavedPresentation();
        if (!self) return;
    }
    if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid
        && m_activeView.activeSlot < m_sourceState.sourceSlots.size())
    {
        m_imageBackend->setActiveSource(m_activeView.activeTabId);
        if (!self) return;
    }
    requestDisplayRefresh(true, true);
}

void GraphicsViewer::activateLogicalTab(const QString& tabId)
{
    SourceSlot* foundSlot = nullptr;
    PageEntry* foundEntry = nullptr;
    for (SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        if (PageEntry* entry = findTabEntry(slot, tabId); entry != nullptr)
        {
            foundSlot = &slot;
            foundEntry = entry;
            break;
        }
    }
    if (foundSlot == nullptr || foundEntry == nullptr)
    {
        return;
    }
    // #844: activation, backend selection and the Selection emission run callbacks
    // that may destroy this viewer or replace its topology: recheck liveness after
    // each and re-resolve the slot by binding (never keep foundSlot/foundEntry).
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = foundSlot->binding;
    beginDisplayUpdate();
    const auto update = qScopeGuard([self] { if (self) self->endDisplayUpdate(); });

    if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
    {
        if (const auto claim = claimForTab(tabId))
        {
            const bool selectionChanged = m_activeView.activeTabId != tabId;
            lightActivateGridClaim(*claim);
            if (!self) return;
            m_imageBackend->setActiveSource(tabId);
            if (!self) return;
            if (selectionChanged && m_activeView.activeSlot < m_sourceState.sourceSlots.size())
            {
                const SourceSlot& activeSlot = m_sourceState.sourceSlots[m_activeView.activeSlot];
                if (activeSlot.root != nullptr)
                {
                    GraphicsPrimaryCommit commit;
                    commit.change = GraphicsPrimaryChange::Selection;
                    commit.snapshot = GraphicsSourceSnapshot{{activeSlot.binding, activeSlot.revision}, activeSlot.descriptor, activeSlot.root};
                    emit primaryFrameCommitted(std::move(commit));
                    if (!self) return;
                }
            }
            syncAttachedTabStrip();
            if (!self) return;
            requestDisplayRefresh(false, true);
        }
        return;
    }

    const GraphicsDisplayMode savedMode = foundEntry->displayMode;
    const QString resourceId = QString::fromStdString(foundEntry->resourceId);
    const bool rootChanged = !m_activeView.hasActiveSource || m_activeView.activeSlot != foundSlot->binding.slot;
    const bool sameSelection = m_activeView.activeTabId == tabId && !rootChanged;
    if (m_sourceLayoutPreference == GraphicsSourceLayout::Grid)
    {
        // A strip click restores the tab's saved representation; effective
        // Grid resumes only when that saved mode is the tab's assigned 2D target.
        const auto claim = claimForTab(tabId);
        m_gridSelectionIncompatible = !(claim != nullptr && claim->mode() == savedMode);
        updateEffectiveSourceLayout();
        syncEffectiveLayoutToBackend();
        if (!self) return;
        foundSlot = slotFor(binding);
        if (foundSlot == nullptr) return;
    }
    activateSlotResource(*foundSlot, resourceId);
    if (!self) return;
    if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
    {
        // The saved mode matched the claim, but host mirrors must present the
        // temporary Grid target instead of the tab's saved Tabs mode.
        if (const auto claim = claimForTab(tabId))
        {
            lightActivateGridClaim(*claim);
        }
    }
    else
    {
        reconcileDisplayState();
    }
    if (!self) return;
    const SourceSlot* const current = slotFor(binding);
    if (!sameSelection && current != nullptr && current->root != nullptr)
    {
        GraphicsPrimaryCommit commit;
        commit.change = GraphicsPrimaryChange::Selection;
        commit.snapshot = GraphicsSourceSnapshot{{current->binding, current->revision}, current->descriptor, current->root};
        emit primaryFrameCommitted(std::move(commit));
        if (!self) return;
    }
    syncAttachedTabStrip();
}

void GraphicsViewer::evaluateGridAfterTopology()
{
    const QPointer<GraphicsViewer> self(this);
    const bool wasGrid = m_effectiveSourceLayout == GraphicsSourceLayout::Grid;
    if (wasGrid && m_sourceLayoutPreference == GraphicsSourceLayout::Grid && m_gridEligibleCount >= 2
        && !m_activeView.activeTabId.isEmpty())
    {
        const auto previous = m_previousGridClaims.find(m_activeView.activeTabId);
        if (previous != m_previousGridClaims.end() && claimForTab(m_activeView.activeTabId) == nullptr)
        {
            // The active tab lost its temporary Grid cell to a topology change:
            // move selection and chrome to the claiming cell (or the first cell
            // in strip order) without mutating the displaced tab's saved state.
            const GridClaim* target = nullptr;
            for (const GridClaim& candidate : m_gridClaimsInStripOrder)
            {
                if (candidate.target == previous->second.target)
                {
                    target = &candidate;
                    break;
                }
            }
            if (target == nullptr && !m_gridClaimsInStripOrder.empty())
            {
                target = &m_gridClaimsInStripOrder.front();
            }
            if (target != nullptr)
            {
                m_gridSelectionIncompatible = false;
                lightActivateGridClaim(*target);
                if (!self)
                {
                    return;
                }
            }
        }
    }
    if (!wasGrid && m_sourceLayoutPreference == GraphicsSourceLayout::Grid && m_gridEligibleCount >= 2
        && !m_gridSelectionIncompatible && !gridSelectionCompatible())
    {
        // Eligibility returning alone does not re-enter Grid: the currently
        // selected representation must match its assigned Grid target.
        m_gridSelectionIncompatible = true;
    }
    updateEffectiveSourceLayout();
    if (m_gridClaimsChanged)
    {
        m_gridClaimsChanged = false;
        syncAttachedTabStrip();
        if (!self)
        {
            return;
        }
    }
    syncEffectiveLayoutToBackend();
    if (!self)
    {
        return;
    }
    if (wasGrid && m_effectiveSourceLayout != GraphicsSourceLayout::Grid && !m_gridSelectionIncompatible)
    {
        // Eligibility-loss fallback to Tabs: restore the active tab's saved
        // Tabs presentation (mode/channel/camera) that Grid temporarily hid.
        restoreActiveTabSavedPresentation();
    }
}

std::array<std::string, 4> GraphicsViewer::resolveTabCohort(const SourceSlot& slot, const PageEntry& tab) const
{
    std::array<std::string, 4> cohort;
    if (slot.root == nullptr)
    {
        return cohort;
    }
    const GraphicsFrame& root = *slot.root;
    const auto findById = [&tab](const auto& resources)
        -> const typename std::decay_t<decltype(resources)>::value_type*
    {
        const auto it = std::find_if(resources.begin(), resources.end(),
                                     [&tab](const auto& resource) { return resource.descriptor.id == tab.resourceId; });
        return it == resources.end() ? nullptr : &*it;
    };
    const GraphicsImageResource* image = nullptr;
    const GraphicsRangeResource* range = nullptr;
    const GraphicsPointCloudResource* cloud = nullptr;
    const GraphicsSurfaceResource* surface = nullptr;
    std::string_view groupId;
    const auto inheritGroup = [&groupId](const auto* resource)
    {
        if (resource != nullptr && groupId.empty())
        {
            groupId = resource->descriptor.groupId;
        }
    };
    switch (tab.anchorKind)
    {
    case DataTabAnchorKind::Image:
        image = findById(root.images());
        inheritGroup(image);
        if (image != nullptr && !image->descriptor.registeredResourceId.empty())
        {
            const auto target = std::find_if(root.ranges().begin(), root.ranges().end(),
                [&image](const auto& resource) { return resource.descriptor.id == image->descriptor.registeredResourceId; });
            if (target != root.ranges().end())
            {
                range = &*target;
                inheritGroup(range);
            }
        }
        break;
    case DataTabAnchorKind::Range:
        range = findById(root.ranges());
        inheritGroup(range);
        if (range != nullptr)
        {
            const auto registered = std::find_if(root.images().begin(), root.images().end(),
                [&range](const auto& resource) { return resource.descriptor.registeredResourceId == range->descriptor.id; });
            if (registered != root.images().end())
            {
                image = &*registered;
                inheritGroup(image);
            }
        }
        break;
    case DataTabAnchorKind::PointCloud:
        cloud = findById(root.pointClouds());
        inheritGroup(cloud);
        break;
    case DataTabAnchorKind::Surface:
        surface = findById(root.surfaces());
        inheritGroup(surface);
        break;
    }
    const auto representative = [&slot, &groupId](DataTabAnchorKind kind) -> const std::string*
    {
        if (groupId.empty())
        {
            return nullptr;
        }
        for (const auto& [key, rep] : slot.cohortRepresentatives)
        {
            if (std::string_view(key.first) == groupId && key.second == static_cast<int>(kind))
            {
                return &rep;
            }
        }
        return nullptr;
    };
    const auto chooseGroup = [&groupId](const auto& resources)
        -> const typename std::decay_t<decltype(resources)>::value_type*
    {
        if (groupId.empty())
        {
            return nullptr;
        }
        const auto it = std::find_if(resources.begin(), resources.end(),
                                     [&groupId](const auto& resource) { return std::string_view(resource.descriptor.groupId) == groupId; });
        return it == resources.end() ? nullptr : &*it;
    };
    if (cloud == nullptr && tab.anchorKind != DataTabAnchorKind::PointCloud)
    {
        if (const std::string* rep = representative(DataTabAnchorKind::PointCloud))
        {
            const auto it = std::find_if(root.pointClouds().begin(), root.pointClouds().end(),
                                         [&rep](const auto& resource) { return resource.descriptor.id == *rep; });
            cloud = it == root.pointClouds().end() ? nullptr : &*it;
        }
    }
    if (surface == nullptr && tab.anchorKind != DataTabAnchorKind::Surface)
    {
        if (const std::string* rep = representative(DataTabAnchorKind::Surface))
        {
            const auto it = std::find_if(root.surfaces().begin(), root.surfaces().end(),
                                         [&rep](const auto& resource) { return resource.descriptor.id == *rep; });
            surface = it == root.surfaces().end() ? nullptr : &*it;
        }
    }
    if (image == nullptr) image = chooseGroup(root.images());
    if (range == nullptr) range = chooseGroup(root.ranges());
    if (cloud == nullptr) cloud = chooseGroup(root.pointClouds());
    if (surface == nullptr) surface = chooseGroup(root.surfaces());
    if (image != nullptr) cohort[0] = image->descriptor.id;
    if (range != nullptr) cohort[1] = range->descriptor.id;
    if (cloud != nullptr) cohort[2] = cloud->descriptor.id;
    if (surface != nullptr) cohort[3] = surface->descriptor.id;
    return cohort;
}

std::pair<QString, QString> GraphicsViewer::resolveTabForResource(const SourceSlot& slot,
                                                                  const QString& resourceId) const
{
    if (slot.root == nullptr || resourceId.isEmpty())
    {
        return {QString(), resourceId};
    }
    const auto sameId = [&resourceId](const std::string& candidateId) {
        return QStringView(resourceId).compare(QUtf8StringView(candidateId.data(), candidateId.size())) == 0;
    };
    for (const PageEntry& tab : slot.pages)
    {
        if (sameId(tab.resourceId))
        {
            return {tab.pageId, resourceId};
        }
    }
    int repKind = -1;
    for (const auto& [key, repId] : slot.cohortRepresentatives)
    {
        if (sameId(repId))
        {
            repKind = key.second;
            break;
        }
    }
    if (repKind < 0)
    {
        return {QString(), resourceId};
    }
    const auto binds = [this, &slot, &sameId](const PageEntry& tab)
    {
        const std::array<std::string, 4> cohort = resolveTabCohort(slot, tab);
        return std::any_of(cohort.begin(), cohort.end(), sameId);
    };
    if (slot.binding.slot == m_activeView.activeSlot && !m_activeView.activeTabId.isEmpty())
    {
        if (const PageEntry* active = findTabEntry(slot, m_activeView.activeTabId))
        {
            if (binds(*active))
            {
                return {active->pageId, resourceId};
            }
        }
    }
    for (const DataTabAnchorKind preferred : {DataTabAnchorKind::Range, DataTabAnchorKind::Image})
    {
        for (const PageEntry& tab : slot.pages)
        {
            if (tab.anchorKind == preferred && binds(tab))
            {
                return {tab.pageId, resourceId};
            }
        }
    }
    for (const PageEntry& tab : slot.pages)
    {
        if (binds(tab))
        {
            return {tab.pageId, resourceId};
        }
    }
    return {QString(), resourceId};
}

bool GraphicsViewer::retireClosedIndependentTab(const QString& tabId)
{
    if (tabId.isEmpty())
    {
        return false;
    }
    if (isDetachedHost())
    {
        return retireDetachedClosedTab(tabId);
    }
    SourceSlot* foundSlot = nullptr;
    PageEntry* foundEntry = nullptr;
    for (SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        if (PageEntry* entry = findTabEntry(slot, tabId); entry != nullptr)
        {
            foundSlot = &slot;
            foundEntry = entry;
            break;
        }
    }
    if (foundSlot == nullptr || foundEntry == nullptr)
    {
        return false;
    }

    // Phase A (#844 close, #847 two-phase retirement contract): snapshot the
    // close identity and commit the close — page erase, admission fence,
    // pageKey removal, removed-page record, Live invalidation and active-tab
    // clear — with zero external callbacks. `foundSlot`/`foundEntry` are
    // never touched again after this phase: phase B completions may destroy
    // this host or replace the topology, so every later step re-resolves by
    // `binding` and rechecks `self` at each boundary.
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = foundSlot->binding;
    const DataTabAnchorKind kind = foundEntry->anchorKind;
    const std::string resourceId = foundEntry->resourceId;
    const bool wasActive = m_activeView.hasActiveSource
        && m_activeView.activeSlot == binding.slot && m_activeView.activeTabId == tabId;
    const auto position = std::find_if(foundSlot->pages.begin(), foundSlot->pages.end(),
                                       [&tabId](const PageEntry& candidate) { return candidate.pageId == tabId; });
    if (position != foundSlot->pages.end())
    {
        foundSlot->pages.erase(position);
    }
    foundSlot->closedIndependentRoles[{static_cast<int>(kind), resourceId}]
        = m_presentationScheduler->latestAdmissionSequence();
    m_sourceState.pageKeys.remove(tabId);
    m_sourceState.removedPages.push_back(tabId);
    if (wasActive)
    {
        m_activeView.activeTabId.clear();
        m_pendingTabCameraRestore.reset();
    }
    invalidateLiveSource(tabId);
    if (!self)
    {
        return true;
    }

    // Phase B: guarded settlement. The tab is already retired above, so a
    // destroyed host simply reports success without touching dead state.
    settleLiveBarrierTargetsForTab(tabId);
    if (!self)
    {
        return true;
    }
    withdrawSourcePage(tabId);
    if (!self)
    {
        return true;
    }
    // Re-resolve by binding: a completion may have replaced or cleared the
    // topology, in which case selection/Grid/strip repair belongs to the
    // replacement path and the stale slot must not be touched.
    SourceSlot* const currentSlot = slotFor(binding);
    if (currentSlot == nullptr)
    {
        return true;
    }
    bool selectionChanged = false;
    bool selectionCleared = false;
    if (wasActive && m_activeView.activeTabId.isEmpty())
    {
        if (!currentSlot->pages.empty())
        {
            activateSlotResource(*currentSlot, QString::fromStdString(currentSlot->pages.front().resourceId));
            selectionChanged = m_activeView.hasActiveSource;
        }
        else if (activateFirstRemainingTab())
        {
            selectionChanged = m_activeView.hasActiveSource;
        }
        else
        {
            clearActiveViewProjection();
            selectionCleared = true;
        }
        if (!self)
        {
            return true;
        }
        if (selectionChanged || selectionCleared)
        {
            GraphicsPrimaryCommit commit;
            if (selectionChanged && m_activeView.hasActiveSource
                && m_activeView.activeSlot < m_sourceState.sourceSlots.size()
                && m_sourceState.sourceSlots[m_activeView.activeSlot].active
                && m_sourceState.sourceSlots[m_activeView.activeSlot].root != nullptr)
            {
                const SourceSlot& active = m_sourceState.sourceSlots[m_activeView.activeSlot];
                commit.change = GraphicsPrimaryChange::Selection;
                commit.snapshot = GraphicsSourceSnapshot{
                    {active.binding, active.revision}, active.descriptor, active.root};
            }
            else
            {
                commit.change = GraphicsPrimaryChange::Cleared;
            }
            emit primaryFrameCommitted(std::move(commit));
            if (!self)
            {
                return true;
            }
        }
    }
    recomputeGridClaims();
    if (!self)
    {
        return true;
    }
    evaluateGridAfterTopology();
    if (!self)
    {
        return true;
    }
    syncAttachedTabStrip();
    if (!self)
    {
        return true;
    }
    if (SourceSlot* const closedSlot = slotFor(binding); closedSlot != nullptr
        && closedSlot->pages.empty() && !hasDetachedTabsForSlot(*closedSlot))
    {
        emit sourceViewsClosed(binding);
    }
    return true;
}

GraphicsViewer* GraphicsViewer::authoritativeOwner() noexcept
{
    return m_authoritativeOwner != nullptr ? m_authoritativeOwner.data() : this;
}

const GraphicsViewer* GraphicsViewer::authoritativeOwner() const noexcept
{
    return m_authoritativeOwner != nullptr ? m_authoritativeOwner.data() : this;
}

AnalysisResultStore& GraphicsViewer::analysisStore() noexcept
{
    GraphicsViewer* const owner = authoritativeOwner();
    return owner != nullptr ? owner->m_analysisResultStore : m_analysisResultStore;
}

const AnalysisResultStore& GraphicsViewer::analysisStore() const noexcept
{
    const GraphicsViewer* const owner = authoritativeOwner();
    return owner != nullptr ? owner->m_analysisResultStore : m_analysisResultStore;
}

int GraphicsViewer::attachedTabCount() const noexcept
{
    int count = 0;
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        count += static_cast<int>(slot.pages.size());
    }
    return count;
}

QSet<QString> GraphicsViewer::attachedTabIds() const
{
    QSet<QString> ids;
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        for (const PageEntry& entry : slot.pages)
        {
            ids.insert(entry.pageId);
        }
    }
    return ids;
}

GraphicsViewer* GraphicsViewer::hostForTab(const QString& tabId) noexcept
{
    if (tabId.isEmpty())
    {
        return nullptr;
    }
    if (tabEntryFor(tabId) != nullptr)
    {
        return this;
    }
    if (isDetachedHost())
    {
        return nullptr;
    }
    const auto found = m_detachedTabHosts.constFind(tabId);
    return found == m_detachedTabHosts.cend() ? nullptr : found.value().data();
}

const GraphicsViewer* GraphicsViewer::hostForTab(const QString& tabId) const noexcept
{
    return const_cast<GraphicsViewer*>(this)->hostForTab(tabId);
}

bool GraphicsViewer::hasDetachedTabsForSlot(const SourceSlot& slot) const noexcept
{
    if (isDetachedHost())
    {
        return false;
    }
    for (const auto& [tabId, record] : m_detachedTabBindings.asKeyValueRange())
    {
        Q_UNUSED(tabId);
        if (record.binding == slot.binding)
        {
            return true;
        }
    }
    return false;
}

void GraphicsViewer::registerDetachedHost(GraphicsViewer* const host)
{
    if (host == nullptr || host == this)
    {
        return;
    }
    const auto found = std::find_if(m_detachedHosts.begin(), m_detachedHosts.end(),
                                    [host](const QPointer<GraphicsViewer>& candidate) { return candidate.data() == host; });
    if (found == m_detachedHosts.end())
    {
        m_detachedHosts.push_back(host);
    }
}

void GraphicsViewer::unregisterDetachedHost(GraphicsViewer* const host) noexcept
{
    if (host == nullptr)
    {
        return;
    }
    m_detachedHosts.erase(std::remove_if(m_detachedHosts.begin(), m_detachedHosts.end(),
                                         [host](const QPointer<GraphicsViewer>& candidate) {
                                             return candidate.isNull() || candidate.data() == host;
                                         }),
                          m_detachedHosts.end());
    for (auto it = m_detachedTabHosts.begin(); it != m_detachedTabHosts.end();)
    {
        if (it.value().isNull() || it.value().data() == host)
        {
            m_detachedTabBindings.remove(it.key());
            it = m_detachedTabHosts.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

QVector<GraphicsViewer*> GraphicsViewer::liveParticipantHosts() noexcept
{
    QVector<GraphicsViewer*> hosts;
    hosts.reserve(1 + m_detachedHosts.size());
    hosts.push_back(this);
    if (!isDetachedHost())
    {
        for (const QPointer<GraphicsViewer>& host : std::as_const(m_detachedHosts))
        {
            if (host != nullptr && host.data() != this)
            {
                hosts.push_back(host.data());
            }
        }
    }
    return hosts;
}

GraphicsViewer::LiveAnalysisBinding* GraphicsViewer::findLiveBinding(const QUuid& bindingId,
                                                                     GraphicsViewer** const owningHost) noexcept
{
    for (GraphicsViewer* const host : liveParticipantHosts())
    {
        for (LiveAnalysisBinding& binding : host->m_liveAnalysisBindings)
        {
            if (binding.bindingId == bindingId)
            {
                if (owningHost != nullptr)
                {
                    *owningHost = host;
                }
                return &binding;
            }
        }
    }
    if (owningHost != nullptr)
    {
        *owningHost = nullptr;
    }
    return nullptr;
}

bool GraphicsViewer::resultOwnedByAttachedTab(const AnalysisResultPtr& result) const
{
    if (result == nullptr)
    {
        return false;
    }
    const QSet<QString> attached = attachedTabIds();
    const QString sourceId = AnalysisSourceResolver::canonicalSourceId(result->source.sourceId);
    if (attached.contains(sourceId))
    {
        return true;
    }
    return attached.contains(AnalysisSourceResolver::canonicalSourceId(result->region.sourceId));
}

void GraphicsViewer::flushLiveAnalysisAcrossHosts()
{
    flushLiveAnalysis();
    if (isDetachedHost())
    {
        return;
    }
    // Copy the host list first: a flush can reenter presentation on a detached host.
    const QVector<QPointer<GraphicsViewer>> hosts = m_detachedHosts;
    for (const QPointer<GraphicsViewer>& host : hosts)
    {
        if (host != nullptr)
        {
            host->flushLiveAnalysis();
        }
    }
}

void GraphicsViewer::refreshLiveAnalysisAvailabilityAcrossHosts()
{
    refreshLiveAnalysisAvailability();
    if (isDetachedHost())
    {
        return;
    }
    const QVector<QPointer<GraphicsViewer>> hosts = m_detachedHosts;
    for (const QPointer<GraphicsViewer>& host : hosts)
    {
        if (host != nullptr)
        {
            host->refreshLiveAnalysisAvailability();
        }
    }
}

void GraphicsViewer::settleLiveBarrierTargetsForHost(GraphicsViewer* const host,
                                                     const bool immediateResumeOnEmpty)
{
    if (!m_livePresentationWork || !m_livePresentationWork->barrier || host == nullptr)
    {
        return;
    }
    const auto barrier = m_livePresentationWork->barrier;
    const std::uint64_t serial = m_livePresentationWork->serial;
    std::vector<LiveBarrierKey> affected;
    for (const LiveBarrierKey& key : barrier->pending)
    {
        if (host->hostForTab(key.tabId) == host)
        {
            affected.push_back(key);
        }
    }
    for (const LiveBarrierKey& key : affected)
    {
        barrier->pending.erase(key);
    }
    if (affected.empty())
    {
        return;
    }
    if (immediateResumeOnEmpty && barrier->registrationComplete && barrier->pending.empty()
        && !barrier->settled && m_livePresentationWork && m_livePresentationWork->serial == serial)
    {
        barrier->settled = true;
        finishLivePresentation(true);
        return;
    }
    maybeResumeLiveBarrier(barrier, serial);
}

void GraphicsViewer::cancelDerivedBuildForTab(const QString& tabId)
{
    const bool pendingMatches = m_pendingDerivedBuild.has_value() && m_pendingDerivedBuild->tabId == tabId;
    const bool runningActiveTab = m_activeView.activeTabId == tabId && isThreeDimensionalMode()
        && derivedBuildInFlight();
    if (pendingMatches || runningActiveTab)
    {
        cancelDerivedBuild();
    }
}

void GraphicsViewer::restoreLivePlotResultIds(const QString& tabId)
{
    const QVector<AnalysisResultPtr> stored = analysisStore().results();
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        if (AnalysisSourceResolver::canonicalSourceId(binding.sourceId) != tabId
            || binding.statisticsRow >= 0 || binding.plot == nullptr)
        {
            continue;
        }
        const AnalysisResultPtr* match = nullptr;
        for (const AnalysisResultPtr& candidate : stored)
        {
            if (candidate != nullptr
                && AnalysisSourceResolver::canonicalSourceId(candidate->source.sourceId) == tabId
                && candidate->request.mode == binding.request.mode
                && candidate->region.key() == binding.request.region.key())
            {
                match = &candidate;
            }
        }
        if (match != nullptr)
        {
            binding.plot->setAnalysisResultId((*match)->resultId);
        }
    }
}

bool GraphicsViewer::activateFirstRemainingTab()
{
    for (SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        if (!slot.pages.empty() && slot.root != nullptr)
        {
            const GraphicsDisplayMode savedMode = slot.pages.front().displayMode;
            const std::optional<GraphicsDisplayMode> savedPreference = slot.pages.front().tabModePreference;
            const QString resourceId = QString::fromStdString(slot.pages.front().resourceId);
            activateSlotResource(slot, resourceId);
            // A scalar-surface retarget can leave the departing tab's preference in
            // the host mirrors; restore the incoming tab's own preference/mode.
            m_displayModePreference = savedPreference;
            if (m_displayMode != savedMode)
            {
                (void)setDisplayModeInternal(savedMode, false);
            }
            reconcileDisplayState(false);
            return true;
        }
    }
    clearActiveViewProjection();
    return false;
}

void GraphicsViewer::handleAuthoritativeTeardown()
{
    const bool wasDetachedHost = isDetachedHost();
    m_authoritativeOwner = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        m_detachedHostRole.store(false, std::memory_order_release);
    }
    const QPointer<GraphicsViewer> self(this);
    // #844 P1-a: a reentrant clear/replacement on this host during settlement owns
    // the trailing steps; stop when the presentation generation moves.
    const std::uint64_t generation = m_presentationGeneration;
    // Retire every mirrored tab on this host; the authoritative roots, store and Live
    // transaction are gone, so the Detached GV becomes an empty standalone host.
    // Snapshot the tab IDs first: settlement callbacks may replace the
    // topology, which would invalidate slot/page references mid-loop.
    QVector<QString> tabIds;
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        for (const PageEntry& entry : slot.pages)
        {
            tabIds.push_back(entry.pageId);
        }
    }
    for (const QString& tabId : tabIds)
    {
        settleLiveBarrierTargetsForTab(tabId);
        if (!self || m_presentationGeneration != generation)
        {
            return;
        }
    }
    if (!resetScenePayload() || m_presentationGeneration != generation)
    {
        return;
    }
    clearLiveAnalysisBindings();
    if (!self || m_presentationGeneration != generation)
    {
        return;
    }
    m_analysisPanelManager->closeAll();
    if (!self || m_presentationGeneration != generation)
    {
        return;
    }
    m_pendingAnalysisPresentations.clear();
    notifyDetachedViewEmptiedIfNeeded(wasDetachedHost);
}

void GraphicsViewer::forwardCommittedRevisionToDetachedHosts(const GraphicsSourceBinding& binding)
{
    if (isDetachedHost())
    {
        return;
    }
    const SourceSlot* const slot = slotFor(binding);
    if (slot == nullptr || slot->root == nullptr)
    {
        return;
    }
    const std::shared_ptr<const GraphicsFrame> root = slot->root;
    const std::uint64_t revision = slot->revision;
    // Snapshot unique destination hosts first: forwarding retires withdrawn tabs,
    // which erases entries from these tracking maps, and one Detached GV hosting
    // several tabs of this binding must receive each revision exactly once.
    QVector<QPointer<GraphicsViewer>> targets;
    QSet<GraphicsViewer*> seen;
    for (const auto& [tabId, host] : m_detachedTabHosts.asKeyValueRange())
    {
        if (m_detachedTabBindings.value(tabId).binding == binding && host != nullptr
            && !seen.contains(host.data()))
        {
            seen.insert(host.data());
            targets.push_back(host);
        }
    }
    const QPointer<GraphicsViewer> self(this);
    for (const QPointer<GraphicsViewer>& host : targets)
    {
        if (!self)
        {
            return;
        }
        if (!host)
        {
            continue;
        }
        const QPointer<GraphicsViewer> guard(host.data());
        guard->applyAuthoritativeRevisionToDetachedHost(binding, root, revision);
        if (!self)
        {
            return;
        }
        if (!guard)
        {
            continue;
        }
    }
}

void GraphicsViewer::applyAuthoritativeRevisionToDetachedHost(const GraphicsSourceBinding& binding,
                                                              std::shared_ptr<const GraphicsFrame> root,
                                                              const std::uint64_t revision)
{
    SourceSlot* slot = slotFor(binding);
    if (slot == nullptr || m_authoritativeOwner == nullptr)
    {
        return;
    }
    const QPointer<GraphicsViewer> self(this);
    // A withdrawn or kind-changed anchor retires its mirrored tab on this host.
    // Collect those tab IDs first: retiring a tab mutates `slot->pages`, so
    // retiring during this iteration would invalidate the range and entry.
    QVector<QString> withdrawnTabIds;
    for (const PageEntry& entry : std::as_const(slot->pages))
    {
        const std::string& id = entry.resourceId;
        bool present = false;
        switch (entry.anchorKind)
        {
        case DataTabAnchorKind::Image:
            present = std::any_of(root->images().begin(), root->images().end(),
                                  [&id](const GraphicsImageResource& r) { return r.descriptor.id == id; });
            break;
        case DataTabAnchorKind::Range:
            present = std::any_of(root->ranges().begin(), root->ranges().end(),
                                  [&id](const GraphicsRangeResource& r) { return r.descriptor.id == id; });
            break;
        case DataTabAnchorKind::PointCloud:
            present = std::any_of(root->pointClouds().begin(), root->pointClouds().end(),
                                  [&id](const GraphicsPointCloudResource& r) { return r.descriptor.id == id; });
            break;
        case DataTabAnchorKind::Surface:
            present = std::any_of(root->surfaces().begin(), root->surfaces().end(),
                                  [&id](const GraphicsSurfaceResource& r) { return r.descriptor.id == id; });
            break;
        }
        if (!present)
        {
            withdrawnTabIds.push_back(entry.pageId);
        }
    }
    for (const QString& withdrawnTabId : withdrawnTabIds)
    {
        (void)retireMirroredTabForWithdrawal(withdrawnTabId);
        if (!self)
        {
            return;
        }
    }
    slot = self ? slotFor(binding) : nullptr;
    if (slot == nullptr)
    {
        return;
    }
    slot->root = root;
    slot->revision = revision;
    QVector<QString> changedTitles;
    for (PageEntry& entry : slot->pages)
    {
        entry.committedRevision = revision;
        const auto updateDescriptor = [&entry](const auto& resources) {
            const auto found = std::find_if(resources.begin(), resources.end(),
                [&entry](const auto& resource) {
                    return resource.descriptor.id == entry.resourceId;
                });
            if (found != resources.end())
            {
                entry.displayName = found->descriptor.displayName;
                entry.groupId = found->descriptor.groupId;
            }
        };
        switch (entry.anchorKind)
        {
        case DataTabAnchorKind::Image:
            updateDescriptor(root->images());
            break;
        case DataTabAnchorKind::Range:
            updateDescriptor(root->ranges());
            break;
        case DataTabAnchorKind::PointCloud:
            updateDescriptor(root->pointClouds());
            break;
        case DataTabAnchorKind::Surface:
            updateDescriptor(root->surfaces());
            break;
        }
        const QString updatedTitle = pageTitle(*slot, *root, entry.resourceId, entry.displayName);
        if (updatedTitle != entry.title)
        {
            entry.title = updatedTitle;
            changedTitles.push_back(updatedTitle);
        }
        const std::array<std::string, 4> cohort = resolveTabCohort(*slot, entry);
        entry.imageResourceId = cohort[0];
        entry.rangeResourceId = cohort[1];
        entry.pointCloudResourceId = cohort[2];
        entry.surfaceResourceId = cohort[3];
    }
    forwardPayloadsToMirroredPages(*slot);
    if (!self)
    {
        return;
    }
    for (const PageEntry& entry : std::as_const(slot->pages))
    {
        (void)advanceMeasurementGeneration(entry.pageId);
        refreshLiveAnalysisForSource(entry.pageId);
        if (!self)
        {
            return;
        }
    }
    // Refresh the active projection alias zero-copy so a visible Detached GV renders the
    // new committed root regardless of the Originating GV's visibility.
    if (m_activeView.hasActiveSource && m_activeView.activeSlot == binding.slot
        && !m_activeView.activeFrameResourceId.isEmpty())
    {
        const QString activeResource = m_activeView.activeFrameResourceId;
        syncActiveViewProjection(*slot, activeResource, false);
        if (!self)
        {
            return;
        }
        if (isThreeDimensionalMode())
        {
            reconcileDisplayState(false);
        }
    }
    if (!self || slotFor(binding) == nullptr)
    {
        return;
    }
    if (!changedTitles.isEmpty())
    {
        syncAttachedTabStrip();
        if (!self)
        {
            return;
        }
    }
    for (const QString& changedTitle : changedTitles)
    {
        if (!self)
        {
            return;
        }
        emit detachedTabTitleChanged(changedTitle);
    }
}

void GraphicsViewer::forwardPayloadsToMirroredPages(const SourceSlot& slot)
{
    // #844 F2 chain: backend setters in each single-page forward may destroy this
    // host or replace the mirrored slot, so iterate by index and re-resolve the
    // slot by binding before every page.
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = slot.binding;
    for (std::size_t pageIndex = 0;;)
    {
        const SourceSlot* const current = slotFor(binding);
        if (current == nullptr || pageIndex >= current->pages.size())
        {
            return;
        }
        const PageEntry& entry = current->pages[pageIndex++];
        forwardPayloadToSinglePage(*current, entry);
        if (!self)
        {
            return;
        }
    }
}

void GraphicsViewer::forwardPayloadToSinglePage(const SourceSlot& slot, const PageEntry& entry)
{
    const std::shared_ptr<const GraphicsFrame> rootPtr = slot.root;
    if (rootPtr == nullptr)
    {
        return;
    }
    const GraphicsFrame& root = *rootPtr;
    // Snapshot every entry field before the first backend call: completions may
    // replace this slot and invalidate the entry reference between calls.
    const QString pageId = entry.pageId;
    const QString title = entry.title;
    const RangeFrameChannel channel = entry.activeChannel;
    const std::string resourceId = entry.resourceId;
    if (entry.anchorKind == DataTabAnchorKind::Image)
    {
        const auto resource = std::find_if(root.images().begin(), root.images().end(),
            [&resourceId](const GraphicsImageResource& r) { return r.descriptor.id == resourceId; });
        if (resource != root.images().end())
        {
            m_imageBackend->setImage(resource->payload, pageId, title);
        }
        return;
    }
    if (entry.anchorKind == DataTabAnchorKind::Range)
    {
        const auto resource = std::find_if(root.ranges().begin(), root.ranges().end(),
            [&resourceId](const GraphicsRangeResource& r) { return r.descriptor.id == resourceId; });
        if (resource != root.ranges().end())
        {
            m_imageBackend->setRangeFrame(std::shared_ptr<const RangeFrame>(rootPtr, &resource->payload),
                                          channel, pageId, title);
        }
        return;
    }
    // 3D-anchored tab: its own Grid-only page carries the claimed (or first cohort) 2D target.
    const GridClaim* const claim = claimForTab(pageId);
    const std::string_view imageId = claim != nullptr
        ? (claim->target.isRange ? std::string_view{} : std::string_view(claim->target.resourceId))
        : std::string_view(entry.imageResourceId);
    const std::string_view rangeId = claim != nullptr
        ? (claim->target.isRange ? std::string_view(claim->target.resourceId) : std::string_view{})
        : (imageId.empty() ? std::string_view(entry.rangeResourceId) : std::string_view{});
    const QPointer<GraphicsViewer> self(this);
    if (!imageId.empty())
    {
        const auto resource = std::find_if(root.images().begin(), root.images().end(),
            [&imageId](const GraphicsImageResource& r) { return std::string_view(r.descriptor.id) == imageId; });
        if (resource != root.images().end())
        {
            m_imageBackend->setGridOnlyPage(pageId, title);
            if (!self)
            {
                return;
            }
            m_imageBackend->setImage(resource->payload, pageId, title);
            return;
        }
    }
    if (!rangeId.empty())
    {
        const auto resource = std::find_if(root.ranges().begin(), root.ranges().end(),
            [&rangeId](const GraphicsRangeResource& r) { return std::string_view(r.descriptor.id) == rangeId; });
        if (resource != root.ranges().end())
        {
            const std::shared_ptr<const RangeFrame> rangeFrame(rootPtr, &resource->payload);
            m_imageBackend->setGridOnlyPage(pageId, title);
            if (!self)
            {
                return;
            }
            m_imageBackend->setRangeFrame(rangeFrame, channel, pageId, title);
        }
    }
}

bool GraphicsViewer::retireMirroredTabForWithdrawal(const QString& tabId)
{
    SourceSlot* foundSlot = nullptr;
    PageEntry* foundEntry = nullptr;
    for (SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        if (PageEntry* entry = findTabEntry(slot, tabId); entry != nullptr)
        {
            foundSlot = &slot;
            foundEntry = entry;
            break;
        }
    }
    if (foundSlot == nullptr || foundEntry == nullptr)
    {
        return false;
    }

    // Phase A (#864): snapshot everything phase B needs and detach the logical tab
    // with zero external callbacks. `foundSlot`/`foundEntry` are never touched again
    // after this phase: phase B callbacks may destroy this host or reenter with a
    // replacement tab, so every later step re-resolves state by `tabId` only.
    const QPointer<GraphicsViewer> self(this);
    const QPointer<GraphicsViewer> ownerGuard(m_authoritativeOwner);
    const GraphicsSourceBinding binding = foundSlot->binding;
    const bool wasActive = m_activeView.hasActiveSource
        && m_activeView.activeSlot == binding.slot && m_activeView.activeTabId == tabId;
    const auto position = std::find_if(foundSlot->pages.begin(), foundSlot->pages.end(),
                                       [&tabId](const PageEntry& candidate) { return candidate.pageId == tabId; });
    if (position != foundSlot->pages.end())
    {
        foundSlot->pages.erase(position);
    }
    m_sourceState.pageKeys.remove(tabId);
    if (foundSlot->pages.empty())
    {
        foundSlot->root.reset();
        foundSlot->revision = 0;
    }
    if (ownerGuard != nullptr)
    {
        ownerGuard->m_detachedTabHosts.remove(tabId);
        ownerGuard->m_detachedTabBindings.remove(tabId);
    }
    if (wasActive)
    {
        m_activeView.activeTabId.clear();
        m_pendingTabCameraRestore.reset();
    }
    // Historical records fall back to the Authoritative Source Owner (queued, so a
    // withdrawal raised inside its commit never reenters presentation mid-transaction).
    restoreLivePlotResultIds(tabId);
    const QVector<QUuid> drainedPending = drainPendingAnalysisPresentationsForSource(tabId);

    // Phase B: guarded settlement. Every step below may run external callbacks that
    // destroy this host, so `self` is rechecked at each boundary and the already
    // retired tab simply reports success without touching dead state.
    settleLiveBarrierTargetsForTab(tabId);
    if (!self)
    {
        return true;
    }
    if (ownerGuard != nullptr)
    {
        ownerGuard->settleLiveBarrierTargetsForTab(tabId);
        if (!self)
        {
            return true;
        }
    }
    withdrawSourcePage(tabId);
    if (!self)
    {
        return true;
    }
    invalidateLiveSource(tabId);
    if (!self)
    {
        return true;
    }
    QVector<QUuid> projected = m_analysisPanelManager->closeResultsForSource(tabId);
    if (!self)
    {
        return true;
    }
    for (const QUuid& resultId : drainedPending)
    {
        if (!projected.contains(resultId))
        {
            projected.push_back(resultId);
        }
    }
    if (ownerGuard != nullptr)
    {
        for (const QUuid& resultId : projected)
        {
            // #844 F4: presentation may destroy the owner (synchronously on a live
            // presentation path); recheck both guards every iteration before reuse.
            if (!self || ownerGuard == nullptr)
            {
                return true;
            }
            ownerGuard->presentAnalysisResult(resultId);
            if (!self)
            {
                return true;
            }
        }
    }
    if (wasActive && m_activeView.activeTabId.isEmpty())
    {
        (void)activateFirstRemainingTab();
        if (!self)
        {
            return true;
        }
    }
    recomputeGridClaims();
    if (!self)
    {
        return true;
    }
    evaluateGridAfterTopology();
    if (!self)
    {
        return true;
    }
    syncAttachedTabStrip();
    if (!self)
    {
        return true;
    }
    notifyDetachedViewEmptiedIfNeeded(true);
    return true;
}

bool GraphicsViewer::retireDetachedClosedTab(const QString& tabId)
{
    const QPointer<GraphicsViewer> ownerGuard(m_authoritativeOwner.data());
    if (ownerGuard == nullptr)
    {
        return false;
    }
    SourceSlot* foundSlot = nullptr;
    PageEntry* foundEntry = nullptr;
    for (SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        if (PageEntry* entry = findTabEntry(slot, tabId); entry != nullptr)
        {
            foundSlot = &slot;
            foundEntry = entry;
            break;
        }
    }
    if (foundSlot == nullptr || foundEntry == nullptr)
    {
        return false;
    }

    // Phase A (#844 close, #847 two-phase retirement contract): snapshot the
    // close identity and commit the close — page erase, admission fence on
    // the Authoritative Source Owner, owner tracking removal, pageKey
    // removal, Live invalidation and active-tab clear — with zero external
    // callbacks. `foundSlot`/`foundEntry` and the raw owner are never touched
    // again after this phase: phase B completions may destroy this host or
    // the owner, so every later step rechecks both QPointers and re-resolves
    // this host's slot by `binding`.
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = foundSlot->binding;
    const DataTabAnchorKind kind = foundEntry->anchorKind;
    const std::string resourceId = foundEntry->resourceId;
    const bool wasActive = m_activeView.hasActiveSource
        && m_activeView.activeSlot == binding.slot && m_activeView.activeTabId == tabId;
    restoreLivePlotResultIds(tabId);
    const QVector<QUuid> drainedPending = drainPendingAnalysisPresentationsForSource(tabId);
    const auto position = std::find_if(foundSlot->pages.begin(), foundSlot->pages.end(),
                                       [&tabId](const PageEntry& candidate) { return candidate.pageId == tabId; });
    if (position != foundSlot->pages.end())
    {
        foundSlot->pages.erase(position);
    }
    m_sourceState.pageKeys.remove(tabId);
    if (foundSlot->pages.empty())
    {
        foundSlot->root.reset();
        foundSlot->revision = 0;
    }
    // The independent materialization role lives on the Authoritative Source Owner.
    if (SourceSlot* const ownerSlot = ownerGuard->slotFor(binding); ownerSlot != nullptr)
    {
        ownerSlot->closedIndependentRoles[{static_cast<int>(kind), resourceId}]
            = ownerGuard->m_presentationScheduler->latestAdmissionSequence();
    }
    ownerGuard->m_detachedTabHosts.remove(tabId);
    ownerGuard->m_detachedTabBindings.remove(tabId);
    if (wasActive)
    {
        m_activeView.activeTabId.clear();
        m_pendingTabCameraRestore.reset();
    }
    invalidateLiveSource(tabId);
    if (!self)
    {
        return true;
    }

    // Phase B: guarded settlement. The tab is already retired above, so a
    // destroyed host or owner simply stops the remaining steps.
    cancelDerivedBuildForTab(tabId);
    if (!self)
    {
        return true;
    }
    settleLiveBarrierTargetsForTab(tabId);
    if (!self)
    {
        return true;
    }
    if (ownerGuard != nullptr)
    {
        ownerGuard->settleLiveBarrierTargetsForTab(tabId);
        if (!self)
        {
            return true;
        }
    }
    withdrawSourcePage(tabId);
    if (!self)
    {
        return true;
    }
    // Close this tab's views here, then immediately project its immutable
    // historical records onto the Originating GV so no result becomes a
    // hidden orphan. The records belong to the owner's store independently
    // of the current binding, so projection needs only a live owner.
    QVector<QUuid> projected = m_analysisPanelManager->closeResultsForSource(tabId);
    if (!self)
    {
        return true;
    }
    for (const QUuid& resultId : drainedPending)
    {
        if (!projected.contains(resultId))
        {
            projected.push_back(resultId);
        }
    }
    if (ownerGuard != nullptr)
    {
        QVector<AnalysisResultPtr> records;
        const QVector<AnalysisResultPtr> stored = ownerGuard->analysisStore().results();
        for (const QUuid& resultId : projected)
        {
            for (const AnalysisResultPtr& candidate : stored)
            {
                if (candidate != nullptr && candidate->resultId == resultId)
                {
                    records.push_back(candidate);
                    break;
                }
            }
            if (!self || ownerGuard == nullptr)
            {
                return true;
            }
        }
        if (!records.isEmpty())
        {
            ownerGuard->m_analysisPanelManager->presentResults(records);
            if (!self)
            {
                return true;
            }
        }
    }
    // Re-resolve by binding before selection/Grid/strip repair and the
    // emptied emission: a completion may have replaced or cleared the
    // topology (or the owner teardown may have retired this tab already),
    // in which case the replacement path owns those steps.
    if (slotFor(binding) == nullptr)
    {
        return true;
    }
    if (wasActive && m_activeView.activeTabId.isEmpty())
    {
        (void)activateFirstRemainingTab();
        if (!self)
        {
            return true;
        }
    }
    recomputeGridClaims();
    if (!self)
    {
        return true;
    }
    evaluateGridAfterTopology();
    if (!self)
    {
        return true;
    }
    syncAttachedTabStrip();
    if (!self)
    {
        return true;
    }
    // Last: the emission may delete this host (deferred shell disposal).
    notifyDetachedViewEmptiedIfNeeded(true);
    // The detached host may be gone after the emptied emission; the originating
    // viewer still owns the source and reports a last-view close on itself.
    if (ownerGuard != nullptr)
    {
        if (SourceSlot* const ownerSlot = ownerGuard->slotFor(binding); ownerSlot != nullptr
            && ownerSlot->pages.empty() && !ownerGuard->hasDetachedTabsForSlot(*ownerSlot))
        {
            emit ownerGuard->sourceViewsClosed(binding);
        }
    }
    return true;
}

GraphicsViewer::SourceSlot* GraphicsViewer::ensureMirroredSlot(const GraphicsSourceBinding& binding,
                                                               const GraphicsSourceDescriptor& descriptor,
                                                               std::shared_ptr<const GraphicsFrame> root,
                                                               const std::uint64_t revision)
{
    while (m_sourceState.sourceSlots.size() <= binding.slot)
    {
        m_sourceState.sourceSlots.push_back(SourceSlot{});
    }
    SourceSlot& slot = m_sourceState.sourceSlots[binding.slot];
    slot.active = true;
    slot.dynamic = false;
    slot.binding = binding;
    slot.descriptor = descriptor;
    slot.id = QString::fromStdString(descriptor.id);
    slot.title = slot.id;
    slot.root = std::move(root);
    slot.revision = revision;
    if (GraphicsViewer* const owner = m_authoritativeOwner.data(); owner != nullptr)
    {
        if (const SourceSlot* const ownerSlot = owner->slotFor(binding); ownerSlot != nullptr)
        {
            slot.title = ownerSlot->title;
            slot.cohortRepresentatives = ownerSlot->cohortRepresentatives;
            slot.dynamic = ownerSlot->dynamic;
        }
    }
    slot.producerSlot = resolveProducerSlot(descriptor.id);
    return &slot;
}

void GraphicsViewer::installTransferredLiveBindings(
    const QString& tabId,
    QVector<DetachedDataTab::TransferredLiveBinding>&& captured)
{
    if (captured.isEmpty())
    {
        return;
    }
    const QPointer<GraphicsViewer> self(this);
    std::vector<bool> used(captured.size(), false);
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        if (AnalysisSourceResolver::canonicalSourceId(binding.sourceId) != tabId)
        {
            continue;
        }
        const bool statistics = binding.statisticsRow >= 0;
        std::size_t match = captured.size();
        for (std::size_t index = 0; index < captured.size(); ++index)
        {
            if (used[index] || captured[index].statistics != statistics
                || captured[index].mode != binding.request.mode
                || !(captured[index].regionKey == binding.request.region.key()))
            {
                continue;
            }
            if (statistics && !captured[index].fieldId.isEmpty()
                && captured[index].fieldId != binding.fieldId)
            {
                continue;
            }
            match = index;
            break;
        }
        if (match == captured.size())
        {
            continue;
        }
        used[match] = true;
        const DetachedDataTab::TransferredLiveBinding& transferred = captured[match];
        binding.bindingId = transferred.bindingId;
        binding.live = transferred.live;
        binding.requestGeneration = transferred.requestGeneration;
        binding.sourceEpoch = m_sourceState.liveSourceEpochs.value(tabId, 0);
        binding.regionEpoch = m_sourceState.liveRegionEpochs.value(binding.request.region.key(), 0);
        binding.sourceRegistryEpoch = m_sourceState.liveSourceRegistryEpoch;
        if (!self)
        {
            return;
        }
    }
    refreshLiveAnalysisAvailability();
    if (!self)
    {
        return;
    }
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        if (AnalysisSourceResolver::canonicalSourceId(binding.sourceId) == tabId && binding.live
            && liveBindingAvailable(binding))
        {
            recalculateLiveBinding(binding);
            if (!self)
            {
                return;
            }
        }
    }
}

GraphicsViewer::DetachedDataTab::~DetachedDataTab()
{
    releaseAbandonedTab();
}

GraphicsViewer::DetachedDataTab::DetachedDataTab(DetachedDataTab&& other) noexcept
    : authoritativeOwner(other.authoritativeOwner),
      sourceBinding(std::move(other.sourceBinding)),
      sourceDescriptor(std::move(other.sourceDescriptor)),
      root(std::move(other.root)),
      sourceRevision(other.sourceRevision),
      tabEntry(std::move(other.tabEntry)),
      imagePage(std::move(other.imagePage)),
      openAnalysisResultIds(std::move(other.openAnalysisResultIds)),
      liveBindings(std::move(other.liveBindings))
{
    other.authoritativeOwner = nullptr;
    other.tabEntry.pageId.clear();
}

GraphicsViewer::DetachedDataTab& GraphicsViewer::DetachedDataTab::operator=(DetachedDataTab&& other) noexcept
{
    if (this != &other)
    {
        releaseAbandonedTab();
        authoritativeOwner = other.authoritativeOwner;
        sourceBinding = std::move(other.sourceBinding);
        sourceDescriptor = std::move(other.sourceDescriptor);
        root = std::move(other.root);
        sourceRevision = other.sourceRevision;
        tabEntry = std::move(other.tabEntry);
        imagePage = std::move(other.imagePage);
        openAnalysisResultIds = std::move(other.openAnalysisResultIds);
        liveBindings = std::move(other.liveBindings);
        other.authoritativeOwner = nullptr;
        other.tabEntry.pageId.clear();
    }
    return *this;
}

void GraphicsViewer::DetachedDataTab::releaseAbandonedTab() noexcept
{
    if (authoritativeOwner != nullptr && !tabEntry.pageId.isEmpty())
    {
        if (GraphicsViewer* const owner = authoritativeOwner.data(); owner != nullptr
            && owner->m_detachedTabHosts.value(tabEntry.pageId) == nullptr)
        {
            // Only ever release the reservation this exact handle created: a stale
            // abandoned handle must never delete a different (replacement) reservation.
            const auto reservation = owner->m_detachedTabBindings.constFind(tabEntry.pageId);
            if (reservation != owner->m_detachedTabBindings.cend()
                && reservation->binding == sourceBinding
                && reservation->anchorKind == tabEntry.anchorKind
                && reservation->resourceId == tabEntry.resourceId)
            {
                owner->m_detachedTabBindings.remove(tabEntry.pageId);
            }
        }
    }
}

bool GraphicsViewer::canUserDetachDataTab(const QString& tabId) const noexcept
{
    return !isDetachedHost() && tabEntryFor(tabId) != nullptr && attachedTabCount() >= 2
        && m_effectiveSourceLayout == GraphicsSourceLayout::Tabs && !m_viewportOnly
        && m_imageBackend != nullptr && m_imageBackend->isSourceStripVisible();
}

std::optional<GraphicsViewer::DetachedDataTab> GraphicsViewer::takeDataTabForUserAction(const QString& tabId)
{
    if (isDetachedHost())
    {
        // Attach Back: not subject to originating strip/count/Tabs restrictions.
        if (tabEntryFor(tabId) == nullptr)
        {
            return std::nullopt;
        }
        return takeDataTab(tabId);
    }
    if (!canUserDetachDataTab(tabId))
    {
        return std::nullopt;
    }
    return takeDataTab(tabId);
}

void GraphicsViewer::setDetachedViewPlacement(DetachedViewPlacement placement)
{
    m_detachedViewPlacement = std::move(placement);
    if (m_imageBackend != nullptr)
    {
        // Cold strip-sync path only: creates or removes the per-tab buttons now.
        syncAttachedTabStrip();
    }
}

void GraphicsViewer::notifyDetachedViewEmptiedIfNeeded(const bool wasDetachedHost)
{
    if (attachedTabCount() > 0)
    {
        m_detachedViewHostedTab = true;
        return;
    }
    if ((!wasDetachedHost && !isDetachedHost()) || !m_detachedViewHostedTab)
    {
        return;
    }
    m_detachedViewHostedTab = false;
    emit detachedViewEmptied();
}

bool GraphicsViewer::attachBack()
{
    if (!isDetachedView())
    {
        return false;
    }
    const QPointer<GraphicsViewer> self(this);
    QVector<QString> tabIds;
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        for (const PageEntry& entry : slot.pages)
        {
            tabIds.push_back(entry.pageId);
        }
    }
    bool attachedAny = false;
    for (const QString& tabId : tabIds)
    {
        if (!self)
        {
            return attachedAny;
        }
        GraphicsViewer* const owner = authoritativeOwner();
        if (owner == nullptr || owner == this)
        {
            return false;
        }
        const QPointer<GraphicsViewer> ownerGuard(owner);
        const qsizetype originalIndex = userOrderedAttachedTabIds().indexOf(tabId);
        auto taken = takeDataTabForUserAction(tabId);
        if (!taken.has_value())
        {
            return false;
        }
        const bool attached = ownerGuard != nullptr && ownerGuard->attachDataTab(std::move(*taken));
        if (!self)
        {
            return attached;
        }
        if (!attached)
        {
            // The tab must stay intact here: restore it while the transfer handle survives.
            if (taken.has_value() && !taken->tabEntry.pageId.isEmpty())
            {
                (void)attachDataTabAt(std::move(*taken), originalIndex);
            }
            return false;
        }
        attachedAny = true;
    }
    if (attachedAny)
    {
        // Last action: a slot may deleteLater() this view.
        notifyDetachedViewEmptiedIfNeeded(true);
    }
    return attachedAny;
}

bool GraphicsViewer::attachDragIdentity(QString& tabId, QString& title) const
{
    // #890: same traversal as attachBack() — first active slot, first hosted
    // page — independent of 2D-only state, so 3D-only tabs qualify identically.
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active || slot.pages.empty())
        {
            continue;
        }
        const PageEntry& entry = slot.pages.front();
        tabId = entry.pageId;
        title = entry.title.isEmpty() ? tr("Tab") : entry.title;
        return !tabId.isEmpty();
    }
    return false;
}

GraphicsViewer* GraphicsViewer::attachDragEligibleOwner(const QString& tabId)
{
    if (!isDetachedView() || tabId.isEmpty())
    {
        return nullptr;
    }
    GraphicsViewer* const owner = authoritativeOwner();
    if (owner == nullptr || owner == this || owner->m_imageBackend == nullptr)
    {
        return nullptr;
    }
    if (!owner->isVisible())
    {
        return nullptr;
    }
    const QWidget* const ownerWindow = owner->window();
    if (ownerWindow == nullptr || ownerWindow->isMinimized())
    {
        return nullptr;
    }
    if (owner->m_viewportOnly || owner->m_effectiveSourceLayout != GraphicsSourceLayout::Tabs)
    {
        return nullptr;
    }
    // The reservation/anchor must still name this host for this exact tab.
    const auto reserved = owner->m_detachedTabBindings.constFind(tabId);
    if (reserved == owner->m_detachedTabBindings.cend()
        || owner->m_detachedTabHosts.value(tabId).data() != this)
    {
        return nullptr;
    }
    return owner;
}

QString GraphicsViewer::attachDragOwnerTag() const
{
    // Unique for this view's lifetime; only compared while this view lives.
    return QStringLiteral("detached-%1").arg(reinterpret_cast<quintptr>(this), 0, 16);
}

void GraphicsViewer::cancelAttachDrag()
{
    GraphicsViewer* owner = m_attachDragOwner.data();
    if (owner == nullptr)
    {
        GraphicsViewer* const authoritative = authoritativeOwner();
        if (authoritative != nullptr && authoritative != this)
        {
            owner = authoritative;
        }
    }
    const QPointer<GraphicsViewer> self(this);
    const QPointer<GraphicsViewer> ownerGuard(owner);
    if (ownerGuard != nullptr && ownerGuard->m_imageBackend != nullptr)
    {
        ownerGuard->m_imageBackend->clearAttachDragGhost(attachDragOwnerTag());
    }
    if (!self)
    {
        return;
    }
    m_attachDragActive = false;
    m_attachDragOwner = nullptr;
    m_attachDragTabId.clear();
    m_attachDragTitle.clear();
    m_attachDragInsertIndex = -1;
}

bool GraphicsViewer::updateAttachDrag(const QPoint& globalPos)
{
    const QPointer<GraphicsViewer> self(this);
    QString tabId;
    QString title;
    if (!attachDragIdentity(tabId, title))
    {
        cancelAttachDrag();
        return false;
    }
    GraphicsViewer* const owner = attachDragEligibleOwner(tabId);
    if (owner == nullptr)
    {
        cancelAttachDrag();
        return false;
    }
    const QPointer<GraphicsViewer> ownerGuard(owner);
    const QString ownerTag = attachDragOwnerTag();
    MultiSourceImageBackend* const backend = owner->m_imageBackend;

    // Strip-band hit test in owner-local coordinates (#890): the visible
    // strip qualifies from 12px above it; a hidden 0/1-tab strip previews
    // from 36px above the status bar (or the owner bottom), so the band that
    // opens the 28px strip is a strict subset of the band that then keeps it
    // open — zero flicker. The upper viewport canvas never qualifies.
    const QPoint ownerLocal = owner->mapFromGlobal(globalPos);
    if (!owner->rect().contains(ownerLocal))
    {
        if (self && ownerGuard)
        {
            backend->clearAttachDragGhost(ownerTag);
        }
        if (self)
        {
            m_attachDragActive = false;
            m_attachDragOwner = nullptr;
            m_attachDragInsertIndex = -1;
        }
        return false;
    }
    QWidget* const strip = backend->sourceControlsWidget();
    QWidget* const statusBar = owner->m_chrome != nullptr ? owner->m_chrome->statusBar() : nullptr;
    int stripTop = 0;
    if (strip != nullptr && strip->isVisible())
    {
        stripTop = std::max(0, strip->mapTo(owner, QPoint(0, 0)).y() - 12);
    }
    else
    {
        const int statusTop = (statusBar != nullptr && statusBar->isVisible())
            ? statusBar->mapTo(owner, QPoint(0, 0)).y()
            : owner->height();
        stripTop = std::max(0, statusTop - 36);
    }
    if (ownerLocal.y() < stripTop || ownerLocal.y() >= owner->height())
    {
        if (self && ownerGuard)
        {
            backend->clearAttachDragGhost(ownerTag);
        }
        if (self)
        {
            m_attachDragActive = false;
            m_attachDragOwner = nullptr;
            m_attachDragInsertIndex = -1;
        }
        return false;
    }

    const int attachedCount = owner->attachedTabCount();
    const bool stripWasVisible = strip != nullptr && strip->isVisible();
    int insertIndex = attachedCount;
    if (stripWasVisible)
    {
        insertIndex = backend->attachDropIndexForGlobalPos(globalPos);
        if (insertIndex < 0)
        {
            insertIndex = attachedCount;
        }
        backend->setAttachDragGhost(ownerTag, title, insertIndex);
    }
    else
    {
        // Hidden strip: show the ghost at the end first so the strip lays
        // out, then re-evaluate against the real tab rects — even a single
        // move straight onto index 0 places the ghost accurately.
        backend->setAttachDragGhost(ownerTag, title, attachedCount);
        if (!self || !ownerGuard)
        {
            return false;
        }
        if (owner->layout() != nullptr)
        {
            owner->layout()->activate();
        }
        if (strip != nullptr && strip->layout() != nullptr)
        {
            strip->layout()->activate();
        }
        if (backend->m_tabBar != nullptr && backend->m_tabBar->width() > 0)
        {
            const int recomputed = backend->attachDropIndexForGlobalPos(globalPos);
            if (recomputed >= 0 && recomputed != attachedCount)
            {
                insertIndex = recomputed;
                backend->setAttachDragGhost(ownerTag, title, insertIndex);
            }
        }
    }
    if (!self || !ownerGuard)
    {
        return false;
    }
    const int ghostIndex = backend->attachDragGhostIndex();
    m_attachDragActive = true;
    m_attachDragOwner = ownerGuard.data();
    m_attachDragTabId = tabId;
    m_attachDragTitle = title;
    m_attachDragInsertIndex = ghostIndex >= 0 ? ghostIndex : insertIndex;
    return true;
}

bool GraphicsViewer::finishAttachDrag(const QPoint& globalPos)
{
    if (!isDetachedView())
    {
        return false;
    }
    const QPointer<GraphicsViewer> self(this);
    QString tabId;
    QString title;
    if (!attachDragIdentity(tabId, title))
    {
        cancelAttachDrag();
        return false;
    }
    GraphicsViewer* const owner = attachDragEligibleOwner(tabId);
    if (owner == nullptr)
    {
        cancelAttachDrag();
        return false;
    }
    const QPointer<GraphicsViewer> ownerGuard(owner);
    // Rollback position on this detached host, captured before the take
    // (same seam as a refused Detach placement, #890).
    const qsizetype originalIndex = userOrderedAttachedTabIds().indexOf(tabId);

    if (!updateAttachDrag(globalPos))
    {
        if (self)
        {
            cancelAttachDrag();
        }
        return false;
    }
    if (!self || !ownerGuard)
    {
        return false;
    }
    // Re-read the exact tab/index the recompute settled on; identity or
    // index drift since the eligibility check aborts the drop cleanly.
    if (m_attachDragTabId != tabId)
    {
        cancelAttachDrag();
        return false;
    }
    const int insertIndex = m_attachDragInsertIndex;
    const QString ownerTag = attachDragOwnerTag();
    // Clear the ghost BEFORE transferring so the strip is clean for the take.
    ownerGuard->m_imageBackend->clearAttachDragGhost(ownerTag);
    if (!self || !ownerGuard)
    {
        return false;
    }
    m_attachDragActive = false;
    m_attachDragOwner = nullptr;
    m_attachDragInsertIndex = -1;

    auto taken = takeDataTabForUserAction(tabId);
    if (!taken.has_value())
    {
        return false;
    }
    if (!self)
    {
        return false;
    }
    const bool attached = ownerGuard != nullptr
        && ownerGuard->attachDataTabAt(std::move(*taken), insertIndex);
    if (!self)
    {
        return attached;
    }
    if (!attached)
    {
        // Restore the exact tab here without reporting an empty detached view.
        if (taken.has_value() && !taken->tabEntry.pageId.isEmpty())
        {
            (void)attachDataTabAt(std::move(*taken), originalIndex);
        }
        if (self)
        {
            m_attachDragTabId.clear();
            m_attachDragTitle.clear();
        }
        return false;
    }
    m_attachDragTabId.clear();
    m_attachDragTitle.clear();
    // Last action: a slot may deleteLater() this view.
    notifyDetachedViewEmptiedIfNeeded(true);
    return true;
}

void GraphicsViewer::closeDetachedView()
{
    if (!isDetachedView())
    {
        return;
    }
    const QPointer<GraphicsViewer> self(this);
    QVector<QString> tabIds;
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        for (const PageEntry& entry : slot.pages)
        {
            tabIds.push_back(entry.pageId);
        }
    }
    for (const QString& tabId : tabIds)
    {
        (void)retireDetachedClosedTab(tabId);
        if (!self)
        {
            return;
        }
    }
    notifyDetachedViewEmptiedIfNeeded(true);
}

bool GraphicsViewer::detachDataTabForUserAction(const QString& tabId)
{
    if (isDetachedHost() || m_detachedViewPlacement == nullptr || !canUserDetachDataTab(tabId))
    {
        return false;
    }
    const PageEntry* const entry = tabEntryFor(tabId);
    if (entry == nullptr)
    {
        return false;
    }
    const QPointer<GraphicsViewer> self(this);
    const QString title = entry->title;
    // Logical strip position before the take; a refused placement restores it (#890).
    const qsizetype originalIndex = userOrderedAttachedTabIds().indexOf(tabId);
    auto* const detachedView = new GraphicsViewer(m_frameContext);
    const QPointer<GraphicsViewer> detachedGuard(detachedView);
    // Mirror the originating host's non-tab options so uncustomized tab state
    // (which follows the host seed on load) keeps parity on the new host.
    detachedView->setDisplayOptions(m_displayOptions);
    detachedView->setRangeDisplayOptions(rangeDisplayOptions());
    detachedView->setSurfaceRenderOptions(surfaceRenderOptions());
    detachedView->setPointCloudRenderOptions(pointCloudRenderOptions());
    detachedView->setLiveAnalysisMaxHz(m_liveAnalysisMaxHz);
    detachedView->setLongTaskOverlaySuppressed(m_longTaskOverlaySuppressed);
    detachedView->setDiagnosticsEnabled(m_diagnosticsEnabled);

    auto detachedTab = takeDataTabForUserAction(tabId);
    if (!detachedTab.has_value())
    {
        // #844 F1(c): the take settlement may have destroyed the new view; delete
        // through the guard, never the raw pointer captured before callbacks.
        if (detachedGuard != nullptr)
        {
            delete detachedGuard.data();
        }
        return false;
    }
    if (self == nullptr)
    {
        // The take settlement destroyed this originating viewer: the tab cannot be
        // restored here, so the detached view is deleted and the handle dropped.
        if (detachedGuard != nullptr)
        {
            delete detachedGuard.data();
        }
        return false;
    }
    if (detachedGuard == nullptr || !detachedGuard->attachDataTab(std::move(*detachedTab)))
    {
        if (detachedTab.has_value() && !detachedTab->tabEntry.pageId.isEmpty() && self != nullptr)
        {
            (void)attachDataTabAt(std::move(*detachedTab), originalIndex);
        }
        if (detachedGuard != nullptr)
        {
            delete detachedGuard.data();
        }
        return false;
    }

    // #844 F1(a): attach callbacks may have destroyed this viewer; never read the
    // placement member without rechecking liveness. A dead origin owns no restore,
    // so the freshly attached detached view is deleted instead of leaked/placed.
    if (self == nullptr || detachedGuard == nullptr)
    {
        if (detachedGuard != nullptr)
        {
            delete detachedGuard.data();
        }
        return false;
    }
    const DetachedViewPlacement placement = self.data()->m_detachedViewPlacement;
    bool placed = false;
    try
    {
        placed = placement(detachedGuard.data(), title);
    }
    catch (...)
    {
        placed = false;
    }
    if (placed)
    {
        // Ownership transferred to the host; touch neither view nor this again.
        return true;
    }
    if (self == nullptr || detachedGuard == nullptr)
    {
        if (detachedGuard != nullptr)
        {
            delete detachedGuard.data();
        }
        return false;
    }
    auto backTab = detachedGuard->takeDataTabForUserAction(tabId);
    // #844 F1(b): the restore-take settlement may have destroyed this viewer;
    // recheck before calling attachDataTab on it.
    if (self == nullptr)
    {
        if (detachedGuard != nullptr)
        {
            delete detachedGuard.data();
        }
        return false;
    }
    bool restored = false;
    if (backTab.has_value())
    {
        restored = self.data()->attachDataTabAt(std::move(*backTab), originalIndex);
    }
    if (!restored)
    {
        qWarning() << "GraphicsViewer: placement refused and the detached tab could not be restored intact.";
    }
    if (detachedGuard != nullptr)
    {
        delete detachedGuard.data();
    }
    return false;
}

bool GraphicsViewer::closeAttachedTabForUserAction(const QString& tabId)
{
    if (isDetachedHost() || m_detachedViewPlacement == nullptr || !canUserDetachDataTab(tabId))
    {
        return false;
    }
    return retireClosedIndependentTab(tabId);
}

std::optional<GraphicsViewer::DetachedDataTab> GraphicsViewer::takeDataTab(const QString& tabId)
{
    if (tabId.isEmpty())
    {
        return std::nullopt;
    }
    SourceSlot* foundSlot = nullptr;
    PageEntry* foundEntry = nullptr;
    for (SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        if (PageEntry* entry = findTabEntry(slot, tabId); entry != nullptr)
        {
            foundSlot = &slot;
            foundEntry = entry;
            break;
        }
    }
    if (foundSlot == nullptr || foundEntry == nullptr)
    {
        return std::nullopt;
    }
    // Action eligibility is rechecked at the transfer boundary: the Originating GV
    // refuses unless it currently has at least two attached data tabs; Attach Back
    // from a Detached GV is always allowed.
    if (!isDetachedHost() && attachedTabCount() < 2)
    {
        return std::nullopt;
    }

    // Phase A (#864): snapshot everything the transfer needs, detach the logical tab
    // state and install the exclusive in-transit reservation, all before any external
    // callback. `foundSlot`/`foundEntry` are never touched again after the erase below.
    const QPointer<GraphicsViewer> self(this);
    const QPointer<GraphicsViewer> ownerGuard(authoritativeOwner());
    const GraphicsSourceBinding binding = foundSlot->binding;
    const GraphicsSourceDescriptor descriptor = foundSlot->descriptor;
    const std::shared_ptr<const GraphicsFrame> root = foundSlot->root;
    const std::uint64_t sourceRevision = foundSlot->revision;
    const bool departingWasDetached = isDetachedHost();
    const bool wasActive = m_activeView.hasActiveSource
        && m_activeView.activeSlot == binding.slot && m_activeView.activeTabId == tabId;
    if (wasActive)
    {
        syncActiveTabState();
        saveActiveTabCameraState();
    }
    // Fence every departing-host callback, derived build and Live job for this tab.
    ++foundEntry->hostBindingGeneration;
    foundEntry->targetFenceToken = allocateTargetFenceToken();
    PageEntry tabEntryCopy = *foundEntry;
    const DetachedTabRecord reservation{binding, tabEntryCopy.anchorKind, tabEntryCopy.resourceId};

    DetachedDataTab detached;
    detached.authoritativeOwner = ownerGuard;
    detached.sourceBinding = binding;
    detached.sourceDescriptor = descriptor;
    detached.root = root;
    detached.sourceRevision = sourceRevision;

    // Capture Live-binding metadata before closing views erases the bindings.
    for (const LiveAnalysisBinding& liveBinding : std::as_const(m_liveAnalysisBindings))
    {
        if (AnalysisSourceResolver::canonicalSourceId(liveBinding.sourceId) != tabId)
        {
            continue;
        }
        DetachedDataTab::TransferredLiveBinding transferred;
        transferred.bindingId = liveBinding.bindingId;
        transferred.live = liveBinding.live;
        transferred.statistics = liveBinding.statisticsRow >= 0;
        transferred.mode = liveBinding.request.mode;
        transferred.regionKey = liveBinding.request.region.key();
        transferred.fieldId = liveBinding.fieldId;
        transferred.fieldIds = liveBinding.fieldIds;
        transferred.requestGeneration = liveBinding.requestGeneration;
        detached.liveBindings.push_back(std::move(transferred));
    }
    const QVector<QUuid> drainedPending = drainPendingAnalysisPresentationsForSource(tabId);
    detached.openAnalysisResultIds = drainedPending;
    restoreLivePlotResultIds(tabId);

    // Detach logical state NOW, before any callback-producing settlement step.
    const auto position = std::find_if(foundSlot->pages.begin(), foundSlot->pages.end(),
                                       [&tabId](const PageEntry& candidate) { return candidate.pageId == tabId; });
    if (position != foundSlot->pages.end())
    {
        foundSlot->pages.erase(position);
    }
    m_sourceState.pageKeys.remove(tabId);

    // Install the exclusive in-transit reservation NOW: a reentrant take of this tab or
    // a same-anchor commit during phase B can neither duplicate nor steal it.
    if (!departingWasDetached)
    {
        m_detachedTabBindings.insert(tabId, reservation);
    }
    else if (ownerGuard != nullptr)
    {
        ownerGuard->m_detachedTabHosts.remove(tabId);
        ownerGuard->m_detachedTabBindings.insert(tabId, reservation);
    }
    if (wasActive)
    {
        m_activeView.activeTabId.clear();
        m_pendingTabCameraRestore.reset();
    }

    // Phase B settlement helpers are defined before the page extraction below:
    // `takeSourcePage` runs external callbacks synchronously from its page hide, and
    // those callbacks may destroy this host. The helpers only touch stack-local
    // settlement state (never `this`), so they stay callable after such a callback.
    MultiSourceImageBackend::TakenPageSettlement pageSettlement;
    const QPointer<MultiSourceImageBackend> backendGuard(m_imageBackend);
    bool pageSettled = false;
    const auto settlePageDirectly = [&]() {
        if (pageSettled)
        {
            return;
        }
        pageSettled = true;
        if (pageSettlement.backend != nullptr)
        {
            pageSettlement.backend->cancelTargetObservations();
        }
        auto completions = std::move(pageSettlement.deferredCompletions);
        pageSettlement.deferredCompletions.clear();
        for (auto& completion : completions)
        {
            if (completion)
            {
                completion();
            }
        }
    };
    const auto settlePage = [&]() {
        if (pageSettled)
        {
            return;
        }
        if (self != nullptr && backendGuard != nullptr)
        {
            pageSettled = true;
            backendGuard->settleTakenSourcePage(std::move(pageSettlement));
        }
        else
        {
            settlePageDirectly();
        }
    };

    // Extract the 2D page intact in phase A (ROIs, viewport, color/range state,
    // FirstFrame pin); its settlement is deferred to phase B below.
    if (backendGuard != nullptr && backendGuard->hasSourcePage(tabId))
    {
        detached.imagePage = backendGuard->takeSourcePage(tabId, &pageSettlement);
    }
    detached.tabEntry = std::move(tabEntryCopy);
    if (!self)
    {
        settlePageDirectly();
        return std::nullopt;
    }

    // Phase B (#864): guarded settlement. The taken page settlement is always drained
    // exactly once, even when this host or the backend dies mid-settlement, and every
    // step below re-resolves state freshly instead of trusting phase-A pointers.
    cancelDerivedBuildForTab(tabId);
    if (!self)
    {
        settlePageDirectly();
        return std::nullopt;
    }
    settleLiveBarrierTargetsForTab(tabId);
    if (!self)
    {
        settlePageDirectly();
        return std::nullopt;
    }
    if (ownerGuard != nullptr && ownerGuard.data() != self.data())
    {
        ownerGuard->settleLiveBarrierTargetsForTab(tabId);
        if (!self)
        {
            settlePageDirectly();
            return std::nullopt;
        }
    }
    settlePage();
    if (!self)
    {
        settlePageDirectly();
        return std::nullopt;
    }

    // Close analysis views without modifying the authoritative result store. Closed
    // views come first (panel order), then any unique drained pending IDs.
    const QVector<QUuid> closedViews = m_analysisPanelManager->closeResultsForSource(tabId);
    {
        QVector<QUuid> merged = closedViews;
        for (const QUuid& resultId : drainedPending)
        {
            if (!merged.contains(resultId))
            {
                merged.push_back(resultId);
            }
        }
        detached.openAnalysisResultIds = std::move(merged);
    }
    if (!self)
    {
        settlePageDirectly();
        return std::nullopt;
    }

    // Repair departing-host selection, Grid claims and strip from fresh lookups only.
    if (wasActive && m_activeView.activeTabId.isEmpty())
    {
        (void)activateFirstRemainingTab();
        if (!self)
        {
            settlePageDirectly();
            return std::nullopt;
        }
    }
    else if (m_effectiveSourceLayout != GraphicsSourceLayout::Grid)
    {
        if (PageEntry* const active = activeTabEntry(); active != nullptr && m_displayMode != active->displayMode)
        {
            const GraphicsDisplayMode savedMode = active->displayMode;
            const std::optional<GraphicsDisplayMode> savedPreference = active->tabModePreference;
            m_displayModePreference = savedPreference;
            (void)setDisplayModeInternal(savedMode, false);
            if (!self)
            {
                settlePageDirectly();
                return std::nullopt;
            }
            reconcileDisplayState(false);
            if (!self)
            {
                settlePageDirectly();
                return std::nullopt;
            }
        }
    }
    recomputeGridClaims();
    if (!self)
    {
        settlePageDirectly();
        return std::nullopt;
    }
    evaluateGridAfterTopology();
    if (!self)
    {
        settlePageDirectly();
        return std::nullopt;
    }
    syncAttachedTabStrip();
    if (!self)
    {
        settlePageDirectly();
        return std::nullopt;
    }

    // Post-settlement revalidation: a callback during phase B may have cleared the
    // scene, replaced the topology, withdrawn the anchor or destroyed the owner.
    // Returning nullopt lets ~DetachedDataTab clean up the unattached page without
    // reviving the invalidated tab or removing any reentrant replacement reservation.
    if (self == nullptr || ownerGuard == nullptr)
    {
        settlePageDirectly();
        return std::nullopt;
    }
    const auto reservationFound = ownerGuard->m_detachedTabBindings.constFind(tabId);
    if (reservationFound == ownerGuard->m_detachedTabBindings.cend()
        || !(reservationFound->binding == binding)
        || reservationFound->anchorKind != detached.tabEntry.anchorKind
        || reservationFound->resourceId != detached.tabEntry.resourceId
        || ownerGuard->m_detachedTabHosts.value(tabId) != nullptr)
    {
        return std::nullopt;
    }
    return detached;
}

bool GraphicsViewer::attachDataTab(DetachedDataTab&& detached)
{
    return attachDataTabAt(std::move(detached), std::nullopt);
}

bool GraphicsViewer::attachDataTabAt(DetachedDataTab&& detached, std::optional<qsizetype> userOrderIndex)
{
    if (detached.authoritativeOwner == nullptr || detached.tabEntry.pageId.isEmpty())
    {
        return false;
    }
    if (detached.imagePage.has_value()
        && (detached.imagePage->page == nullptr || detached.imagePage->backend == nullptr
            || detached.imagePage->id.isEmpty()))
    {
        return false;
    }
    GraphicsViewer* const owner = detached.authoritativeOwner.data();
    if (owner == nullptr || tabEntryFor(detached.tabEntry.pageId) != nullptr)
    {
        return false;
    }
    const bool attachBack = this == owner;
    const bool wasDetachedHost = isDetachedHost();
    const QPointer<GraphicsViewer> self(this);
    const QPointer<GraphicsViewer> ownerGuard(owner);
    const auto ownsAnchor = [&detached](const SourceSlot* candidate) {
        if (candidate == nullptr)
        {
            return false;
        }
        return std::any_of(candidate->pages.begin(), candidate->pages.end(),
                           [&detached](const PageEntry& entry) {
                               return entry.anchorKind == detached.tabEntry.anchorKind
                                   && entry.resourceId == detached.tabEntry.resourceId;
                           });
    };
    const auto validateOwnerAttachState = [&]() -> SourceSlot* {
        if (!self || !ownerGuard)
        {
            return nullptr;
        }
        GraphicsViewer* const currentOwner = ownerGuard.data();
        if (tabEntryFor(detached.tabEntry.pageId) != nullptr)
        {
            return nullptr;
        }
        if (!attachBack && isDetachedHost() && authoritativeOwner() != currentOwner)
        {
            return nullptr;
        }
        SourceSlot* const currentOwnerSlot = currentOwner->slotFor(detached.sourceBinding);
        if (currentOwnerSlot == nullptr || currentOwnerSlot->root == nullptr)
        {
            return nullptr;
        }
        // Refuse a stale topology: the anchor must still exist with the same kind.
        const std::string& anchorId = detached.tabEntry.resourceId;
        const GraphicsFrame& ownerRoot = *currentOwnerSlot->root;
        bool anchorPresent = false;
        switch (detached.tabEntry.anchorKind)
        {
        case DataTabAnchorKind::Image:
            anchorPresent = std::any_of(ownerRoot.images().begin(), ownerRoot.images().end(),
                                        [&anchorId](const GraphicsImageResource& r) { return r.descriptor.id == anchorId; });
            break;
        case DataTabAnchorKind::Range:
            anchorPresent = std::any_of(ownerRoot.ranges().begin(), ownerRoot.ranges().end(),
                                        [&anchorId](const GraphicsRangeResource& r) { return r.descriptor.id == anchorId; });
            break;
        case DataTabAnchorKind::PointCloud:
            anchorPresent = std::any_of(ownerRoot.pointClouds().begin(), ownerRoot.pointClouds().end(),
                                        [&anchorId](const GraphicsPointCloudResource& r) { return r.descriptor.id == anchorId; });
            break;
        case DataTabAnchorKind::Surface:
            anchorPresent = std::any_of(ownerRoot.surfaces().begin(), ownerRoot.surfaces().end(),
                                        [&anchorId](const GraphicsSurfaceResource& r) { return r.descriptor.id == anchorId; });
            break;
        }
        if (!anchorPresent)
        {
            return nullptr;
        }
        // The in-transit reservation must still be live on the owner: a withdrawal, a
        // clear or a topology reset during transit removes it and refuses this attach.
        const auto reservation = currentOwner->m_detachedTabBindings.constFind(detached.tabEntry.pageId);
        if (reservation == currentOwner->m_detachedTabBindings.cend()
            || !(reservation->binding == detached.sourceBinding)
            || reservation->anchorKind != detached.tabEntry.anchorKind
            || reservation->resourceId != detached.tabEntry.resourceId)
        {
            return nullptr;
        }
        // Exactly one logical tab may own the anchor: neither the owner nor this host's
        // mirrored slot may already carry a tab for the same (kind, resource) anchor.
        if (ownsAnchor(currentOwnerSlot) || (!attachBack && ownsAnchor(slotFor(detached.sourceBinding))))
        {
            return nullptr;
        }
        return currentOwnerSlot;
    };

    SourceSlot* ownerSlot = validateOwnerAttachState();
    if (ownerSlot == nullptr)
    {
        return false;
    }

    const GraphicsSourceBinding binding = detached.sourceBinding;
    const QString tabId = detached.tabEntry.pageId;
    const DataTabAnchorKind anchorKind = detached.tabEntry.anchorKind;
    const std::string rawResourceId = detached.tabEntry.resourceId;
    const QString resourceId = QString::fromStdString(rawResourceId);
    // After every callback-producing step below, never trust a raw slot/entry pointer
    // captured before it: re-resolve fresh state and require the tab to have survived.
    // Survival also requires the exact fence token allocated for this attach, so a
    // reentrant clear plus a replacement tab reusing the same tab ID is never
    // mistaken for the tab this attach installed.
    std::uint64_t expectedFenceToken = 0;
    const auto tabSurvived = [&]() -> bool {
        if (!self || !ownerGuard)
        {
            return false;
        }
        SourceSlot* const currentSlot = slotFor(binding);
        if (currentSlot == nullptr)
        {
            return false;
        }
        PageEntry* const currentEntry = findTabEntry(*currentSlot, tabId);
        return currentEntry != nullptr && currentEntry->targetFenceToken == expectedFenceToken;
    };
    // Selective rollback for a failed lower-level attach (`attachSourcePage` returning
    // false or survival loss): removes ONLY the exact `(tabId, expectedFenceToken)`
    // entry and matching reservation inserted by this attach, while preserving any
    // replacement tab a reentrant callback installed.
    const auto rollbackInsertedTab = [&]() {
        if (!self)
        {
            return;
        }
        bool erasedOurEntry = false;
        if (SourceSlot* const currentSlot = slotFor(binding); currentSlot != nullptr)
        {
            const auto position = std::find_if(
                currentSlot->pages.begin(), currentSlot->pages.end(),
                [&](const PageEntry& candidate) {
                    return candidate.pageId == tabId
                        && candidate.targetFenceToken == expectedFenceToken;
                });
            if (position != currentSlot->pages.end())
            {
                currentSlot->pages.erase(position);
                m_userTabOrder.removeAll(tabId);
                erasedOurEntry = true;
                if (findTabEntry(*currentSlot, tabId) == nullptr)
                {
                    m_sourceState.pageKeys.remove(tabId);
                }
                if (!attachBack && currentSlot->pages.empty())
                {
                    currentSlot->root.reset();
                    currentSlot->revision = 0;
                }
            }
        }
        if (!attachBack && ownerGuard != nullptr)
        {
            const auto hostIt = ownerGuard->m_detachedTabHosts.find(tabId);
            if (hostIt != ownerGuard->m_detachedTabHosts.end() && hostIt.value().data() == this)
            {
                ownerGuard->m_detachedTabHosts.erase(hostIt);
                const auto resIt = ownerGuard->m_detachedTabBindings.find(tabId);
                if (resIt != ownerGuard->m_detachedTabBindings.end()
                    && resIt->binding == binding
                    && resIt->anchorKind == anchorKind
                    && resIt->resourceId == rawResourceId)
                {
                    ownerGuard->m_detachedTabBindings.erase(resIt);
                }
            }
            if (!wasDetachedHost && attachedTabCount() == 0)
            {
                ownerGuard->unregisterDetachedHost(this);
                m_authoritativeOwner = nullptr;
                std::lock_guard<std::mutex> lock(m_ingressMutex);
                m_detachedHostRole.store(false, std::memory_order_release);
            }
        }
        if (erasedOurEntry)
        {
            if (m_activeView.activeTabId == tabId)
            {
                m_activeView.activeTabId.clear();
                m_pendingTabCameraRestore.reset();
                (void)activateFirstRemainingTab();
                if (!self)
                {
                    return;
                }
            }
            recomputeGridClaims();
            if (!self)
            {
                return;
            }
            evaluateGridAfterTopology();
            if (!self)
            {
                return;
            }
            syncAttachedTabStrip();
            if (!self)
            {
                return;
            }
            reconcileDisplayState(false);
        }
    };

    SourceSlot* slot = nullptr;
    std::shared_ptr<const GraphicsFrame> root;
    std::uint64_t revision = 0;
    if (attachBack)
    {
        root = ownerSlot->root;
        revision = ownerSlot->revision;
        slot = ownerSlot;
        m_detachedTabHosts.remove(tabId);
        m_detachedTabBindings.remove(tabId);
    }
    else
    {
        {
            std::vector<SchedulerItem> cancelled;
            {
                std::lock_guard<std::mutex> lock(m_ingressMutex);
                m_detachedHostRole.store(true, std::memory_order_release);
                m_presentationScheduler->cancelAll("detached-host", cancelled);
                ++m_presentationGeneration;
            }
            if (!cancelled.empty())
            {
                dispatchSchedulerCancelled(cancelled, GraphicsFrameOutcome::Cancelled, "detached-host");
                // Revalidate the owner, its slot, the live reservation and latest revision
                // after application-owned cancellation handlers run: a handler may have
                // cleared, replaced topology, withdrawn the anchor or committed a new frame.
                ownerSlot = validateOwnerAttachState();
                if (ownerSlot == nullptr)
                {
                    if (self && !isDetachedHost())
                    {
                        std::lock_guard<std::mutex> lock(m_ingressMutex);
                        m_detachedHostRole.store(false, std::memory_order_release);
                    }
                    return false;
                }
            }
        }
        GraphicsViewer* const currentOwner = ownerGuard.data();
        root = ownerSlot->root;
        revision = ownerSlot->revision;
        // Create the mirrored slot before binding this host to the owner: if the
        // slot cannot be created, no owner/host reservation has been mutated yet.
        slot = ensureMirroredSlot(binding, ownerSlot->descriptor, root, revision);
        if (slot == nullptr)
        {
            if (self && !isDetachedHost())
            {
                std::lock_guard<std::mutex> lock(m_ingressMutex);
                m_detachedHostRole.store(false, std::memory_order_release);
            }
            return false;
        }
        m_authoritativeOwner = currentOwner;
        // `ensureMirroredSlot` ran before this binding, so refresh the mirrored
        // header (title and cohort representatives) from a fresh owner lookup now.
        if (SourceSlot* const freshSlot = slotFor(binding); freshSlot != nullptr)
        {
            if (const SourceSlot* const freshOwnerSlot = currentOwner->slotFor(binding);
                freshOwnerSlot != nullptr)
            {
                freshSlot->title = freshOwnerSlot->title;
                freshSlot->descriptor = freshOwnerSlot->descriptor;
                freshSlot->cohortRepresentatives = freshOwnerSlot->cohortRepresentatives;
                freshSlot->dynamic = freshOwnerSlot->dynamic;
            }
            slot = freshSlot;
        }
        currentOwner->registerDetachedHost(this);
        currentOwner->m_detachedTabHosts.insert(tabId, this);
        currentOwner->m_detachedTabBindings.insert(
            tabId, DetachedTabRecord{binding, detached.tabEntry.anchorKind, detached.tabEntry.resourceId});
    }
    const bool revisionAdvanced = revision != detached.sourceRevision;
    if (slot == nullptr)
    {
        return false;
    }
    PageEntry entry = std::move(detached.tabEntry);
    entry.targetFenceToken = allocateTargetFenceToken();
    expectedFenceToken = entry.targetFenceToken;
    entry.committedRevision = revision;
    // Insert in canonical image/range/cloud/surface order so strip order is stable.
    const auto kindRank = [](DataTabAnchorKind kind) {
        switch (kind)
        {
        case DataTabAnchorKind::Image: return 0;
        case DataTabAnchorKind::Range: return 1;
        case DataTabAnchorKind::PointCloud: return 2;
        case DataTabAnchorKind::Surface: return 3;
        }
        return 4;
    };
    std::size_t insertAt = slot->pages.size();
    for (std::size_t index = 0; index < slot->pages.size(); ++index)
    {
        if (kindRank(slot->pages[index].anchorKind) > kindRank(entry.anchorKind))
        {
            insertAt = index;
            break;
        }
    }
    slot->pages.insert(slot->pages.begin() + static_cast<std::ptrdiff_t>(insertAt), std::move(entry));
    // #843 (owner decision 2026-12-11): Attach Back (and any reattach without
    // an explicit index) appends at the END of the originating strip's user
    // order; it never restores a remembered relative position. Snapshot the
    // full current order and move this tab to its end so the placement also
    // holds when the user never reordered (empty prior order). A failed
    // Detach/Attach placement is a rollback, not an Attach Back (#890): it
    // passes the tab's logical index from before the take and restores it.
    QStringList orderSnapshot = userOrderedAttachedTabIds();
    orderSnapshot.removeAll(tabId);
    if (userOrderIndex.has_value() && *userOrderIndex >= 0)
    {
        orderSnapshot.insert(std::clamp<qsizetype>(*userOrderIndex, 0, orderSnapshot.size()), tabId);
    }
    else
    {
        orderSnapshot.push_back(tabId);
    }
    m_userTabOrder = orderSnapshot;
    m_sourceState.pageKeys.insert(tabId, {binding.slot, resourceId});
    if (PageEntry* const inserted = findTabEntry(*slot, tabId); inserted != nullptr)
    {
        const std::array<std::string, 4> cohort = resolveTabCohort(*slot, *inserted);
        inserted->imageResourceId = cohort[0];
        inserted->rangeResourceId = cohort[1];
        inserted->pointCloudResourceId = cohort[2];
        inserted->surfaceResourceId = cohort[3];
    }
    // Phase A committed the entry (and the host/binding tracking above): disarm the
    // handle immediately so no early return below can release a live reservation.
    detached.authoritativeOwner = nullptr;
    detached.tabEntry.pageId.clear();
    recomputeGridClaims();
    if (!tabSurvived())
    {
        rollbackInsertedTab();
        return false;
    }
    if (detached.imagePage.has_value())
    {
        if (SourceSlot* const currentSlot = slotFor(binding); currentSlot != nullptr)
        {
            detached.imagePage->sourceSlotIndex = currentSlot->producerSlot;
        }
        reserveContributionBuffers();
        if (!tabSurvived())
        {
            rollbackInsertedTab();
            return false;
        }
        const bool pageAttached = m_imageBackend->attachSourcePage(std::move(*detached.imagePage));
        if (!pageAttached || !tabSurvived())
        {
            rollbackInsertedTab();
            return false;
        }
    }
    if (revisionAdvanced)
    {
        // A revision committed while the tab was in transit supersedes the payload
        // captured at take time: forward the owner's latest root onto this page
        // (its saved 2D zoom/pan/fit/ROIs/FirstFrame pin ride along in the page).
        if (SourceSlot* const currentSlot = slotFor(binding); currentSlot != nullptr)
        {
            if (const PageEntry* const inserted = findTabEntry(*currentSlot, tabId); inserted != nullptr)
            {
                forwardPayloadToSinglePage(*currentSlot, *inserted);
            }
        }
        if (!tabSurvived())
        {
            return false;
        }
        (void)advanceMeasurementGeneration(tabId);
        if (!tabSurvived())
        {
            return false;
        }
    }
    // Activate and load the tab on this host (2D viewport state lives in the moved
    // page; saved 3D camera/appearance binds to this host's preinitialized VTK backend).
    if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
    {
        evaluateGridAfterTopology();
        if (!tabSurvived())
        {
            return false;
        }
    }
    else
    {
        if (SourceSlot* const currentSlot = slotFor(binding); currentSlot != nullptr)
        {
            activateSlotResource(*currentSlot, resourceId);
        }
        if (!tabSurvived())
        {
            return false;
        }
        reconcileDisplayState();
        if (!tabSurvived())
        {
            return false;
        }
    }
    syncAttachedTabStrip();
    if (!tabSurvived())
    {
        return false;
    }
    // Reproject open analysis results (shared immutable handles, zero copy) and
    // rebind captured Live controls onto this host's panel bindings.
    if (!detached.openAnalysisResultIds.isEmpty() && ownerGuard != nullptr)
    {
        QVector<AnalysisResultPtr> records;
        const QVector<AnalysisResultPtr> stored = ownerGuard->analysisStore().results();
        for (const QUuid& resultId : std::as_const(detached.openAnalysisResultIds))
        {
            for (const AnalysisResultPtr& candidate : stored)
            {
                if (candidate != nullptr && candidate->resultId == resultId)
                {
                    records.push_back(candidate);
                    break;
                }
            }
        }
        if (!records.isEmpty())
        {
            m_analysisPanelManager->presentResults(records);
            if (!tabSurvived())
            {
                return false;
            }
        }
    }
    installTransferredLiveBindings(tabId, std::move(detached.liveBindings));
    if (!tabSurvived())
    {
        return false;
    }
    if (revisionAdvanced)
    {
        refreshLiveAnalysisForSource(tabId);
        if (!tabSurvived())
        {
            return false;
        }
    }
    recomputeGridClaims();
    if (!tabSurvived())
    {
        return false;
    }
    syncAttachedTabStrip();
    if (!tabSurvived())
    {
        return false;
    }
    detached.authoritativeOwner = nullptr;
    detached.tabEntry.pageId.clear();
    if (!attachBack && isDetachedHost())
    {
        m_detachedViewHostedTab = true;
    }
    return true;
}

bool GraphicsViewer::removeAnalysisResultFromAuthoritativeStore(const QUuid& resultId)
{
    AnalysisResultStore& store = analysisStore();
    if (!store.contains(resultId))
    {
        return false;
    }
    if (isDetachedHost())
    {
        const GraphicsViewer* const owner = authoritativeOwner();
        bool owned = false;
        if (owner != nullptr)
        {
            for (const AnalysisResultPtr& candidate : owner->analysisStore().results())
            {
                if (candidate != nullptr && candidate->resultId == resultId)
                {
                    owned = resultOwnedByAttachedTab(candidate);
                    break;
                }
            }
        }
        if (!owned)
        {
            return false;
        }
    }
    (void)closeAnalysisResultViews(resultId);
    return store.remove(resultId);
}

std::optional<std::pair<std::uint32_t, QString>> GraphicsViewer::pageKey(const QString& pageId) const
{
    const auto found = m_sourceState.pageKeys.constFind(pageId);
    if (found == m_sourceState.pageKeys.cend()) return std::nullopt;
    return *found;
}

std::shared_ptr<const GraphicsFrame> GraphicsViewer::rootOfPage(const QString& pageId, QString* resourceId) const
{
    const auto key = pageKey(pageId);
    if (!key.has_value() || key->first >= m_sourceState.sourceSlots.size()) return nullptr;
    if (resourceId != nullptr) *resourceId = key->second;
    return m_sourceState.sourceSlots[key->first].root;
}

QString GraphicsViewer::firstResourceId(const GraphicsFrame& root)
{
    if (!root.images().empty()) return QString::fromStdString(root.images().front().descriptor.id);
    if (!root.ranges().empty()) return QString::fromStdString(root.ranges().front().descriptor.id);
    if (!root.pointClouds().empty()) return QString::fromStdString(root.pointClouds().front().descriptor.id);
    if (!root.surfaces().empty()) return QString::fromStdString(root.surfaces().front().descriptor.id);
    return {};
}

void GraphicsViewer::withdrawSourcePage(const QString& pageId)
{
    // Phase A: drop the page key before any callback-running settlement, so a
    // reentrant completion never observes the withdrawn page as still keyed.
    m_sourceState.pageKeys.remove(pageId);
    const QPointer<GraphicsViewer> self(this);
    settleLiveBarrierTargetsForTab(pageId);
    if (!self)
    {
        return;
    }
    const QPointer<MultiSourceImageBackend> backend(m_imageBackend);
    if (backend != nullptr)
    {
        backend->removeSource(pageId);
    }
    // Phase B callbacks (backend completions) may have destroyed this viewer
    // or replaced the topology: never touch member state after removeSource.
}

void GraphicsViewer::withdrawSourcePages(SourceSlot& slot)
{
    // Phase A: snapshot the page identities and clear the logical slot state
    // before any withdrawal runs backend completions. `slot` is never touched
    // again after the first callback-running withdrawal below.
    QVector<QString> pageIds;
    pageIds.reserve(static_cast<qsizetype>(slot.pages.size()));
    for (const PageEntry& page : slot.pages)
    {
        pageIds.push_back(page.pageId);
    }
    const QString reservedPageId = slot.reservedPageId;
    slot.pages.clear();
    slot.cohortRepresentatives.clear();
    slot.closedIndependentRoles.clear();
    slot.reservedPageId.clear();
    const QPointer<GraphicsViewer> self(this);
    for (const QString& pageId : pageIds)
    {
        withdrawSourcePage(pageId);
        if (!self)
        {
            return;
        }
    }
    if (!reservedPageId.isEmpty())
    {
        withdrawSourcePage(reservedPageId);
    }
}

std::optional<bool> GraphicsViewer::reconcileSourcePages(SourceSlot& slot,
                                                         const std::uint64_t admissionSequence)
{
    // #844 F2: after any callback-running withdrawal below, `slot` is never reused;
    // the binding is the only stable identity and liveness is rechecked via `self`.
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = slot.binding;
    const GraphicsFrame& root = *slot.root;
    const std::size_t producer = producerSlotOf(slot);
    m_sourceState.removedPages.clear();
    const auto kindOf = [](DataTabAnchorKind kind) { return static_cast<int>(kind); };
    // #844 close/commit fence: a closed role is consumable only by a commit whose
    // admission sequence is newer than the latest admission at close time. Older
    // (pre-close accepted, late-committed) revisions neither recreate nor consume it.
    std::set<std::pair<int, std::string>> fencedRoles;
    bool hasConsumableClosedRole = false;
    for (const auto& [role, admissionCutoff] : slot.closedIndependentRoles)
    {
        if (admissionSequence > admissionCutoff)
        {
            hasConsumableClosedRole = true;
        }
        else
        {
            fencedRoles.insert(role);
        }
    }
    const auto isFenced = [&fencedRoles](DataTabAnchorKind kind, const std::string& id) {
        return fencedRoles.count({static_cast<int>(kind), id}) != 0;
    };

    // Warm path: the same resources in the same order with the same groups reuse every
    // tab entry and allocate nothing. A consumable closed-independent role always takes
    // the cold path so it is recreated by this fresh commit; a still-fenced role's
    // resources are skipped by the warm check and stay pending. A slot with
    // live detached tabs also takes the cold path so detached identities are kept out
    // of this host's pages without ever being recreated here (#854 F3).
    if (!hasConsumableClosedRole && !hasDetachedTabsForSlot(slot))
    {
        bool sameShape = true;
        std::size_t index = 0;
        const auto checkTab = [&](DataTabAnchorKind kind, const std::string& id,
                                  const std::string& displayName, const std::string& groupId) {
            if (isFenced(kind, id))
            {
                return;
            }
            if (index >= slot.pages.size())
            {
                sameShape = false;
                return;
            }
            const PageEntry& page = slot.pages[index++];
            sameShape = sameShape && page.anchorKind == kind && page.resourceId == id
                && page.displayName == displayName && page.groupId == groupId;
        };
        for (const GraphicsImageResource& resource : root.images())
        {
            if (!sameShape) break;
            checkTab(DataTabAnchorKind::Image, resource.descriptor.id,
                     resource.descriptor.displayName, resource.descriptor.groupId);
        }
        for (const GraphicsRangeResource& resource : root.ranges())
        {
            if (!sameShape) break;
            checkTab(DataTabAnchorKind::Range, resource.descriptor.id,
                     resource.descriptor.displayName, resource.descriptor.groupId);
        }
        const auto check3D = [&](DataTabAnchorKind kind, const std::string& id,
                                 const std::string& displayName, const std::string& groupId) {
            if (isFenced(kind, id))
            {
                return;
            }
            if (index < slot.pages.size() && slot.pages[index].anchorKind == kind
                && slot.pages[index].resourceId == id)
            {
                checkTab(kind, id, displayName, groupId);
                return;
            }
            bool isRepresentative = false;
            if (!groupId.empty())
            {
                for (const auto& [key, repId] : slot.cohortRepresentatives)
                {
                    if (key.first == groupId && key.second == kindOf(kind) && repId == id)
                    {
                        isRepresentative = true;
                        break;
                    }
                }
            }
            sameShape = sameShape && isRepresentative;
        };
        for (const GraphicsPointCloudResource& resource : root.pointClouds())
        {
            if (!sameShape) break;
            check3D(DataTabAnchorKind::PointCloud, resource.descriptor.id,
                    resource.descriptor.displayName, resource.descriptor.groupId);
        }
        for (const GraphicsSurfaceResource& resource : root.surfaces())
        {
            if (!sameShape) break;
            check3D(DataTabAnchorKind::Surface, resource.descriptor.id,
                    resource.descriptor.displayName, resource.descriptor.groupId);
        }
        if (sameShape && index == slot.pages.size())
        {
            return false;
        }
    }

    // Cold path: total, array-order-independent sticky reconciliation (F2a section 4.3).
    // Attached-tab topology changed, so Grid claims must be recomputed (#854 F2b);
    // the warm same-shape path above deliberately leaves claims untouched.
    reserveContributionBuffers();
    std::vector<PageEntry> oldPages = std::move(slot.pages);
    slot.pages.clear();
    std::vector<bool> kept(oldPages.size(), false);
    const auto findOld = [&](DataTabAnchorKind kind, const std::string& id) -> std::size_t
    {
        for (std::size_t old = 0; old < oldPages.size(); ++old)
        {
            if (!kept[old] && oldPages[old].anchorKind == kind && oldPages[old].resourceId == id)
            {
                return old;
            }
        }
        return oldPages.size();
    };
    const auto present = [&root](DataTabAnchorKind kind, const std::string& id) -> const std::string*
    {
        const auto matches = [&id](const auto& resource) { return resource.descriptor.id == id; };
        switch (kind)
        {
        case DataTabAnchorKind::Image:
            for (const auto& resource : root.images()) if (matches(resource)) return &resource.descriptor.groupId;
            return nullptr;
        case DataTabAnchorKind::Range:
            for (const auto& resource : root.ranges()) if (matches(resource)) return &resource.descriptor.groupId;
            return nullptr;
        case DataTabAnchorKind::PointCloud:
            for (const auto& resource : root.pointClouds()) if (matches(resource)) return &resource.descriptor.groupId;
            return nullptr;
        case DataTabAnchorKind::Surface:
            for (const auto& resource : root.surfaces()) if (matches(resource)) return &resource.descriptor.groupId;
            return nullptr;
        }
        return nullptr;
    };

    std::set<std::string> groupsWith2D;
    for (const auto& resource : root.images())
        if (!resource.descriptor.groupId.empty()) groupsWith2D.insert(resource.descriptor.groupId);
    for (const auto& resource : root.ranges())
        if (!resource.descriptor.groupId.empty()) groupsWith2D.insert(resource.descriptor.groupId);
    std::map<std::pair<std::string, int>, std::size_t> kindCountInGroup;
    for (const auto& resource : root.pointClouds())
        ++kindCountInGroup[{resource.descriptor.groupId, kindOf(DataTabAnchorKind::PointCloud)}];
    for (const auto& resource : root.surfaces())
        ++kindCountInGroup[{resource.descriptor.groupId, kindOf(DataTabAnchorKind::Surface)}];

    // #854 F3: live detached tabs of this slot are hosted elsewhere. They classify as
    // retained live tabs (never demoted, never duplicated here) and are retired on
    // their host when their anchor disappears or changes kind in this root.
    struct DetachedTabInfo
    {
        QString tabId;
        QPointer<GraphicsViewer> host;
        DataTabAnchorKind anchorKind = DataTabAnchorKind::Image;
        std::string resourceId;
    };
    std::vector<DetachedTabInfo> detachedInfos;
    if (!isDetachedHost())
    {
        for (const auto& [detachedTabId, record] : m_detachedTabBindings.asKeyValueRange())
        {
            if (!(record.binding == slot.binding))
            {
                continue;
            }
            // In-transit reservations (host == nullptr between takeDataTab and
            // attachDataTab) count too: they classify as Live below so this commit
            // never recreates a duplicate tab on the Originating GV.
            GraphicsViewer* const host = m_detachedTabHosts.value(detachedTabId).data();
            const PageEntry* const entry = host != nullptr ? host->tabEntryFor(detachedTabId) : nullptr;
            if (entry != nullptr)
            {
                detachedInfos.push_back(DetachedTabInfo{detachedTabId, host, entry->anchorKind, entry->resourceId});
            }
            else
            {
                detachedInfos.push_back(DetachedTabInfo{detachedTabId, host, record.anchorKind, record.resourceId});
            }
        }
    }
    const auto detachedInfoFor = [&detachedInfos](DataTabAnchorKind kind, const std::string& id) -> const DetachedTabInfo* {
        for (const DetachedTabInfo& info : detachedInfos)
        {
            if (info.anchorKind == kind && info.resourceId == id)
            {
                return &info;
            }
        }
        return nullptr;
    };
    std::set<QString> detachedKept;

    // Step 1: surviving live 3D tabs stay; closed-independent roles are consumed by this
    // fresh accepted commit or invalidated by actual withdrawal / kind change. Fenced roles
    // (admission at or before close) survive this reconcile untouched: no recreation, no
    // consumption and no invalidation, so a later post-close admission still recreates.
    std::set<std::pair<int, std::string>> liveTabs;
    std::set<std::pair<int, std::string>> recreatedTabs;
    for (const auto& [role, admissionCutoff] : slot.closedIndependentRoles)
    {
        if (admissionSequence <= admissionCutoff)
        {
            continue;
        }
        const auto kind = static_cast<DataTabAnchorKind>(role.first);
        if (present(kind, role.second) != nullptr)
        {
            recreatedTabs.insert(role);
        }
    }
    for (auto it = slot.closedIndependentRoles.begin(); it != slot.closedIndependentRoles.end();)
    {
        if (fencedRoles.count(it->first) != 0)
        {
            ++it;
        }
        else
        {
            it = slot.closedIndependentRoles.erase(it);
        }
    }

    // Step 2: retain or revoke previously bound non-anchor cohort representatives.
    std::map<std::pair<std::string, int>, std::string> representatives;
    std::set<std::pair<int, std::string>> representativeResources;
    std::set<std::string> revokedGroups;
    for (const auto& [key, repId] : slot.cohortRepresentatives)
    {
        const std::string& groupId = key.first;
        const auto kind = static_cast<DataTabAnchorKind>(key.second);
        const std::string* group = present(kind, repId);
        if (group != nullptr && *group == groupId && !groupId.empty()
            && groupsWith2D.count(groupId) != 0)
        {
            representatives[key] = repId;
            representativeResources.insert({key.second, repId});
        }
        else
        {
            revokedGroups.insert(groupId);
        }
    }

    // Step 3: classify every remaining unclassified 3D resource.
    enum class Decision { Live, Recreated, FreshTab, Representative };
    std::map<std::pair<int, std::string>, Decision> decisions;
    const auto classify = [&](DataTabAnchorKind kind, const std::string& id, const std::string& groupId) {
        const std::pair<int, std::string> identity{kindOf(kind), id};
        if (isFenced(kind, id))
        {
            // Live routes through adopt(), whose fenced guard suppresses creation here
            // while the role stays pending for a post-close admission.
            decisions[identity] = Decision::Live;
            return;
        }
        if (detachedInfoFor(kind, id) != nullptr)
        {
            decisions[identity] = Decision::Live;
            return;
        }
        if (findOld(kind, id) != oldPages.size())
        {
            decisions[identity] = Decision::Live;
            return;
        }
        if (recreatedTabs.count(identity) != 0)
        {
            decisions[identity] = Decision::Recreated;
            return;
        }
        if (representativeResources.count(identity) != 0)
        {
            decisions[identity] = Decision::Representative;
            return;
        }
        const bool soleInGroup = kindCountInGroup[{groupId, kindOf(kind)}] == 1U;
        if (!groupId.empty() && soleInGroup && groupsWith2D.count(groupId) != 0
            && representatives.count({groupId, kindOf(kind)}) == 0)
        {
            representatives[{groupId, kindOf(kind)}] = id;
            representativeResources.insert(identity);
            decisions[identity] = Decision::Representative;
            return;
        }
        decisions[identity] = Decision::FreshTab;
    };
    for (const auto& resource : root.pointClouds())
        classify(DataTabAnchorKind::PointCloud, resource.descriptor.id, resource.descriptor.groupId);
    for (const auto& resource : root.surfaces())
        classify(DataTabAnchorKind::Surface, resource.descriptor.id, resource.descriptor.groupId);

    std::vector<PageEntry> next;
    next.reserve(root.images().size() + root.ranges().size() + root.pointClouds().size() + root.surfaces().size());
    const auto freshEntry = [&](DataTabAnchorKind kind, const std::string& id,
                                const std::string& displayName, const std::string& groupId) {
        PageEntry entry;
        if (kind == DataTabAnchorKind::Image || kind == DataTabAnchorKind::Range)
        {
            entry.pageId = !slot.reservedPageId.isEmpty() ? std::exchange(slot.reservedPageId, QString{})
                                                          : newPageId(slot);
        }
        else
        {
            entry.pageId = newPageId(slot);
        }
        entry.resourceId = id;
        entry.displayName = displayName;
        entry.groupId = groupId;
        entry.anchorKind = kind;
        entry.range = kind == DataTabAnchorKind::Range;
        entry.targetFenceToken = allocateTargetFenceToken();
        seedTabState(entry, kind);
        entry.title = pageTitle(slot, root, id, displayName);
        m_imageBackend->setSourceSlotIndex(entry.pageId, producer);
        m_sourceState.pageKeys.insert(entry.pageId, {slot.binding.slot, QString::fromStdString(id)});
        return entry;
    };
    const auto adopt = [&](DataTabAnchorKind kind, const std::string& id,
                           const std::string& displayName, const std::string& groupId) {
        if (isFenced(kind, id))
        {
            return;
        }
        if (const DetachedTabInfo* const info = detachedInfoFor(kind, id); info != nullptr)
        {
            detachedKept.insert(info->tabId);
            return;
        }
        PageEntry entry;
        const std::size_t old = findOld(kind, id);
        if (old != oldPages.size())
        {
            kept[old] = true;
            entry = std::move(oldPages[old]);
        }
        else
        {
            entry = freshEntry(kind, id, displayName, groupId);
        }
        entry.resourceId = id;
        entry.displayName = displayName;
        entry.groupId = groupId;
        entry.anchorKind = kind;
        entry.range = kind == DataTabAnchorKind::Range;
        entry.title = pageTitle(slot, root, id, displayName);
        m_sourceState.pageKeys.insert(entry.pageId, {slot.binding.slot, QString::fromStdString(id)});
        next.push_back(std::move(entry));
    };
    for (const GraphicsImageResource& resource : root.images())
        adopt(DataTabAnchorKind::Image, resource.descriptor.id,
              resource.descriptor.displayName, resource.descriptor.groupId);
    for (const GraphicsRangeResource& resource : root.ranges())
        adopt(DataTabAnchorKind::Range, resource.descriptor.id,
              resource.descriptor.displayName, resource.descriptor.groupId);
    const auto adopt3D = [&](DataTabAnchorKind kind, const std::string& id,
                             const std::string& displayName, const std::string& groupId) {
        const Decision decision = decisions[{kindOf(kind), id}];
        if (decision == Decision::Representative)
        {
            return;
        }
        if (decision == Decision::Live)
        {
            adopt(kind, id, displayName, groupId);
        }
        else
        {
            next.push_back(freshEntry(kind, id, displayName, groupId));
        }
    };
    for (const GraphicsPointCloudResource& resource : root.pointClouds())
        adopt3D(DataTabAnchorKind::PointCloud, resource.descriptor.id,
                resource.descriptor.displayName, resource.descriptor.groupId);
    for (const GraphicsSurfaceResource& resource : root.surfaces())
        adopt3D(DataTabAnchorKind::Surface, resource.descriptor.id,
                resource.descriptor.displayName, resource.descriptor.groupId);

    if (!revokedGroups.empty())
    {
        for (PageEntry& entry : next)
        {
            if (revokedGroups.count(entry.groupId) != 0)
            {
                ++entry.tabGeneration;
                entry.targetFenceToken = allocateTargetFenceToken();
            }
        }
    }
    // Phase A (#844 F2, #847 two-phase contract): commit the logical topology —
    // withdrawn page keys, removedPages, representatives, the new page list with
    // resolved cohorts, and detached-tracking removal for host-less reservations —
    // with zero external callbacks. Phase B withdrawals below may destroy this host
    // or replace the topology, so `slot` is never touched again after this point.
    QVector<QString> withdrawnPageIds;
    for (std::size_t old = 0; old < oldPages.size(); ++old)
    {
        if (kept[old]) continue;
        withdrawnPageIds.push_back(oldPages[old].pageId);
        m_sourceState.pageKeys.remove(oldPages[old].pageId);
        m_sourceState.removedPages.push_back(oldPages[old].pageId);
    }
    slot.cohortRepresentatives = std::move(representatives);
    slot.pages = std::move(next);
    for (PageEntry& entry : slot.pages)
    {
        const std::array<std::string, 4> cohort = resolveTabCohort(slot, entry);
        entry.imageResourceId = cohort[0];
        entry.rangeResourceId = cohort[1];
        entry.pointCloudResourceId = cohort[2];
        entry.surfaceResourceId = cohort[3];
    }
    // #854 F3: anchors absent (or kind-changed) in this root retire on their Detached
    // GV through the two-phase withdrawal; kept detached tabs are forwarded payloads
    // by commitAuthoritativeSlotRoot after this reconciliation.
    for (const DetachedTabInfo& info : detachedInfos)
    {
        if (detachedKept.count(info.tabId) != 0)
        {
            continue;
        }
        m_sourceState.removedPages.push_back(info.tabId);
        if (info.host == nullptr)
        {
            m_detachedTabHosts.remove(info.tabId);
            m_detachedTabBindings.remove(info.tabId);
        }
    }

    // Phase B: guarded settlement. Every step may run completion callbacks that
    // destroy this host or replace the topology; recheck liveness and re-resolve
    // the slot by binding after each one, and abort the commit chain on either.
    for (const QString& pageId : withdrawnPageIds)
    {
        withdrawSourcePage(pageId);
        if (!self || slotFor(binding) == nullptr)
        {
            return std::nullopt;
        }
    }
    for (const DetachedTabInfo& info : detachedInfos)
    {
        if (detachedKept.count(info.tabId) != 0 || info.host == nullptr)
        {
            continue;
        }
        (void)info.host->retireMirroredTabForWithdrawal(info.tabId);
        if (!self || slotFor(binding) == nullptr)
        {
            return std::nullopt;
        }
    }
    return true;
}

void GraphicsViewer::forwardSourcePagePayloads(const SourceSlot& slot)
{
    // Authoritative forwarding is independent of the Presentation Host display mode: every
    // image and range resource reaches every page of this source by zero-copy aliasing. In
    // Tabs mode the visible range-source filter stays owned by
    // applyVisibleBackendPayload(); in effective Grid the backend instead presents the
    // host-supplied claim cells (mixed kinds), bypassing that filter (#854 F2b).
    // #854 F3: resources whose tabs are detached to another Presentation Host have no
    // attached page here; forwarding resolves entries by anchor identity (never by
    // index into the attached-pages vector) and skips detached resources, which reach
    // their host through the mirrored slot instead.
    // #844 F2: backend setters run completion callbacks synchronously, so no
    // slot/page/claim reference is held across a call: the frame is kept alive by a
    // local shared copy, page fields are snapshotted first, and the slot is
    // re-resolved by binding (index iteration only) before every step. This stays
    // allocation-free on the warmed same-shape path.
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = slot.binding;
    const std::shared_ptr<const GraphicsFrame> rootPtr = slot.root;
    if (rootPtr == nullptr)
    {
        return;
    }
    const GraphicsFrame& root = *rootPtr;
    const auto entryFor = [this, binding](DataTabAnchorKind kind,
                                          const std::string& resourceId) -> const PageEntry* {
        const SourceSlot* const current = slotFor(binding);
        if (current == nullptr)
        {
            return nullptr;
        }
        for (const PageEntry& page : current->pages)
        {
            if (page.anchorKind == kind && page.resourceId == resourceId)
            {
                return &page;
            }
        }
        return nullptr;
    };
    for (std::size_t index = 0; index < root.images().size(); ++index)
    {
        const GraphicsImageResource& resource = root.images()[index];
        const PageEntry* page = entryFor(DataTabAnchorKind::Image, resource.descriptor.id);
        if (page == nullptr)
        {
            continue;
        }
        const QString pageId = page->pageId;
        const QString title = page->title;
        m_imageBackend->setImage(resource.payload, pageId, title);
        if (!self)
        {
            return;
        }
    }
    for (std::size_t index = 0; index < root.ranges().size(); ++index)
    {
        const GraphicsRangeResource& resource = root.ranges()[index];
        const PageEntry* page = entryFor(DataTabAnchorKind::Range, resource.descriptor.id);
        if (page == nullptr)
        {
            continue;
        }
        const QString pageId = page->pageId;
        const QString title = page->title;
        const RangeFrameChannel channel = page->activeChannel;
        const std::shared_ptr<const RangeFrame> rangeFrame(rootPtr, &resource.payload);
        m_imageBackend->setRangeFrame(rangeFrame, channel, pageId, title);
        if (!self)
        {
            return;
        }
    }
    // #854 F2b: each 3D-anchored tab owns its own 2D backend page displaying its
    // claimed Grid target (or, when deduplicated out of Grid, its first cohort 2D
    // resource by Image2D-before-Range2D priority). The page is Grid-only: it never
    // appears in the Tabs 2D page list and never shares another tab's page/state.
    for (std::size_t pageIndex = 0;;)
    {
        const SourceSlot* const current = slotFor(binding);
        if (current == nullptr)
        {
            return;
        }
        if (pageIndex >= current->pages.size())
        {
            break;
        }
        const PageEntry& page = current->pages[pageIndex++];
        if (page.anchorKind == DataTabAnchorKind::Image || page.anchorKind == DataTabAnchorKind::Range)
        {
            continue;
        }
        const QString pageId = page.pageId;
        const QString title = page.title;
        const RangeFrameChannel channel = page.activeChannel;
        const GridClaim* const claim = claimForTab(pageId);
        const std::string_view imageId = claim != nullptr
            ? (claim->target.isRange ? std::string_view{} : std::string_view(claim->target.resourceId))
            : std::string_view(page.imageResourceId);
        const std::string_view rangeId = claim != nullptr
            ? (claim->target.isRange ? std::string_view(claim->target.resourceId) : std::string_view{})
            : (imageId.empty() ? std::string_view(page.rangeResourceId) : std::string_view{});
        bool forwarded = false;
        if (!imageId.empty())
        {
            const auto resource = std::find_if(root.images().begin(), root.images().end(),
                [&imageId](const GraphicsImageResource& candidate) { return std::string_view(candidate.descriptor.id) == imageId; });
            if (resource != root.images().end())
            {
                m_imageBackend->setGridOnlyPage(pageId, title);
                forwarded = true;
                if (!self)
                {
                    return;
                }
                const SourceSlot* const afterGridPage = slotFor(binding);
                if (afterGridPage == nullptr)
                {
                    return;
                }
                if (findTabEntry(*afterGridPage, pageId) != nullptr)
                {
                    m_imageBackend->setImage(resource->payload, pageId, title);
                    if (!self)
                    {
                        return;
                    }
                }
            }
        }
        if (forwarded || rangeId.empty())
        {
            continue;
        }
        const auto resource = std::find_if(root.ranges().begin(), root.ranges().end(),
            [&rangeId](const GraphicsRangeResource& candidate) { return std::string_view(candidate.descriptor.id) == rangeId; });
        if (resource != root.ranges().end())
        {
            const std::shared_ptr<const RangeFrame> rangeFrame(rootPtr, &resource->payload);
            m_imageBackend->setGridOnlyPage(pageId, title);
            if (!self)
            {
                return;
            }
            const SourceSlot* const afterGridPage = slotFor(binding);
            if (afterGridPage == nullptr)
            {
                return;
            }
            if (findTabEntry(*afterGridPage, pageId) != nullptr)
            {
                m_imageBackend->setRangeFrame(rangeFrame, channel, pageId, title);
                if (!self)
                {
                    return;
                }
            }
        }
    }
}

std::optional<bool> GraphicsViewer::commitAuthoritativeSlotRoot(SourceSlot& slot,
                                                                std::shared_ptr<const GraphicsFrame> root,
                                                                const std::uint64_t admissionSequence)
{
    // #844 F2: every step after a completion-running call re-resolves this slot by
    // binding; a dead host or replaced topology aborts the chain (nullopt).
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = slot.binding;
    slot.root = std::move(root);
    slot.revision = ++m_sourceState.commitSerial;
    m_presentationScheduler->noteCommitted(binding, slot.revision);
    const std::optional<bool> tabsChanged = reconcileSourcePages(slot, admissionSequence);
    if (!tabsChanged.has_value() || !self)
    {
        return std::nullopt;
    }
    SourceSlot* const reconciledSlot = slotFor(binding);
    if (reconciledSlot == nullptr)
    {
        return std::nullopt;
    }
    for (PageEntry& page : reconciledSlot->pages) page.committedRevision = reconciledSlot->revision;
    if (*tabsChanged)
    {
        // Claims must be current before 3D-anchored pages are forwarded their
        // claimed payloads. Selection-level effects (fallback/displacement)
        // are evaluated after commit selection maintenance, never here. A
        // warmed same-shape commit keeps the existing claims untouched.
        recomputeGridClaims();
    }
    forwardSourcePagePayloads(slot);
    if (!self)
    {
        return std::nullopt;
    }
    SourceSlot* const forwardedSlot = slotFor(binding);
    if (forwardedSlot == nullptr)
    {
        return std::nullopt;
    }
    for (const PageEntry& page : std::as_const(forwardedSlot->pages))
    {
        (void)advanceMeasurementGeneration(page.pageId);
    }
    // #854 F3: the same zero-copy committed root/revision reaches every Detached GV
    // hosting a tab of this source, independent of this host's visibility.
    if (!isDetachedHost())
    {
        forwardCommittedRevisionToDetachedHosts(binding);
        if (!self || slotFor(binding) == nullptr)
        {
            return std::nullopt;
        }
    }
    return tabsChanged;
}

std::optional<bool> GraphicsViewer::commitAuthoritativeSourceFrame(SourceSlot& slot, GraphicsFrame&& frame,
                                                                   std::optional<GraphicsSourceRevision>& committed,
                                                                   const std::uint64_t admissionSequence)
{
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = slot.binding;
    const std::optional<bool> tabsChanged = commitAuthoritativeSlotRoot(
        slot, std::make_shared<const GraphicsFrame>(std::move(frame)), admissionSequence);
    if (!tabsChanged.has_value() || !self || slotFor(binding) == nullptr)
    {
        return std::nullopt;
    }
    const SourceSlot& current = *slotFor(binding);
    committed = GraphicsSourceRevision{current.binding, current.revision};
    if (m_sourceState.fileOrigin.has_value() && m_sourceState.fileOrigin->source == binding)
        m_sourceState.fileOrigin.reset();
    const std::vector<QString> removedPages = m_sourceState.removedPages;
    for (const QString& page : removedPages)
    {
        invalidateLiveSource(page);
        if (!self || slotFor(binding) == nullptr)
        {
            return std::nullopt;
        }
    }
    return tabsChanged;
}

void GraphicsViewer::syncActiveViewProjection(SourceSlot& slot, const QString& resourceId, bool syncTabStrip)
{
    m_activeView.root = slot.root != nullptr ? slot.root : std::make_shared<const GraphicsFrame>();
    m_activeView.activeSlot = slot.binding.slot;
    m_activeView.hasActiveSource = slot.root != nullptr;
    activateFrameResource(resourceId);
    if (syncTabStrip)
    {
        // #854 F2b: a projection change re-syncs the attached-tab strip. A
        // warmed same-shape commit passes false and pushes nothing.
        syncAttachedTabStrip();
    }
}

void GraphicsViewer::clearActiveViewProjection()
{
    m_activeView = ActiveViewProjection{};
    setPointerStatusText(QString());
}

void GraphicsViewer::activateSlotResource(SourceSlot& slot, const QString& resourceId, bool syncTabStrip)
{
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = slot.binding;
    const auto [tabId, effectiveId] = resolveTabForResource(slot, resourceId);
    const bool tabChanged = !tabId.isEmpty()
        && (tabId != m_activeView.activeTabId || !m_activeView.hasActiveSource
            || m_activeView.activeSlot != binding.slot);
    if (tabChanged)
    {
        switchActiveTab(slot, tabId);
        if (!self)
        {
            return;
        }
    }
    else if (!tabId.isEmpty())
    {
        m_activeView.activeTabId = tabId;
    }
    else if (m_activeView.activeSlot != binding.slot)
    {
        m_activeView.activeTabId.clear();
        m_pendingTabCameraRestore.reset();
    }
    SourceSlot* const currentSlot = slotFor(binding);
    if (currentSlot == nullptr)
    {
        return;
    }
    // A caller on a warmed commit may skip the strip push only while the tab
    // stays put; an actual tab change always re-syncs it.
    syncActiveViewProjection(*currentSlot, effectiveId, syncTabStrip || tabChanged);
    if (!self)
    {
        return;
    }
    if (tabChanged)
    {
        SourceSlot* const refreshedSlot = slotFor(binding);
        if (refreshedSlot != nullptr)
        {
            if (PageEntry* entry = findTabEntry(*refreshedSlot, tabId))
            {
                loadTabState(*entry);
            }
        }
    }
}

bool GraphicsViewer::activateFirstResource(SourceSlot& slot)
{
    if (slot.root == nullptr) return false;
    const QString id = firstResourceId(*slot.root);
    if (id.isEmpty()) return false;
    activateSlotResource(slot, id);
    return true;
}

std::optional<GraphicsPresentationTarget> GraphicsViewer::presentationTarget(
    const GraphicsSourceRevision revision, const GraphicsResourceKey& key) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    const SourceSlot* slot = slotFor(key.source);
    if (slot == nullptr || slot->root == nullptr || !(revision.source == key.source)
        || slot->revision != revision.revision)
        return std::nullopt;
    const GraphicsFrame& root = *slot->root;
    const auto matches = [&key](const auto& resource) { return resource.descriptor.id == key.resourceId; };
    const bool twoDimensional = std::any_of(root.images().begin(), root.images().end(), matches)
        || std::any_of(root.ranges().begin(), root.ranges().end(), matches);
    const bool threeDimensional = std::any_of(root.pointClouds().begin(), root.pointClouds().end(), matches)
        || std::any_of(root.surfaces().begin(), root.surfaces().end(), matches);
    if (!twoDimensional && !threeDimensional) return std::nullopt;
    GraphicsPresentationTarget target;
    // Exact logical-tab identity: the anchor tab for this resource, the cohort
    // owner for a non-anchor representation, or the active tab when it renders
    // this resource in 3D. A tab-local mode/reset edit fences only that tab.
    const PageEntry* tab = nullptr;
    {
        const auto [ownerTabId, ownerResourceId] = resolveTabForResource(*slot, QString::fromStdString(key.resourceId));
        Q_UNUSED(ownerResourceId);
        tab = ownerTabId.isEmpty() ? nullptr : findTabEntry(*slot, ownerTabId);
        if (tab == nullptr && m_activeView.activeSlot == key.source.slot
            && m_activeView.hasActiveSource && !m_activeView.activeTabId.isEmpty())
        {
            const PageEntry* active = findTabEntry(*slot, m_activeView.activeTabId);
            if (active != nullptr)
            {
                const std::array<std::string, 4> cohort = resolveTabCohort(*slot, *active);
                if (std::find(cohort.begin(), cohort.end(), key.resourceId) != cohort.end())
                {
                    tab = active;
                }
            }
        }
    }
    // In a 3D display mode the active image or range is shown by the VTK surface (derived geometry or a
    // scalar image surface), so its exact target is the 3D render, not the 2D page that is hidden then.
    const bool renderedBy3D = isThreeDimensionalMode()
        && m_activeView.hasActiveSource && m_activeView.activeSlot == key.source.slot
        && QStringView(m_activeView.activeFrameResourceId).compare(
               QUtf8StringView(key.resourceId.data(), key.resourceId.size())) == 0;
    if (renderedBy3D)
    {
        if (const PageEntry* active = activeTabEntry(); active != nullptr)
        {
            tab = active;
        }
    }
    // The public target keeps its exact pre-F2 layout: m_pageId carries the
    // owning tab's page ID (for both kinds) and m_viewGeneration carries that
    // tab's fence token, so a tab-local edit fences only that tab. Without a
    // tab, the viewer-level generation applies with an empty page ID.
    if (tab != nullptr)
    {
        target.m_pageId = tab->pageId;
        target.m_viewGeneration = tab->targetFenceToken;
    }
    else
    {
        target.m_viewGeneration = m_viewGeneration;
    }
    if (twoDimensional && !renderedBy3D)
    {
        target.m_kind = GraphicsPresentationTarget::Kind::Image;
        target.m_serial = m_imageBackend->targetSerial(target.m_pageId);
    }
    else
    {
        target.m_kind = GraphicsPresentationTarget::Kind::Vtk;
        target.m_serial = m_vtkBackend->targetSerial();
    }
    return target;
}

bool GraphicsViewer::observePresentation(const GraphicsSourceRevision revision,
                                         const GraphicsPresentationTarget& target,
                                         GraphicsRenderObserver observer)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!observer) return false;
    const SourceSlot* slot = slotFor(revision.source);
    bool tabStale = false;
    if (!target.m_pageId.isEmpty())
    {
        const PageEntry* entry = slot != nullptr ? findTabEntry(*slot, target.m_pageId) : nullptr;
        tabStale = entry == nullptr || entry->targetFenceToken != target.m_viewGeneration;
    }
    else
    {
        tabStale = target.m_viewGeneration != m_viewGeneration;
    }
    if (slot == nullptr || slot->revision != revision.revision || tabStale)
    {
        observer(GraphicsRenderResult::StaleTarget);
        return true;
    }
    if (!isVisible())
    {
        observer(GraphicsRenderResult::SkippedHidden);
        return true;
    }
    using State = graphics::SourceContributionTracker::TargetState;
    auto adapter = [observer = std::move(observer)](const State state)
    {
        switch (state)
        {
        case State::Painted2D: observer(GraphicsRenderResult::Painted2D); break;
        case State::Rendered3D: observer(GraphicsRenderResult::Rendered3D); break;
        case State::Superseded: observer(GraphicsRenderResult::Superseded); break;
        case State::Cancelled: observer(GraphicsRenderResult::Cancelled); break;
        case State::SkippedHidden: observer(GraphicsRenderResult::SkippedHidden); break;
        case State::StaleTarget: observer(GraphicsRenderResult::StaleTarget); break;
        case State::Pending: break;
        }
    };
    if (target.m_kind == GraphicsPresentationTarget::Kind::Image)
        m_imageBackend->observeTarget(target.m_pageId, target.m_serial, std::move(adapter));
    else
        m_vtkBackend->observeTarget(target.m_serial, std::move(adapter));
    return true;
}

void GraphicsViewer::deliverOutcome(SchedulerItem& item, const GraphicsFrameOutcome outcome,
                                    std::optional<GraphicsSourceRevision> committed,
                                    std::shared_ptr<const GraphicsFrame> root)
{
    deliverSchedulerItemOutcome(item, outcome, std::move(committed), std::move(root));
}

void GraphicsViewer::dispatchSchedulerCancelled(std::vector<SchedulerItem>& items, const GraphicsFrameOutcome outcome,
                                                const char* reason)
{
    // #844 P1-b: every item is delivered exactly once even when a completion
    // handler destroys this viewer mid-loop; delivery touches only item state.
    deliverCancelledSchedulerItems(items, outcome, reason);
}

std::optional<GraphicsFrameOutcome> GraphicsViewer::commitFenceOutcome(const SchedulerItem& item) const
{
    if (m_detachedHostRole.load(std::memory_order_acquire))
    {
        return GraphicsFrameOutcome::Cancelled;
    }
    {
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        if (m_presentationScheduler->isShuttingDown()) return GraphicsFrameOutcome::Cancelled;
    }
    // Clear invalidates work that was already claimed with a separate scene barrier.
    if (item.sceneGeneration != m_presentationScheduler->sceneGeneration())
        return GraphicsFrameOutcome::Cancelled;
    if (item.request.isDocument() && item.request.adoptTopology.empty())
    {
        for (const auto& root : item.request.document)
            if (slotFor(root.source) == nullptr) return GraphicsFrameOutcome::StaleBinding;
    }
    if (slotFor(item.request.source) == nullptr) return GraphicsFrameOutcome::StaleBinding;
    if (!item.request.isRouteCurrent()) return GraphicsFrameOutcome::StaleRoute;
    if (item.request.expectedRevision.has_value())
    {
        const GraphicsSourceRevision& expected = *item.request.expectedRevision;
        const SourceSlot* slot = slotFor(expected.source);
        if (slot == nullptr) return GraphicsFrameOutcome::StaleBinding;
        if (slot->revision != expected.revision) return GraphicsFrameOutcome::RevisionConflict;
    }
    return std::nullopt;
}

void GraphicsViewer::claimItem(SchedulerItem&& item, const bool allowAsync, const bool direct)
{
    const std::uint32_t slot = item.request.source.slot;
    if (m_detachedHostRole.load(std::memory_order_acquire))
    {
        m_presentationScheduler->recordCancelled(slot);
        logPresentationDrop(item, "cancelled", "detached-presentation-host");
        m_presentationScheduler->releaseInFlight(item.admissionSequence);
        deliverOutcome(item, GraphicsFrameOutcome::Cancelled);
        return;
    }
    if (const auto fence = commitFenceOutcome(item))
    {
        switch (*fence)
        {
        case GraphicsFrameOutcome::Cancelled:
            m_presentationScheduler->recordCancelled(slot);
            logPresentationDrop(item, "cancelled", "scene-barrier-or-shutdown");
            break;
        case GraphicsFrameOutcome::StaleBinding:
        case GraphicsFrameOutcome::StaleRoute:
            m_presentationScheduler->recordStaleDiscarded(slot);
            logPresentationDrop(item, "stale-discarded", "binding-or-route-invalidated-before-gui-application");
            break;
        case GraphicsFrameOutcome::RevisionConflict:
            m_presentationScheduler->recordRevisionConflict(slot);
            logPresentationDrop(item, "rejected", "revision-conflict-at-commit");
            break;
        case GraphicsFrameOutcome::Applied:
        case GraphicsFrameOutcome::Superseded:
            break;
        }
        m_presentationScheduler->releaseInFlight(item.admissionSequence);
        deliverOutcome(item, *fence);
        return;
    }
    // Visibility never decides admission or commit: a hidden viewer commits the same data and
    // defers only its rendering and automatic render-dependent analysis until it is shown.
    if (allowAsync && !direct && startLivePresentation(item)) return;
    const QPointer<GraphicsViewer> self(this);
    CommitReceipt receipt = commitItem(item);
    // The claimed item lives on this stack, out of the scheduler's reach: its terminal
    // event is delivered exactly once from item state, even when a commit callback
    // destroyed this viewer (#844).
    deliverSchedulerItemOutcome(item, receipt.applied ? GraphicsFrameOutcome::Applied : GraphicsFrameOutcome::Cancelled,
                                std::move(receipt.committed), std::move(receipt.root));
}

GraphicsViewer::CommitReceipt GraphicsViewer::commitItem(SchedulerItem& item)
{
#ifdef GRAPHICSENGINE_TESTING
    if (m_commitItemHookForTest) m_commitItemHookForTest(item);
#endif
    CommitReceipt receipt;
    const QPointer<GraphicsViewer> self(this);
    // #844: the route is restored on exit only while this viewer survives and still
    // holds this commit's own route; a nested commit restores the outer route.
    const std::shared_ptr<const GraphicsPresentationRouteState> previousRoute = m_applyingRoute;
    const std::shared_ptr<const GraphicsPresentationRouteState> ownRoute =
        item.request.routeToken ? item.request.routeToken->state : nullptr;
    m_applyingRoute = ownRoute;
    const auto restoreRoute = qScopeGuard([self, previousRoute, ownRoute]() {
        if (self && self->m_applyingRoute == ownRoute) self->m_applyingRoute = previousRoute;
    });
    const std::uint32_t slotIndex = item.request.source.slot;
    const std::shared_ptr<const GraphicsFrame> rootBefore = m_activeView.root;
    const bool isDocument = item.request.isDocument();
    receipt.applied = isDocument ? commitDocument(item, receipt.committed)
                                 : commitSourceFrame(item, receipt.committed);
    if (!self) return receipt;
    if (receipt.applied)
    {
        const SourceSlot* slot = slotFor(receipt.committed.has_value() ? receipt.committed->source
                                                                       : item.request.source);
        if (slot != nullptr) receipt.root = slot->root;
        if (isDocument) m_presentationScheduler->markAppliedDocument(item.admissionSequence, item);
        else m_presentationScheduler->markApplied(item.admissionSequence, slotIndex);
    }
    else
    {
        m_presentationScheduler->releaseInFlight(item.admissionSequence);
        logPresentationDrop(item, "skipped", "source-frame-rejected");
    }
    m_presentationScheduler->recordApplied(receipt.applied);
    if (receipt.applied && isDocument)
    {
        // The whole scene is committed: reset the view and record the exact file origin. A hidden
        // viewer resets once it is shown, against the payload it renders then.
        requestViewReset();
        if (!self) return receipt;
        m_sourceState.fileOrigin = receipt.committed;
    }
    if (receipt.applied && m_activeView.hasActiveSource && m_activeView.root != rootBefore
        && (isDocument || m_activeView.activeSlot == slotIndex))
    {
        // Emitted after the data transaction. It reports the committed root, not a paint: a hidden
        // viewer renders that root only when it is shown again.
        GraphicsPrimaryCommit commit;
        commit.change = GraphicsPrimaryChange::Replaced;
        const SourceSlot& active = m_sourceState.sourceSlots[m_activeView.activeSlot];
        commit.snapshot = GraphicsSourceSnapshot{{active.binding, active.revision}, active.descriptor, active.root};
        commit.route = m_applyingRoute;
        emit primaryFrameCommitted(std::move(commit));
    }
    return receipt;
}

bool GraphicsViewer::commitSourceFrame(SchedulerItem& item, std::optional<GraphicsSourceRevision>& committed)
{
    SourceSlot* slotPtr = slotFor(item.request.source);
    if (slotPtr == nullptr) return false;
    SourceSlot& slot = *slotPtr;
    GraphicsFrame& frame = item.request.frame;
    if (!frame.isValid())
    {
        qWarning().noquote() << "[GraphicsFrame] rejected at commit:"
            << QString::fromStdString(frame.validationFailureReason())
            << "frameId=" << QString::fromStdString(frame.metadata().frameId);
        return false;
    }
    const QPointer<GraphicsViewer> self(this);
    const GraphicsSourceBinding binding = slot.binding;
    const std::uint32_t slotIndex = binding.slot;
    const bool wasActive = m_activeView.hasActiveSource && m_activeView.activeSlot == slotIndex;
    if (!m_livePresentationCommitting) ++m_livePresentationEpoch;
    // The private commit owns the GUI analysis flush. A paired Live commit keeps its own result handling.
    // #844 F2: scope guards capture a QPointer, never raw this, because completion
    // callbacks below may destroy this viewer before the guards run.
    const auto flushAnalysis = qScopeGuard([self]()
    {
        if (self && !self->m_livePresentationCommitting) self->flushLiveAnalysisAcrossHosts();
    });
    QElapsedTimer diagnosticTimer;
    if (m_diagnosticsEnabled) diagnosticTimer.start();
    const auto diagnosticFinish = qScopeGuard([self, &diagnosticTimer] {
        if (self && diagnosticTimer.isValid()) self->m_diagnosticApply.add(diagnosticTimer.nsecsElapsed() / 1000);
    });
    beginDisplayUpdate();
    const auto update = qScopeGuard([self] { if (self) self->endDisplayUpdate(); });

    if (wasActive) cancelRangeProjection();
    const bool trackAvailability = wasActive || !m_activeView.hasActiveSource;
    const bool hadPayload = trackAvailability && currentDisplayHasPayload();
    const bool previousHasImage = trackAvailability && currentFrameView().hasValidImage();
    const bool previousHasRange = trackAvailability && currentFrameView().hasValidRangeFrame();
    const bool previousHasPointCloud = trackAvailability && hasPointCloudData();
    const bool previousHasSurfaceMesh = trackAvailability && hasSurfaceMeshPayload();
    const bool previousImageSurface = trackAvailability && currentFrameView().canDeriveImageSurface();
    const bool previousHasIntensity = previousHasRange
        && currentFrameView().hasRangeChannel(RangeFrameChannel::Intensity);
    const bool previousHasConfidence = previousHasRange
        && currentFrameView().hasRangeChannel(RangeFrameChannel::Confidence);
    const QString previousResourceId = m_activeView.activeFrameResourceId;

    // Captured before the authoritative commit: forwarding may activate this slot through
    // the backend's first-page hook, which the selection step below must still observe.
    const bool noActiveBefore = !m_activeView.hasActiveSource;
    const std::optional<bool> tabsChangedResult =
        commitAuthoritativeSourceFrame(slot, std::move(frame), committed, item.admissionSequence);
    if (!tabsChangedResult.has_value() || !self)
    {
        return false;
    }
    SourceSlot* currentSlot = slotFor(binding);
    if (currentSlot == nullptr)
    {
        return false;
    }
    const bool tabsChanged = *tabsChangedResult;

    // Selection: keep the same qualified resource when it is still present, otherwise the first
    // compatible resource of this source; an inactive source never changes the selection.
    // Activation runs backend setters and barrier settlement, so the slot is
    // re-resolved by binding after every activation call below.
    bool becameActive = false;
    if (!m_activeView.hasActiveSource)
    {
        becameActive = activateFirstResource(*currentSlot);
        currentSlot = self ? slotFor(binding) : nullptr;
        if (currentSlot == nullptr)
        {
            return false;
        }
    }
    else if (noActiveBefore && m_activeView.activeSlot == slotIndex)
    {
        // The backend's first-page activation hook (activeSourceChanged) already selected this slot's
        // first page while its pages were installed. The slot still became the active source in this
        // commit, so it takes the same primary path as every later frame of the active source.
        becameActive = true;
    }
    else if (wasActive)
    {
        const auto matches = [&previousResourceId](const auto& resource) {
            return QStringView(previousResourceId).compare(
                QUtf8StringView(resource.descriptor.id.data(), resource.descriptor.id.size())) == 0;
        };
        const GraphicsFrame& root = *currentSlot->root;
        const bool present = std::any_of(root.images().begin(), root.images().end(), matches)
            || std::any_of(root.ranges().begin(), root.ranges().end(), matches)
            || std::any_of(root.pointClouds().begin(), root.pointClouds().end(), matches)
            || std::any_of(root.surfaces().begin(), root.surfaces().end(), matches);
        // A warmed same-shape commit keeps the same tab and strip metadata:
        // only a topology-changing commit re-syncs the attached-tab strip.
        if (present)
        {
            activateSlotResource(*currentSlot, previousResourceId, tabsChanged);
        }
        else
        {
            (void)activateFirstResource(*currentSlot);
        }
        currentSlot = self ? slotFor(binding) : nullptr;
        if (currentSlot == nullptr)
        {
            return false;
        }
    }
    const bool primary = wasActive || becameActive;
    if (primary)
    {
        const QString preferredResource = m_displayMode == GraphicsDisplayMode::Range2D
            ? m_activeView.activeRangeResourceId
            : (m_displayMode == GraphicsDisplayMode::Image2D
                ? m_activeView.activeImageResourceId
                : (!m_activeView.activeImageResourceId.isEmpty() ? m_activeView.activeImageResourceId : m_activeView.activeRangeResourceId));
        if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
        {
            // #854 F2b: the backend active page is the active cell's own page,
            // never the anchor page of a 3D tab's claimed target.
            if (!m_activeView.activeTabId.isEmpty())
            {
                m_imageBackend->setActiveSource(m_activeView.activeTabId);
                if (!self)
                {
                    return false;
                }
            }
        }
        else if (!preferredResource.isEmpty())
        {
            const QString page = pageIdOf(*currentSlot, QStringView(preferredResource));
            if (!page.isEmpty())
            {
                m_imageBackend->setActiveSource(page);
                if (!self)
                {
                    return false;
                }
            }
        }
        currentSlot = slotFor(binding);
        if (currentSlot == nullptr)
        {
            return false;
        }
        m_activeView.hasLiveSurfaceMeshData = false;
        m_activeView.imageSourcePixelText.clear();
    }
    // #854 F2b: after ordinary selection maintenance, apply Grid eligibility
    // fallback/displacement and refresh the attached-tab strip. Only a
    // topology-changing commit re-evaluates; a warmed same-shape commit
    // leaves claims, eligibility and the strip untouched.
    if (tabsChanged)
    {
        evaluateGridAfterTopology();
        currentSlot = self ? slotFor(binding) : nullptr;
        if (currentSlot == nullptr)
        {
            return false;
        }
    }
    for (std::size_t pageIndex = 0;;)
    {
        currentSlot = slotFor(binding);
        if (currentSlot == nullptr || pageIndex >= currentSlot->pages.size())
        {
            break;
        }
        const QString pageId = currentSlot->pages[pageIndex++].pageId;
        refreshLiveAnalysisForSource(pageId);
        if (!self)
        {
            return false;
        }
    }
    currentSlot = self ? slotFor(binding) : nullptr;
    if (currentSlot == nullptr)
    {
        return false;
    }
    if (primary)
    {
        noteViewInput(viewInputSourceId());
        const GraphicsDisplayMode modeBeforeFallback = m_displayMode;
        reconcileDisplayState(false);
        if (!self)
        {
            return false;
        }
        const bool availabilityChanged = previousHasImage != currentFrameView().hasValidImage()
            || previousHasRange != currentFrameView().hasValidRangeFrame()
            || previousHasPointCloud != hasPointCloudData()
            || previousHasSurfaceMesh != hasSurfaceMeshPayload()
            || previousImageSurface != currentFrameView().canDeriveImageSurface();
        const bool rangeChannelAvailabilityChanged = currentFrameView().hasValidRangeFrame()
            && (previousHasIntensity != currentFrameView().hasRangeChannel(RangeFrameChannel::Intensity)
                || previousHasConfidence != currentFrameView().hasRangeChannel(RangeFrameChannel::Confidence));
        if (!hadPayload || availabilityChanged || rangeChannelAvailabilityChanged
            || modeBeforeFallback != m_displayMode)
        {
            m_displayChromePending = true;
        }
    }
    else if (!currentSlot->pages.empty())
    {
        noteViewInput(currentSlot->pages.front().pageId);
    }
    return true;
}

bool GraphicsViewer::commitDocument(SchedulerItem& item, std::optional<GraphicsSourceRevision>& committed)
{
    // Every root was validated at admission and every fence was revalidated at the claim.
    ++m_livePresentationEpoch;
    const QPointer<GraphicsViewer> self(this);
    const auto flushAnalysis = qScopeGuard([self]()
    {
        if (self && !self->m_livePresentationCommitting) self->flushLiveAnalysisAcrossHosts();
    });
    QElapsedTimer diagnosticTimer;
    if (m_diagnosticsEnabled) diagnosticTimer.start();
    const auto diagnosticFinish = qScopeGuard([self, &diagnosticTimer] {
        if (self && diagnosticTimer.isValid()) self->m_diagnosticApply.add(diagnosticTimer.nsecsElapsed() / 1000);
    });
    beginDisplayUpdate();
    const auto update = qScopeGuard([self] { if (self) self->endDisplayUpdate(); });

    const bool hadPayload = currentDisplayHasPayload();
    {
        // Snapshot page identities first: invalidation callbacks may replace the
        // topology, which would invalidate a range-for over the slot vector.
        QVector<QString> pageIds;
        for (const SourceSlot& slot : std::as_const(m_sourceState.sourceSlots))
        {
            if (!slot.active)
            {
                continue;
            }
            for (const PageEntry& page : slot.pages)
            {
                pageIds.push_back(page.pageId);
            }
        }
        for (const QString& pageId : pageIds)
        {
            invalidateLiveSource(pageId);
            if (!self)
            {
                return false;
            }
        }
    }
    // Replace the visible scene in one step; host bindings stay registered. A newer Open that
    // arrived meanwhile keeps its own serial.
    const std::uint64_t openSerial = m_sourceState.fileLoadSerial;
    const bool preserveDynamicSlots = item.request.adoptTopology.empty();
    std::vector<SchedulerItem> adoptCancelled;
    // #844 P1-b: adopt-cancelled items are delivered exactly once on every exit,
    // including early returns after a callback destroyed this viewer.
    const auto deliverAdoptCancelledOnExit = qScopeGuard([&adoptCancelled]() {
        deliverCancelledSchedulerItems(adoptCancelled, GraphicsFrameOutcome::Cancelled,
                                       "source-reregistration");
    });
    if (!item.request.adoptTopology.empty())
    {
        // The topology swap and the scene swap form one transaction on the GUI thread, after every
        // fence and the capacity admission succeeded; validation already ran at submission.
        const auto descriptors = std::static_pointer_cast<std::vector<GraphicsSourceDescriptor>>(
            item.request.documentContext);
        std::vector<QString> ids;
        QHash<QString, QString> titles;
        if (descriptors == nullptr || !validateSources(*descriptors, ids, titles)
            || !replaceTopology(*descriptors, ids, titles, adoptCancelled))
            return false;
        for (std::size_t index = 0; index < item.request.document.size() && index + 1U < m_sourceState.sourceSlots.size(); ++index)
            item.request.document[index].source = m_sourceState.sourceSlots[index + 1U].binding;
        item.request.source = m_sourceState.sourceSlots.front().binding;
        item.request.adoptTopology.clear();
        item.request.documentContext.reset();
    }
    const std::uint64_t serialBeforeReset = m_sourceState.fileLoadSerial;
    const std::uint64_t generationBeforeReset = m_presentationGeneration;
    if (!resetScenePayload(preserveDynamicSlots))
    {
        return false;
    }
    if (m_sourceState.fileLoadSerial != serialBeforeReset + 1U
        || m_presentationGeneration != generationBeforeReset)
    {
        // #844 P1-a: a reentrant reset/replacement/load overtook this document
        // commit during the reset. Abort without restoring the serial (the newer
        // operation owns it) and without installing this document's roots.
        return false;
    }
    m_sourceState.fileLoadSerial = openSerial;
    std::vector<GraphicsSourceBinding> preservedDynamicBindings;
    if (preserveDynamicSlots)
    {
        for (const SourceSlot& slot : m_sourceState.sourceSlots)
        {
            if (slot.active && slot.dynamic)
            {
                preservedDynamicBindings.push_back(slot.binding);
            }
        }
    }
    m_presentationScheduler->resetCommittedRevisionsExcept(preservedDynamicBindings);
    reserveContributionBuffers();
    if (!self)
    {
        return false;
    }
    for (auto& root : item.request.document)
    {
        SourceSlot* slot = slotFor(root.source);
        if (slot == nullptr) continue;
        // The item keeps its own handles: the scheduler attributes retained bytes per root from them.
        const std::optional<bool> committedRoot = commitAuthoritativeSlotRoot(
            *slot, std::make_shared<const GraphicsFrame>(root.frame), item.admissionSequence);
        if (!committedRoot.has_value() || !self)
        {
            return false;
        }
    }
    if (!item.request.document.empty())
        if (const SourceSlot* anchor = slotFor(item.request.document.front().source); anchor != nullptr)
            committed = GraphicsSourceRevision{anchor->binding, anchor->revision};
    // The active selection is viewer state: reopen selects the first eligible resource in descriptor order.
    {
        QVector<GraphicsSourceBinding> slotBindings;
        for (const SourceSlot& slot : std::as_const(m_sourceState.sourceSlots))
        {
            if (!slot.active)
            {
                continue;
            }
            slotBindings.push_back(slot.binding);
        }
        for (const GraphicsSourceBinding& slotBinding : slotBindings)
        {
            SourceSlot* const slot = slotFor(slotBinding);
            if (slot == nullptr) continue;
            const bool activated = activateFirstResource(*slot);
            if (!self)
            {
                return false;
            }
            if (activated) break;
        }
    }
    if (m_activeView.hasActiveSource && m_activeView.activeSlot < m_sourceState.sourceSlots.size()
        && m_sourceState.sourceSlots[m_activeView.activeSlot].active)
    {
        const SourceSlot& active = m_sourceState.sourceSlots[m_activeView.activeSlot];
        const QString preferred = m_displayMode == GraphicsDisplayMode::Range2D
            ? m_activeView.activeRangeResourceId
            : (!m_activeView.activeImageResourceId.isEmpty() ? m_activeView.activeImageResourceId : m_activeView.activeRangeResourceId);
        if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid && !m_activeView.activeTabId.isEmpty())
        {
            m_imageBackend->setActiveSource(m_activeView.activeTabId);
        }
        else if (!preferred.isEmpty())
        {
            const QString page = pageIdOf(active, QStringView(preferred));
            if (!page.isEmpty()) m_imageBackend->setActiveSource(page);
        }
    }
    if (!self)
    {
        return false;
    }
    evaluateGridAfterTopology();
    if (!self)
    {
        return false;
    }
    m_activeView.imageSourcePixelText.clear();
    {
        QVector<QString> pageIds;
        for (const SourceSlot& slot : std::as_const(m_sourceState.sourceSlots))
        {
            if (!slot.active)
            {
                continue;
            }
            for (const PageEntry& page : slot.pages)
            {
                pageIds.push_back(page.pageId);
            }
        }
        for (const QString& pageId : pageIds)
        {
            refreshLiveAnalysisForSource(pageId);
            if (!self)
            {
                return false;
            }
        }
    }
    noteViewInput(viewInputSourceId());
    reconcileDisplayState(false);
    if (!self)
    {
        return false;
    }
    (void)hadPayload;
    m_displayChromePending = true;
    dispatchSchedulerCancelled(adoptCancelled, GraphicsFrameOutcome::Cancelled, "source-reregistration");
    return self != nullptr && m_activeView.hasActiveSource;
}

GraphicsFrameView GraphicsViewer::currentFrameView() const
{
    GraphicsFrameView view;

    for (const auto& image : m_activeView.root->images())
        if (QStringView(m_activeView.activeImageResourceId).compare(QUtf8StringView(image.descriptor.id.data(), image.descriptor.id.size())) == 0)
        { view.nativeImage = image.payload; break; }
    for (const auto& range : m_activeView.root->ranges())
        if (QStringView(m_activeView.activeRangeResourceId).compare(QUtf8StringView(range.descriptor.id.data(), range.descriptor.id.size())) == 0)
        { view.rangeFrame = std::shared_ptr<const RangeFrame>(m_activeView.root, &range.payload); break; }
    return view;
}
void GraphicsViewer::activateFrameResource(const QString& resourceId)
{
    if (m_activeView.root->images().empty() && m_activeView.root->ranges().empty()
        && m_activeView.root->pointClouds().empty() && m_activeView.root->surfaces().empty())
    {
        return;
    }

    const auto findById = [&resourceId](const auto& resources)
        -> const typename std::decay_t<decltype(resources)>::value_type*
    {
        const auto it = std::find_if(resources.begin(), resources.end(), [&resourceId](const auto& resource)
        {
            return QStringView(resourceId).compare(
                QUtf8StringView(resource.descriptor.id.data(), resource.descriptor.id.size())) == 0;
        });
        return it == resources.end() ? nullptr : &*it;
    };
    const GraphicsImageResource* image = findById(m_activeView.root->images());
    const GraphicsRangeResource* range = findById(m_activeView.root->ranges());
    const GraphicsPointCloudResource* cloud = findById(m_activeView.root->pointClouds());
    const GraphicsSurfaceResource* surface = findById(m_activeView.root->surfaces());
    if (image == nullptr && range == nullptr && cloud == nullptr && surface == nullptr)
    {
        return;
    }

    std::string_view groupId;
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
            m_activeView.root->ranges().begin(), m_activeView.root->ranges().end(), [&targetId](const auto& resource)
            {
                return resource.descriptor.id == targetId;
            });
        if (target != m_activeView.root->ranges().end())
        {
            range = &*target;
            inheritGroup(range);
        }
    }
    if (range != nullptr && image == nullptr)
    {
        const auto registered = std::find_if(
            m_activeView.root->images().begin(), m_activeView.root->images().end(), [range](const auto& resource)
            {
                return resource.descriptor.registeredResourceId == range->descriptor.id;
            });
        if (registered != m_activeView.root->images().end())
        {
            image = &*registered;
            inheritGroup(image);
        }
    }

    // F2a: pin the active tab's own anchor kind and prefer retained cohort
    // representatives for other 3D kinds over the array-order first match.
    PageEntry* activeTab = nullptr;
    if (m_activeView.activeSlot < m_sourceState.sourceSlots.size())
    {
        SourceSlot& activeSlot = m_sourceState.sourceSlots[m_activeView.activeSlot];
        if (PageEntry* tab = findTabEntry(activeSlot, m_activeView.activeTabId))
        {
            activeTab = tab;
            const auto findPinned = [&tab](const auto& resources)
                -> const typename std::decay_t<decltype(resources)>::value_type*
            {
                const auto it = std::find_if(resources.begin(), resources.end(),
                    [&tab](const auto& resource) { return resource.descriptor.id == tab->resourceId; });
                return it == resources.end() ? nullptr : &*it;
            };
            switch (tab->anchorKind)
            {
            case DataTabAnchorKind::Image:
                if (const auto* pinned = findPinned(m_activeView.root->images())) image = pinned;
                break;
            case DataTabAnchorKind::Range:
                if (const auto* pinned = findPinned(m_activeView.root->ranges())) range = pinned;
                break;
            case DataTabAnchorKind::PointCloud:
                if (const auto* pinned = findPinned(m_activeView.root->pointClouds())) cloud = pinned;
                break;
            case DataTabAnchorKind::Surface:
                if (const auto* pinned = findPinned(m_activeView.root->surfaces())) surface = pinned;
                break;
            }
            const auto findRepresentative = [&activeSlot, &groupId](DataTabAnchorKind kind, const auto& resources)
                -> const typename std::decay_t<decltype(resources)>::value_type*
            {
                if (groupId.empty()) return nullptr;
                const std::string* repId = nullptr;
                for (const auto& [key, rep] : activeSlot.cohortRepresentatives)
                {
                    if (std::string_view(key.first) == groupId && key.second == static_cast<int>(kind))
                    {
                        repId = &rep;
                        break;
                    }
                }
                if (repId == nullptr) return nullptr;
                const auto it = std::find_if(resources.begin(), resources.end(),
                    [&repId](const auto& resource) { return resource.descriptor.id == *repId; });
                return it == resources.end() ? nullptr : &*it;
            };
            if (tab->anchorKind != DataTabAnchorKind::PointCloud && cloud == nullptr)
            {
                if (const auto* pinned = findRepresentative(DataTabAnchorKind::PointCloud, m_activeView.root->pointClouds()))
                    cloud = pinned;
            }
            if (tab->anchorKind != DataTabAnchorKind::Surface && surface == nullptr)
            {
                if (const auto* pinned = findRepresentative(DataTabAnchorKind::Surface, m_activeView.root->surfaces()))
                    surface = pinned;
            }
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
            return std::string_view(resource.descriptor.groupId) == groupId;
        });
        return it == resources.end() ? nullptr : &*it;
    };
    if (image == nullptr) image = chooseGroup(m_activeView.root->images());
    if (range == nullptr) range = chooseGroup(m_activeView.root->ranges());
    if (cloud == nullptr) cloud = chooseGroup(m_activeView.root->pointClouds());
    if (surface == nullptr) surface = chooseGroup(m_activeView.root->surfaces());

    // Reassigning the same ID every frame would allocate a fresh QString;
    // keep the existing string when the resolved ID is unchanged.
    const auto assignResourceId = [](QString& target, const auto* resource)
    {
        if (resource == nullptr)
        {
            target.clear();
            return;
        }
        const std::string& id = resource->descriptor.id;
        if (QStringView(target).compare(QUtf8StringView(id.data(), id.size())) != 0)
        {
            target = QString::fromStdString(id);
        }
    };
    m_activeView.activeFrameResourceId = resourceId;
    assignResourceId(m_activeView.activeImageResourceId, image);
    assignResourceId(m_activeView.activeRangeResourceId, range);
    assignResourceId(m_activeView.activePointCloudResourceId, cloud);
    assignResourceId(m_activeView.activeSurfaceResourceId, surface);
    m_activeView.pointCloudData = cloud
        ? std::shared_ptr<const PointCloudData>(m_activeView.root, &cloud->payload) : nullptr;
    m_activeView.surfaceMeshData = surface
        ? std::shared_ptr<const SurfaceMeshData>(m_activeView.root, &surface->payload) : nullptr;
    m_activeView.rangeInitialView = range ? range->initialView : std::nullopt;
    // A range-derived cloud uses its source range's view, as Surface3D does.
    m_activeView.pointCloudInitialView = cloud ? cloud->initialView : m_activeView.rangeInitialView;
    m_activeView.surfaceInitialView = surface ? surface->initialView
        : m_activeView.rangeInitialView;
    m_activeView.pointCloudPointCount = m_activeView.pointCloudData != nullptr
        ? m_activeView.pointCloudData->xyz.size() / 3U : 0U;
    m_activeView.surfaceMeshPointCount = m_activeView.surfaceMeshData != nullptr
        ? m_activeView.surfaceMeshData->xyz.size() / 3U : 0U;
    m_activeView.surfaceMeshTriangleCount = m_activeView.surfaceMeshData != nullptr
        ? m_activeView.surfaceMeshData->triangles.size() / 3U : 0U;
    if (activeTab != nullptr)
    {
        const auto assignTabResourceId = [](std::string& target, const QString& value)
        {
            if (QStringView(value).compare(QUtf8StringView(target.data(), target.size())) != 0)
            {
                target = value.toStdString();
            }
        };
        assignTabResourceId(activeTab->imageResourceId, m_activeView.activeImageResourceId);
        assignTabResourceId(activeTab->rangeResourceId, m_activeView.activeRangeResourceId);
        assignTabResourceId(activeTab->pointCloudResourceId, m_activeView.activePointCloudResourceId);
        assignTabResourceId(activeTab->surfaceResourceId, m_activeView.activeSurfaceResourceId);
    }
}

void GraphicsViewer::beginPresentationShutdown()
{
    const bool workerCall = QThread::currentThread() != thread();
    std::vector<SchedulerItem> cancelled;
    {
        if (!enterIngressCall(workerCall))
        {
            return; // Destruction already performs the shutdown.
        }
        const auto exitCall = qScopeGuard([this, workerCall]() { exitIngressCall(workerCall); });
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        if (m_presentationScheduler->isShuttingDown())
        {
            return;
        }
        m_presentationScheduler->shutdown(cancelled);
        ++m_presentationGeneration;
    }
    // Terminal events run on the shutdown caller, outside every lock and ingress
    // guard; delivery touches only item-owned state, so a handler destroying this
    // viewer cannot stop the remaining items from being delivered (#844 P1-b).
    deliverCancelledSchedulerItems(cancelled, GraphicsFrameOutcome::Cancelled, "shutdown");
}

GraphicsPresentationStats GraphicsViewer::presentationStats() const
{
    const bool workerCall = QThread::currentThread() != thread();
    if (!enterIngressCall(workerCall))
    {
        return {};
    }
    const auto exitCall = qScopeGuard([this, workerCall]() { exitIngressCall(workerCall); });
    auto stats = m_presentationScheduler->stats();
    stats.painted = m_paintCounters->paintedFrames();
    stats.rendered = m_paintCounters->renderedFrames();
    stats.paintCalls = m_paintCounters->paintCalls();
    return stats;
}

GraphicsPresentationConfigState GraphicsViewer::presentationConfigState() const
{
    const bool workerCall = QThread::currentThread() != thread();
    if (!enterIngressCall(workerCall))
    {
        return {};
    }
    const auto exitCall = qScopeGuard([this, workerCall]() { exitIngressCall(workerCall); });
    return m_presentationScheduler->configState();
}

void GraphicsViewer::resetPresentationStats()
{
    const bool workerCall = QThread::currentThread() != thread();
    if (!enterIngressCall(workerCall))
    {
        return;
    }
    const auto exitCall = qScopeGuard([this, workerCall]() { exitIngressCall(workerCall); });
    m_presentationScheduler->resetStats();
}

QVector<GraphicsViewer::LiveCalculation> GraphicsViewer::liveCalculationsForFrame(
    const GraphicsSourceBinding& source, const GraphicsFrame& root) const
{
    QVector<LiveCalculation> jobs;
    const SourceSlot* slot = slotFor(source);
    if (slot == nullptr) return jobs;
    // #854 F3: calculation eligibility is per Presentation Host visibility. The
    // Authoritative Source Owner collects every enabled valid binding across itself
    // and its Detached GVs; each job captures its owning tab's inputs immutably.
    const GraphicsViewer* self = this;
    std::vector<const GraphicsViewer*> hosts{self};
    if (!isDetachedHost())
    {
        for (const QPointer<GraphicsViewer>& host : std::as_const(m_detachedHosts))
        {
            if (host != nullptr)
            {
                hosts.push_back(host.data());
            }
        }
    }
    for (const GraphicsViewer* host : hosts)
    {
        if (!host->isVisible())
        {
            continue;
        }
        const SourceSlot* const hostSlot = host->slotFor(source);
        if (hostSlot == nullptr)
        {
            continue;
        }
        for (const auto& binding : host->m_liveAnalysisBindings)
        {
            if (!binding.live || !host->liveBindingAvailable(binding)) continue;
            QString resourceId;
            const auto matches = [this, &hostSlot, &binding](const QString& id, const std::size_t count)
            {
                return binding.sourceId == pageIdOf(*hostSlot, id)
                    || (hostSlot->binding.slot == 0U && binding.sourceId == QStringLiteral("__default__") && count == 1);
            };
            if (binding.sourceKind == AnalysisSourceKind::Image)
            {
                for (const auto& image : root.images())
                    if (matches(QString::fromStdString(image.descriptor.id), root.images().size()))
                        resourceId = QString::fromStdString(image.descriptor.id);
            }
            else
            {
                for (const auto& range : root.ranges())
                    if (matches(QString::fromStdString(range.descriptor.id), root.ranges().size())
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
                job.request.region.width = job.request.region.height = 0;
            }
            else if (job.request.region.id != 0)
            {
                const auto regions = host->m_imageBackend->analysisRegions(binding.sourceId);
                const auto found = std::find_if(regions.cbegin(), regions.cend(), [&](const AnalysisRegion& region)
                    { return region.id == job.request.region.id; });
                if (found == regions.cend()) continue;
                job.request.region = *found;
                job.request.region.sourceId = binding.sourceId;
            }
            job.tabId = binding.sourceId;
            job.sourceBinding = source;
            job.sourceRevision = slot->revision;
            job.regionEpoch = binding.regionEpoch;
            job.requestGeneration = binding.requestGeneration;
            job.sourceEpoch = binding.sourceEpoch;
            job.sourceRegistryEpoch = binding.sourceRegistryEpoch;
            job.lengthUnit = host->tabLengthDisplayUnit(binding.sourceId);
            job.owningHost = const_cast<GraphicsViewer*>(host);
            if (const PageEntry* entry = findTabEntry(*hostSlot, binding.sourceId); entry != nullptr)
            {
                job.hasTab = true;
                job.tabGeneration = entry->tabGeneration;
                job.hostBindingGeneration = entry->hostBindingGeneration;
                job.expectedMeasurementGeneration = host->measurementGeneration(binding.sourceId) + 1;
            }
            jobs.push_back(std::move(job));
        }
    }
    return jobs;
}

bool GraphicsViewer::startLivePresentation(SchedulerItem& item)
{
    // #854 F3: a hidden Originating GV never suppresses Live calculation for a tab
    // on a visible Detached GV (and vice versa); per-host visibility is applied by
    // liveCalculationsForFrame, so an empty eligible set still commits directly.
    if (item.request.isDocument() || !item.request.frame.isValid() || m_livePresentationWork)
        return false;
    if (liveCalculationsForFrame(item.request.source, item.request.frame).isEmpty()) return false;
    auto work = std::make_unique<LivePresentationWork>();
    work->root = std::make_shared<GraphicsFrame>(std::move(item.request.frame));
    work->item = std::move(item);
    work->hadLiveAnalysis = true;
    work->epoch = m_livePresentationEpoch;
    work->serial = ++m_livePresentationSerial;
    work->diagnosticEpoch = m_diagnosticsEnabled ? m_diagnosticEpoch : 0;
    work->elapsed.start();
    m_presentationScheduler->retainAnalysis(*work->root, work->item.admissionSequence);
    {
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        m_presentationScheduler->pause();
    }
    m_livePresentationWork = std::move(work);
    calculateLivePresentation();
    return true;
}

void GraphicsViewer::calculateLivePresentation()
{
    auto& work = *m_livePresentationWork;
    work.revision = m_livePresentationRevision;
    auto jobs = liveCalculationsForFrame(work.item.request.source, *work.root);
    if (jobs.isEmpty())
    {
        finishLivePresentationCalculation({});
        return;
    }
    work.hadLiveAnalysis = true;
    const auto root = std::shared_ptr<const GraphicsFrame>(work.root);
    const bool diagnostics = m_diagnosticsEnabled;
    const quint64 diagnosticEpoch = m_diagnosticEpoch;
    // This lambda owns its input and configuration and never accesses a widget or engine.
    // Each job carries its own tab's length unit, captured before dispatch.
    m_liveAnalysisWatcher.setFuture(QtConcurrent::run(&m_liveAnalysisPool,
        [root, jobs = std::move(jobs), diagnostics, diagnosticEpoch]() mutable
    {
        for (auto& job : jobs)
        {
            QElapsedTimer elapsed;
            if (diagnostics) elapsed.start();
            try
            {
                auto snapshot = MeasurementSnapshot::fromGraphicsFrame(root, job.resourceId,
                    *job.request.sourceKind, job.request.region.sourceId, job.request.rangeChannel);
                if (snapshot)
                    job.data = calculateSnapshotAnalysisDataset(*snapshot, job.request, job.lengthUnit, true);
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

bool GraphicsViewer::liveJobCurrent(const LiveCalculation& job, const LiveAnalysisBinding& binding,
                                    const bool postCommit,
                                    const std::optional<GraphicsSourceRevision>& committed) const
{
    // #854 F3: epochs, tab state and measurement generations are the owning host's.
    const GraphicsViewer* const host = job.owningHost != nullptr ? job.owningHost.data() : this;
    if (binding.bindingId != job.bindingId || binding.sourceId != job.tabId
        || binding.regionEpoch != job.regionEpoch
        || binding.requestGeneration != job.requestGeneration
        || binding.sourceEpoch != job.sourceEpoch
        || binding.sourceRegistryEpoch != job.sourceRegistryEpoch
        || binding.sourceEpoch != host->m_sourceState.liveSourceEpochs.value(binding.sourceId, 0)
        || binding.regionEpoch != host->m_sourceState.liveRegionEpochs.value(binding.request.region.key(), 0)
        || binding.sourceRegistryEpoch != host->m_sourceState.liveSourceRegistryEpoch)
    {
        return false;
    }
    const SourceSlot* slot = host->slotFor(job.sourceBinding);
    if (slot == nullptr)
    {
        return false;
    }
    if (job.hasTab)
    {
        const PageEntry* entry = findTabEntry(*slot, job.tabId);
        if (entry == nullptr || entry->tabGeneration != job.tabGeneration
            || entry->hostBindingGeneration != job.hostBindingGeneration
            || host->tabLengthDisplayUnit(job.tabId) != job.lengthUnit)
        {
            return false;
        }
    }
    else if (host->m_displayOptions.lengthDisplayUnit != job.lengthUnit)
    {
        return false;
    }
    if (postCommit)
    {
        if (!committed.has_value() || committed->source != job.sourceBinding
            || committed->revision <= job.sourceRevision)
        {
            return false;
        }
        if (job.hasTab && host->measurementGeneration(job.tabId) != job.expectedMeasurementGeneration)
        {
            return false;
        }
    }
    else if (slot->revision != job.sourceRevision)
    {
        return false;
    }
    return true;
}

std::vector<std::tuple<GraphicsViewer::LiveBarrierKey, GraphicsPresentationTarget, QPointer<GraphicsViewer>>>
GraphicsViewer::liveBarrierTargets(const GraphicsSourceRevision& committed,
                                   const std::shared_ptr<const GraphicsFrame>& root) const
{
    std::vector<std::tuple<LiveBarrierKey, GraphicsPresentationTarget, QPointer<GraphicsViewer>>> targets;
    if (root == nullptr)
    {
        return targets;
    }
    const SourceSlot* slot = slotFor(committed.source);
    if (slot == nullptr || slot->root == nullptr || slot->revision != committed.revision)
    {
        return targets;
    }
    // #854 F3: collect actual render-eligible targets across the Originating GV and
    // every visible Detached GV; hiding one host never enters another host's targets.
    std::vector<const GraphicsViewer*> hosts{this};
    if (!isDetachedHost())
    {
        for (const QPointer<GraphicsViewer>& host : std::as_const(m_detachedHosts))
        {
            if (host != nullptr)
            {
                hosts.push_back(host.data());
            }
        }
    }
    for (const GraphicsViewer* host : hosts)
    {
        if (!host->isVisible())
        {
            continue;
        }
        const SourceSlot* const hostSlot = host->slotFor(committed.source);
        if (hostSlot == nullptr || hostSlot->root == nullptr || hostSlot->revision != committed.revision)
        {
            continue;
        }
        const auto appendTarget = [&targets, host](LiveBarrierKey key, GraphicsPresentationTarget target) {
            const auto duplicate = std::any_of(targets.begin(), targets.end(),
                                               [&key](const auto& item) { return std::get<0>(item) == key; });
            if (!duplicate)
            {
                targets.emplace_back(std::move(key), std::move(target), QPointer<GraphicsViewer>(const_cast<GraphicsViewer*>(host)));
            }
        };
        if (host->m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
        {
            for (const GridClaim& claim : host->m_gridClaimsInStripOrder)
            {
                if (!(claim.target.binding == committed.source))
                {
                    continue;
                }
                const PageEntry* entry = findTabEntry(*hostSlot, claim.tabId);
                if (entry == nullptr)
                {
                    continue;
                }
                GraphicsPresentationTarget target;
                target.m_kind = GraphicsPresentationTarget::Kind::Image;
                target.m_pageId = claim.tabId;
                target.m_serial = host->m_imageBackend->targetSerial(claim.tabId);
                target.m_viewGeneration = entry->targetFenceToken;
                appendTarget(LiveBarrierKey{entry->pageId, entry->tabGeneration,
                                            entry->hostBindingGeneration,
                                            claim.tabId + QStringLiteral("/") + QString::fromStdString(claim.target.resourceId)},
                             target);
            }
            continue;
        }
        if (!host->m_activeView.hasActiveSource || host->m_activeView.activeSlot != committed.source.slot
            || host->m_activeView.activeTabId.isEmpty())
        {
            continue;
        }
        const PageEntry* entry = findTabEntry(*hostSlot, host->m_activeView.activeTabId);
        if (entry == nullptr || host->m_activeView.activeFrameResourceId.isEmpty())
        {
            continue;
        }
        const auto target = host->presentationTarget(committed,
            GraphicsResourceKey{committed.source, host->m_activeView.activeFrameResourceId.toStdString()});
        if (!target.has_value())
        {
            continue;
        }
        appendTarget(LiveBarrierKey{entry->pageId, entry->tabGeneration, entry->hostBindingGeneration,
                                    entry->pageId + QStringLiteral("/") + host->m_activeView.activeFrameResourceId},
                     *target);
    }
    return targets;
}

void GraphicsViewer::settleLiveBarrierTarget(const std::shared_ptr<LiveBarrierState>& barrier,
                                             const std::uint64_t serial, const LiveBarrierKey& key)
{
    if (!barrier)
    {
        return;
    }
    barrier->pending.erase(key);
    maybeResumeLiveBarrier(barrier, serial);
}

void GraphicsViewer::settleLiveBarrierTargetsForTab(const QString& tabId)
{
    if (isDetachedHost() && (!m_livePresentationWork || !m_livePresentationWork->barrier))
    {
        if (GraphicsViewer* const owner = m_authoritativeOwner.data(); owner != nullptr)
        {
            owner->settleLiveBarrierTargetsForTab(tabId);
            return;
        }
    }
    if (!m_livePresentationWork || !m_livePresentationWork->barrier || tabId.isEmpty())
    {
        return;
    }
    const auto barrier = m_livePresentationWork->barrier;
    const std::uint64_t serial = m_livePresentationWork->serial;
    std::vector<LiveBarrierKey> affected;
    for (const LiveBarrierKey& key : barrier->pending)
    {
        if (key.tabId == tabId)
        {
            affected.push_back(key);
        }
    }
    for (const LiveBarrierKey& key : affected)
    {
        settleLiveBarrierTarget(barrier, serial, key);
    }
}

void GraphicsViewer::maybeResumeLiveBarrier(const std::shared_ptr<LiveBarrierState>& barrier,
                                            const std::uint64_t serial)
{
    if (!barrier || !barrier->registrationComplete || !barrier->pending.empty() || barrier->settled)
    {
        return;
    }
    if (!m_livePresentationWork || m_livePresentationWork->serial != serial)
    {
        return;
    }
    barrier->settled = true;
    if (!m_livePresentationWork->hadLiveAnalysis)
    {
        finishLivePresentation(true);
        return;
    }
    m_livePresentationLastCostUs = m_livePresentationWork->elapsed.nsecsElapsed() / 1000;
    if (m_diagnosticsEnabled && m_livePresentationWork->diagnosticEpoch == m_diagnosticEpoch)
        m_diagnosticLivePresentation.add(m_livePresentationLastCostUs);
    bool anyLive = false;
    for (const GraphicsViewer* const host : liveParticipantHosts())
    {
        if (std::any_of(host->m_liveAnalysisBindings.cbegin(), host->m_liveAnalysisBindings.cend(),
                        [](const LiveAnalysisBinding& binding) { return binding.live; }))
        {
            anyLive = true;
            break;
        }
    }
    if (!anyLive)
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
}

void GraphicsViewer::finishLivePresentationCalculation(QVector<LiveCalculation> jobs)
{
    if (!m_livePresentationWork) return;
    auto& work = *m_livePresentationWork;
    if (m_diagnosticsEnabled)
        for (const auto& job : jobs)
            if (job.diagnosticEpoch == m_diagnosticEpoch) m_diagnosticLiveAnalysis.add(job.cpuWallUs);
    // Re-validate every fence at the commit point; clear, re-registration, route and revision may have moved.
    const std::optional<GraphicsFrameOutcome> fence = commitFenceOutcome(work.item);
    // Visibility is not a fence: a ticket that is still valid commits even if the viewer was hidden
    // while its analysis ran.
    const bool cancelled = fence == GraphicsFrameOutcome::Cancelled || work.epoch != m_livePresentationEpoch;
    if (cancelled || fence.has_value())
    {
        const GraphicsFrameOutcome outcome = cancelled ? GraphicsFrameOutcome::Cancelled : *fence;
        const std::uint32_t slot = work.item.request.source.slot;
        m_presentationScheduler->releaseAnalysis(*work.root);
        work.item.request.frame = std::move(*work.root);
        switch (outcome)
        {
        case GraphicsFrameOutcome::Cancelled:
            m_presentationScheduler->recordCancelled(slot);
            break;
        case GraphicsFrameOutcome::StaleBinding:
        case GraphicsFrameOutcome::StaleRoute:
            m_presentationScheduler->recordStaleDiscarded(slot);
            break;
        case GraphicsFrameOutcome::RevisionConflict:
            m_presentationScheduler->recordRevisionConflict(slot);
            break;
        case GraphicsFrameOutcome::Applied:
        case GraphicsFrameOutcome::Superseded:
            break;
        }
        logPresentationDrop(work.item, outcome == GraphicsFrameOutcome::Cancelled ? "cancelled" : "stale-discarded",
                            "live-presentation-invalidated-before-commit");
        work.applied = true; // The terminal outcome is already recorded.
        m_presentationScheduler->releaseInFlight(work.item.admissionSequence);
        const auto serial = work.serial;
        SchedulerItem done = std::move(work.item);
        deliverOutcome(done, outcome);
        if (m_livePresentationWork && m_livePresentationWork->serial == serial)
            finishLivePresentation(false);
        return;
    }
    // Completion-time freshness classification: a job whose tab, ROI, unit,
    // channel or Live request changed in flight is stale, not a failure. It
    // neither cancels this commit nor touches its binding; sibling jobs stay valid.
    std::set<QUuid> staleBindings;
    for (const LiveCalculation& job : jobs)
    {
        GraphicsViewer* owningHost = nullptr;
        const LiveAnalysisBinding* const binding = findLiveBinding(job.bindingId, &owningHost);
        if (binding == nullptr
            || !liveJobCurrent(job, *binding, false, std::nullopt))
        {
            staleBindings.insert(job.bindingId);
        }
    }

    m_presentationScheduler->releaseAnalysis(*work.root);
    work.item.request.frame = std::move(*work.root);
    const auto serial = work.serial;
    SchedulerItem item = std::move(work.item);
    const QPointer<GraphicsViewer> self(this);
    m_livePresentationCommitting = true;
    CommitReceipt receipt = commitItem(item);
    // #844: the claimed item lives on this stack. Every exit before the normal
    // Applied/Cancelled delivery below (including one where a commit, analysis or
    // barrier callback destroyed this viewer) still delivers its terminal exactly
    // once from item state; the normal delivery moves the handler out first.
    const auto deliverOnEarlyExit = qScopeGuard([&item, &receipt]() {
        deliverSchedulerItemOutcome(item,
                                    receipt.applied ? GraphicsFrameOutcome::Applied : GraphicsFrameOutcome::Cancelled,
                                    receipt.committed, receipt.root);
    });
    if (!self) return;
    m_livePresentationCommitting = false;
    const bool applied = receipt.applied;
    for (const auto& job : jobs)
    {
        GraphicsViewer* owningHost = nullptr;
        LiveAnalysisBinding* const binding = findLiveBinding(job.bindingId, &owningHost);
        if (binding == nullptr || owningHost == nullptr)
        {
            if (m_diagnosticsEnabled) ++m_liveAnalysisSkipped;
            continue;
        }
        // Publication-time revalidation against the committed source revision.
        const bool current = staleBindings.count(job.bindingId) == 0
            && liveJobCurrent(job, *binding, applied, receipt.committed);
        if (!current)
        {
            // Stale output never publishes, clears a newer refresh, disables the
            // binding or mutates another tab. Its pending refresh is retained
            // for the flush below (visible) or the reveal flow (hidden).
            if (m_diagnosticsEnabled) ++m_liveAnalysisSkipped;
            continue;
        }
        binding->refreshPending = false;
        if (!binding->live || !owningHost->liveBindingAvailable(*binding))
        {
            if (m_diagnosticsEnabled) ++m_liveAnalysisSkipped;
            continue;
        }
        if (job.data && applied)
            owningHost->applyLiveAnalysisDataset(*binding, job.request, *job.data,
                                                 owningHost->measurementGeneration(binding->sourceId));
        else
        {
            // Genuine missing dataset, or a rejected commit: preserve the last
            // data, but do not advertise it as a current Live result.
            binding->live = false;
            if (m_diagnosticsEnabled) ++m_liveAnalysisSkipped;
        }
        if (!self) return;
    }
    refreshLiveAnalysisAvailabilityAcrossHosts();
    if (!m_livePresentationWork || m_livePresentationWork->serial != serial) return;
    bool anyParticipantVisible = isVisible();
    if (!anyParticipantVisible)
    {
        for (const GraphicsViewer* const host : liveParticipantHosts())
        {
            if (host->isVisible())
            {
                anyParticipantVisible = true;
                break;
            }
        }
    }
    if (applied && anyParticipantVisible)
    {
        // Only this batch's stale bindings recalculate synchronously on the
        // committed root, through the existing recalculation path, before any
        // observer sees Applied. Unrelated pending bindings keep their state.
        for (const LiveCalculation& job : jobs)
        {
            if (staleBindings.count(job.bindingId) == 0) continue;
            GraphicsViewer* owningHost = nullptr;
            LiveAnalysisBinding* const binding = findLiveBinding(job.bindingId, &owningHost);
            if (binding == nullptr || owningHost == nullptr || !binding->refreshPending) continue;
            binding->refreshPending = false;
            if (binding->live && owningHost->liveBindingAvailable(*binding))
                owningHost->recalculateLiveBinding(*binding);
            else if (m_diagnosticsEnabled) ++m_liveAnalysisSkipped;
            if (!self) return;
        }
        refreshLiveAnalysisAvailabilityAcrossHosts();
        if (!self) return;
        if (!m_livePresentationWork || m_livePresentationWork->serial != serial) return;
    }
    m_livePresentationWork->applied = true;
    if (!applied)
    {
        // One Cancelled outcome, no dataset publication and no paint barrier.
        deliverOutcome(item, GraphicsFrameOutcome::Cancelled, receipt.committed, receipt.root);
        if (!self) return;
        if (m_livePresentationWork && m_livePresentationWork->serial == serial)
            finishLivePresentation(true);
        return;
    }
    // Build the complete committed-display target set (independent of which tab
    // owned a Live job) and arm the registration gate before Applied delivery,
    // so a synchronous terminal callback during registration can never resume
    // ingress before every expected target is registered.
    auto barrier = std::make_shared<LiveBarrierState>();
    m_livePresentationWork->barrier = barrier;
    const auto targets = receipt.committed.has_value()
        ? liveBarrierTargets(*receipt.committed, receipt.root)
        : std::vector<std::tuple<LiveBarrierKey, GraphicsPresentationTarget, QPointer<GraphicsViewer>>>{};
    for (const auto& [key, target, owningHost] : targets)
    {
        Q_UNUSED(target);
        Q_UNUSED(owningHost);
        barrier->pending.insert(key);
    }
    // Side outputs observe the paired image/analysis commit through the terminal event.
    deliverOutcome(item, GraphicsFrameOutcome::Applied, receipt.committed, receipt.root);
    if (!self) return;
    if (!m_livePresentationWork || m_livePresentationWork->serial != serial) return;
    for (const auto& [key, target, owningHost] : targets)
    {
        const LiveBarrierKey barrierKey = key;
        GraphicsViewer* const observerHost = owningHost != nullptr ? owningHost.data() : this;
        (void)observerHost->observePresentation(*receipt.committed, target,
            [guard = QPointer<GraphicsViewer>(this), barrier, serial, barrierKey](GraphicsRenderResult)
            {
                if (guard)
                {
                    guard->settleLiveBarrierTarget(barrier, serial, barrierKey);
                }
            });
        if (!self) return;
    }
    barrier->registrationComplete = true;
    maybeResumeLiveBarrier(barrier, serial);
}

void GraphicsViewer::finishLivePresentation(const bool /*accepted*/)
{
    if (!m_livePresentationWork) return;
    m_livePresentationResumeTimer->stop();
    m_livePresentationWork.reset();
    m_presentationScheduler->resume();
}

void GraphicsViewer::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // Render the latest committed state once: no resubmission, revision or terminal receipt.
    // Each step can change visibility or destroy the viewer through a notification.
    const QPointer<GraphicsViewer> self(this);
    m_imageBackend->setPresentationSuspended(false);
    if (!self || !isVisible()) return;
    if (std::exchange(m_hiddenRenderPending, false)) requestDisplayRefresh(false, false);
    if (!self || !isVisible()) return;
    if (std::exchange(m_resetViewPending, false)) resetView();
    if (!self || !isVisible()) return;
    flushLiveAnalysis();
}

void GraphicsViewer::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    m_imageBackend->setPresentationSuspended(true);
    if (!isVisible()) deferDerivedBuildsWhileHidden();
    // Hiding settles only this host's pending barrier targets; the scheduler
    // resumes exactly once when the last pending target settles (or, before
    // registration completes, when the registration loop drains them hidden).
    // #854 F3: a hidden host forwards settlement to the Authoritative Source Owner,
    // which keeps ingress paused while another visible host's target is pending.
    if (isDetachedHost())
    {
        if (GraphicsViewer* const owner = m_authoritativeOwner.data(); owner != nullptr)
        {
            owner->settleLiveBarrierTargetsForHost(this, true);
        }
    }
    else if (m_livePresentationWork && m_livePresentationWork->applied && m_livePresentationWork->barrier)
    {
        settleLiveBarrierTargetsForHost(this, true);
    }
    else if (m_livePresentationWork && m_livePresentationWork->applied && !m_livePresentationResumeTimer->isActive())
    {
        // No registered barrier targets remain to pace registrations on other hosts.
        if (!m_livePresentationWork->barrier || m_livePresentationWork->barrier->pending.empty())
        {
            finishLivePresentation(true);
        }
    }
}

bool GraphicsViewer::event(QEvent* event)
{
    using Scheduler = graphics::presentation::PresentationScheduler;
    if (event != nullptr && event->type() == kOrderedPresentationEventType)
    {
        auto pending = m_presentationScheduler->take(Scheduler::WakeClass::Fifo);
        if (pending)
        {
            const QPointer<GraphicsViewer> self(this);
            claimItem(std::move(*pending), true, false);
            if (!self) return true;
        }
        m_presentationScheduler->rearm();
        return true;
    }

    if (event != nullptr && event->type() == kLatestPresentationEventType)
    {
        auto pending = m_presentationScheduler->take(Scheduler::WakeClass::Latest);
        if (pending)
        {
            const QPointer<GraphicsViewer> self(this);
            claimItem(std::move(*pending), true, false);
            if (!self) return true;
        }
        m_presentationScheduler->rearm();
        return true;
    }

    return QWidget::event(event);
}

bool GraphicsViewer::setDisplayModeInternal(const GraphicsDisplayMode mode,
                                             const bool rememberPreference)
{
    if (!sceneSupportsDisplayMode(mode)) return false;

    if (rememberPreference)
    {
        m_displayModePreference = mode;
    }

    if (m_displayMode == mode)
    {
        syncActiveTabState();
        if (m_tabModePendingPayload)
        {
            refreshVisibleBackend();
        }
        return true;
    }

    const QPointer<GraphicsViewer> self(this);
    commitDisplayMode(mode);
    if (!self) return false;
    setPointerStatusText(QString());
    refreshVisibleBackend();

    return true;
}

void GraphicsViewer::setDisplayMode(const GraphicsDisplayMode mode)
{
    // Validate support first (the same predicate setDisplayModeInternal
    // uses): an unsupported request must not mutate Grid compatibility,
    // the effective layout, or the backend's source layout.
    const bool supported = sceneSupportsDisplayMode(mode);
    if (supported && m_sourceLayoutPreference == GraphicsSourceLayout::Grid)
    {
        // #854 F2b: explicit mode selection follows the same compatibility
        // rule as resource selection — only the active tab's assigned 2D
        // Grid target keeps effective Grid; anything else temporarily
        // exits to Tabs without writing the stored layout preference.
        const auto claim = claimForTab(m_activeView.activeTabId);
        m_gridSelectionIncompatible = !(claim != nullptr && claim->mode() == mode);
        updateEffectiveSourceLayout();
        syncEffectiveLayoutToBackend();
    }
    const QPointer<GraphicsViewer> self(this);
    const bool accepted = supported && setDisplayModeInternal(mode, true);
    if (!self) return;
    logGraphicsDiagnostic("display_mode_result", {{"requested", static_cast<int>(mode)},
        {"current", static_cast<int>(m_displayMode)}, {"accepted", accepted},
        {"engineId", QString::number(reinterpret_cast<quintptr>(this), 16)}});
}

void GraphicsViewer::setActiveChannel(const RangeFrameChannel channel)
{
    if (m_activeChannel == channel)
    {
        return;
    }
    if (currentFrameView().hasValidRangeFrame() && !currentFrameView().hasRangeChannel(channel))
    {
        return;
    }

    bumpActiveTabGeneration();
    m_activeChannel = channel;
    syncActiveTabState();
    logGraphicsDiagnostic("range_channel_applied", {{"channel", static_cast<int>(channel)}});
    if (m_displayMode == GraphicsDisplayMode::Range2D)
    {
        if (currentFrameView().hasValidRangeFrame())
        {
            const QString pageId = activeRangePageId();
            if (!pageId.isEmpty())
            {
                m_imageBackend->setRangeChannel(m_activeChannel, pageId);
            }
            else
            {
                m_imageBackend->setRangeChannel(m_activeChannel);
            }
        }
        updateModeActions();
        refreshStatusBar();
    }
}

void GraphicsViewer::setColorView(const ImageColorView view)
{
    if (m_displayMode == GraphicsDisplayMode::Image2D && m_imageBackend->hasAnyDisplayableImage())
    {
        // Compare against the latest committed page, also while presentation is deferred.
        m_imageBackend->materializeActivePage();
        if (ColorLayerCatalog::sameView(m_imageBackend->colorView(), view))
        {
            return;
        }
        bumpActiveTabGeneration();
        m_imageBackend->setColorView(view);
        m_chrome->updateColorViewState(m_imageBackend->colorLayerModel(),
                                       m_imageBackend->colorView(),
                                       m_imageBackend->hasColorLayerView());
        refreshStatusBar();
    }
    else if (m_displayMode == GraphicsDisplayMode::Range2D && currentFrameView().hasValidRangeFrame())
    {
        bumpActiveTabGeneration();
        m_imageBackend->setColorView(view);
        updateModeActions();
        refreshStatusBar();
    }
}

void GraphicsViewer::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    applySettings(options, rangeDisplayOptions(), surfaceRenderOptions(), pointCloudRenderOptions());
}

const GraphicsDisplayOptions& GraphicsViewer::displayOptions() const noexcept
{
    return m_displayOptions;
}

void GraphicsViewer::clearData()
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (thread() != QThread::currentThread())
    {
        // GUI only: a host on another thread posts one generation-fenced control intent to the GUI thread.
        qWarning() << "GraphicsViewer::clearData() must run on the GUI thread.";
        return;
    }

    const QPointer<GraphicsViewer> self(this);
    ++m_livePresentationEpoch;
    std::vector<SchedulerItem> cancelled;
    // #844 P1-b: cancelled items are delivered exactly once on every exit,
    // including exits where a completion callback destroyed this viewer.
    const auto deliverCancelledOnExit = qScopeGuard([&cancelled]() {
        deliverCancelledSchedulerItems(cancelled, GraphicsFrameOutcome::Cancelled, "clear");
    });
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(m_ingressMutex);
        // The clear barrier covers queued, pending and claimed work; a worker blocked on credit
        // is admitted in the post-clear epoch.
        m_presentationScheduler->cancelAll("gui-clear", cancelled);
        m_presentationScheduler->releaseCurrent();
        generation = ++m_presentationGeneration;
    }
    const bool hadScene = m_activeView.hasActiveSource;
    const bool wasDetachedHost = isDetachedHost();
    (void)advanceMeasurementGeneration(QString());
    QSet<QString> invalidatedSources;
    for (const LiveAnalysisBinding& binding : std::as_const(m_liveAnalysisBindings))
    {
        if (!invalidatedSources.contains(binding.sourceId))
        {
            invalidatedSources.insert(binding.sourceId);
            invalidateLiveSource(binding.sourceId);
            if (!self || m_presentationGeneration != generation)
            {
                return;
            }
        }
    }
    // #854 F3: clearing the authoritative scene retires mirrored tabs on their
    // Detached GVs (historical records stay in the shared store); the hosts remain
    // bound and empty, and fresh accepted data recreates tabs on this host.
    if (isDetachedHost())
    {
        // A Detached GV clearing its own scene also releases its tabs' reservations
        // on the Authoritative Source Owner, so no orphaned host binding or
        // in-transit reservation outlives the clear (including a clear issued from
        // an attach callback such as `resultPresented`).
        if (GraphicsViewer* const owner = m_authoritativeOwner.data(); owner != nullptr)
        {
            QSet<QString> ownTabIds;
            for (const auto& [detachedTabId, host] : owner->m_detachedTabHosts.asKeyValueRange())
            {
                if (host.data() == this)
                {
                    ownTabIds.insert(detachedTabId);
                }
            }
            for (const SourceSlot& slot : m_sourceState.sourceSlots)
            {
                if (!slot.active)
                {
                    continue;
                }
                for (const PageEntry& entry : slot.pages)
                {
                    ownTabIds.insert(entry.pageId);
                }
            }
            for (const QString& ownTabId : ownTabIds)
            {
                owner->m_detachedTabHosts.remove(ownTabId);
                owner->m_detachedTabBindings.remove(ownTabId);
            }
        }
    }
    else if (!m_detachedTabHosts.isEmpty() || !m_detachedTabBindings.isEmpty())
    {
        QVector<std::pair<QString, QPointer<GraphicsViewer>>> detachedTabs;
        for (const auto& [detachedTabId, host] : m_detachedTabHosts.asKeyValueRange())
        {
            detachedTabs.push_back({detachedTabId, host});
        }
        for (const auto& [detachedTabId, host] : detachedTabs)
        {
            if (host != nullptr)
            {
                (void)host->retireMirroredTabForWithdrawal(detachedTabId);
            }
        }
        if (!self || m_presentationGeneration != generation)
        {
            return;
        }
        // In-transit reservations have no host to retire; drop them so a pre-clear
        // DetachedDataTab can never attach after clearData().
        m_detachedTabBindings.clear();
    }
    const QPointer<MultiSourceImageBackend> imageBackendGuard(m_imageBackend);
    if (!resetScenePayload() || !self || !imageBackendGuard
        || m_presentationGeneration != generation)
    {
        return;
    }
    m_imageBackend->clearData();
    // clearData() drains completions synchronously; one may destroy the image
    // backend or this viewer, so never dereference either afterwards.
    if (!self || !imageBackendGuard || m_presentationGeneration != generation)
    {
        return;
    }
    m_viewRateSamples.clear();
    m_cachedFpsText.clear();
    m_lastFpsRefreshMs = -1;
    refreshVisibleBackend();
    if (!self || m_presentationGeneration != generation)
    {
        return;
    }
    if (m_livePresentationWork && m_livePresentationWork->applied)
        finishLivePresentation(false);
    if (!self || m_presentationGeneration != generation)
    {
        return;
    }
    // Notifications follow the state change: the primary commit first, then every cancelled ticket.
    if (hadScene)
    {
        GraphicsPrimaryCommit commit;
        commit.change = GraphicsPrimaryChange::Cleared;
        emit primaryFrameCommitted(std::move(commit));
        if (!self || m_presentationGeneration != generation) return;
    }
    dispatchSchedulerCancelled(cancelled, GraphicsFrameOutcome::Cancelled, "clear");
    if (self && m_presentationGeneration == generation)
    {
        notifyDetachedViewEmptiedIfNeeded(wasDetachedHost);
    }
}

bool GraphicsViewer::resetScenePayload(const bool preserveDynamic)
{
    const QPointer<GraphicsViewer> self(this);
    m_sourceState.fileOrigin.reset();
    // #844 P1-a: this reset's own serial increment fences older loads; any later
    // change means a reentrant reset (clear/replacement/load) overtook this one.
    const std::uint64_t resetSerial = ++m_sourceState.fileLoadSerial;
    cancelRangeProjection();
    cancelDerivedBuild();
    if (!self)
    {
        return false;
    }
    // Withdrawals run backend completions synchronously; snapshot the slot
    // bindings first and re-resolve by binding after every withdrawal, so a
    // reentrant clear/replacement never leaves this loop touching a stale
    // slot. A replaced topology owns its own trailing reset steps.
    QVector<GraphicsSourceBinding> bindings;
    bindings.reserve(static_cast<qsizetype>(m_sourceState.sourceSlots.size()));
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        bindings.push_back(slot.binding);
    }
    for (const GraphicsSourceBinding& binding : bindings)
    {
        if (!self || m_sourceState.fileLoadSerial != resetSerial)
        {
            return false;
        }
        SourceSlot* const slot = slotFor(binding);
        if (slot == nullptr)
        {
            continue;
        }
        if (preserveDynamic && slot->dynamic)
        {
            continue;
        }
        const GraphicsFrame* const rootBefore = slot->root.get();
        const std::uint64_t revisionBefore = slot->revision;
        withdrawSourcePages(*slot);
        if (!self || m_sourceState.fileLoadSerial != resetSerial)
        {
            return false;
        }
        if (SourceSlot* const current = slotFor(binding); current != nullptr)
        {
            if (current->root.get() != rootBefore || current->revision != revisionBefore)
            {
                // A withdrawal callback committed newer data on this slot: that commit
                // overtook this reset, so leave its root and pages intact (#844 P1-a).
                return false;
            }
            current->root.reset();
            current->revision = 0;
        }
    }
    if (!self)
    {
        return false;
    }
    const auto topologyReplaced = [&bindings, this]() {
        if (m_sourceState.sourceSlots.size() != bindings.size())
        {
            return true;
        }
        for (std::size_t index = 0; index < bindings.size(); ++index)
        {
            if (!(m_sourceState.sourceSlots[index].binding == bindings[index]))
            {
                return true;
            }
        }
        return false;
    };
    if (topologyReplaced() || m_sourceState.fileLoadSerial != resetSerial)
    {
        // Alive, but overtaken: a reentrant replacement/clear/load owns its own
        // trailing reset steps and this operation must report not-applied so its
        // caller aborts without overwriting the newer configuration (#844 P1-a).
        return false;
    }
    if (preserveDynamic)
    {
        for (auto it = m_sourceState.pageKeys.begin(); it != m_sourceState.pageKeys.end();)
        {
            const std::uint32_t slotIndex = it.value().first;
            if (slotIndex >= m_sourceState.sourceSlots.size()
                || !m_sourceState.sourceSlots[slotIndex].active
                || !m_sourceState.sourceSlots[slotIndex].dynamic)
            {
                it = m_sourceState.pageKeys.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
    else
    {
        m_sourceState.pageKeys.clear();
    }
    ++m_viewGeneration;
    m_pendingTabCameraRestore.reset();
    clearActiveViewProjection();
    if (!self)
    {
        return false;
    }
    m_vtkBackend->clearData();
    if (!self)
    {
        return false;
    }
    // #854 F2b: no attached tabs remain; Grid eligibility falls back to Tabs
    // while the stored host layout preference is preserved.
    recomputeGridClaims();
    updateEffectiveSourceLayout();
    syncEffectiveLayoutToBackend();
    if (!self || m_sourceState.fileLoadSerial != resetSerial)
    {
        return false;
    }
    syncAttachedTabStrip();
    return self != nullptr && m_sourceState.fileLoadSerial == resetSerial;
}

GraphicsViewState GraphicsViewer::viewState() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    // An explicit query reports the latest committed page and camera, also while presentation is
    // deferred. Materializing is a view-state change, not a logical one, so the query stays const.
    const_cast<GraphicsViewer*>(this)->materializeHiddenPresentation();
    GraphicsViewState state;
    state.mode = m_displayMode;
    state.preferredMode = m_displayModePreference;
    state.displayOptions = m_displayOptions;
    state.surfaceOptions = surfaceRenderOptions();
    state.pointCloudOptions = pointCloudRenderOptions();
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
        if (currentFrameView().hasRangeChannel(channel)) state.availableRangeChannels.push_back(channel);
    if (!m_activeView.root->images().empty() || !m_activeView.root->ranges().empty()
        || !m_activeView.root->pointClouds().empty() || !m_activeView.root->surfaces().empty())
        state.activeResourceId = m_activeView.activeFrameResourceId.toStdString();
    state.active2DSourceId = m_imageBackend->activeSource().toStdString();
    state.sourceLayout = m_effectiveSourceLayout;
    // #854 F2b: Grid availability is defined over attached-tab claims and is
    // meaningful even while the active tab shows a 3D mode. The 2D page list
    // keeps its mode filter in Tabs mode and lists Grid cells in Grid mode.
    state.sourceLayoutAvailable = hostSourceLayoutAvailable();
    if (isTwoDimensionalMode() || m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
    {
        state.pages = m_imageBackend->pageStates();
    }
    if (isTwoDimensionalMode() && m_imageBackend->hasDisplayableImage())
    {
        state.zoomPercent = m_imageBackend->zoomPercent();
        state.viewport2D = m_imageBackend->widget()->viewportState();
    }
    if (isThreeDimensionalMode())
        state.camera3D = m_vtkBackend->cameraState();
    return state;
}

ImageViewWidget* GraphicsViewer::roiPageWidget(const QString& pageId) const
{
    if (QThread::currentThread() != thread()) return nullptr;
    const auto state = viewState();
    if (!state.viewport2D || QString::fromStdString(state.active2DSourceId) != pageId) return nullptr;
    // `widget()` materializes the deferred active page, exactly as the ROI reads did before.
    return m_imageBackend->widget();
}

std::optional<QVector<RoiRecord>> GraphicsViewer::roiRecords(const QString& pageId) const
{
    ImageViewWidget* widget = roiPageWidget(pageId);
    if (widget == nullptr) return {};
    auto result = widget->analysisRegions();
    for (auto& record : result) record.region.sourceId = pageId;
    return result;
}
std::optional<RoiRecord> GraphicsViewer::activeRoi(const QString& pageId) const
{
    ImageViewWidget* widget = roiPageWidget(pageId);
    if (widget == nullptr) return {};
    auto record = widget->activeAnalysisRegion();
    if (record) record->region.sourceId = pageId;
    return record;
}

RoiResult GraphicsViewer::createRoi(const QString& pageId, const AnalysisRegion& geometry)
{
    ImageViewWidget* widget = roiPageWidget(pageId);
    if (widget == nullptr) return {RoiError::Unsupported};
    auto result = widget->createAnalysisRegion(geometry);
    if (result.record) result.record->region.sourceId = pageId;
    return result;
}
RoiResult GraphicsViewer::updateRoi(const QString& pageId, const QString& id, const AnalysisRegion& geometry, std::optional<quint64> revision)
{
    ImageViewWidget* widget = roiPageWidget(pageId);
    if (widget == nullptr) return {RoiError::Unsupported};
    auto result = widget->updateAnalysisRegion(id, geometry, revision);
    if (result.record) result.record->region.sourceId = pageId;
    return result;
}
RoiResult GraphicsViewer::renameRoi(const QString& pageId, const QString& id, const QString& name, std::optional<quint64> revision)
{
    ImageViewWidget* widget = roiPageWidget(pageId);
    if (widget == nullptr) return {RoiError::Unsupported};
    auto result = widget->renameAnalysisRegion(id, name, revision);
    if (result.record) result.record->region.sourceId = pageId;
    return result;
}
RoiResult GraphicsViewer::removeRoi(const QString& pageId, const QString& id, std::optional<quint64> revision)
{
    ImageViewWidget* widget = roiPageWidget(pageId);
    if (widget == nullptr) return {RoiError::Unsupported};
    return widget->removeAnalysisRegion(id, revision);
}

bool GraphicsViewer::set2DZoom(double percent)
{
    if (QThread::currentThread() != thread() || !graphics2DZoomIsValid(percent)
        || !viewState().viewport2D) return false;
    m_imageBackend->widget()->setZoomFactor(percent / 100);
    return true;
}

bool GraphicsViewer::set2DFit(bool enabled)
{
    if (QThread::currentThread() != thread() || !viewState().viewport2D) return false;
    m_imageBackend->widget()->setFitMode(enabled);
    return true;
}

bool GraphicsViewer::adjust3DCamera(double azimuthDegrees, double elevationDegrees, double dollyFactor)
{
    if (QThread::currentThread() != thread() || !graphicsCameraRotationIsValid(azimuthDegrees, elevationDegrees)
        || !graphicsCameraDollyFactorIsValid(dollyFactor)) return false;
    const auto camera = viewState().camera3D;
    if (!camera || !graphicsCameraDollyIsValid(*camera, dollyFactor)) return false;
    m_vtkBackend->adjustCamera(azimuthDegrees, elevationDegrees, dollyFactor);
    return true;
}

bool GraphicsViewer::set2DCenter(double x, double y)
{
    if (QThread::currentThread() != thread() || !viewState().viewport2D) return false;
    return m_imageBackend->widget()->setViewportCenter(QPointF(x, y));
}

bool GraphicsViewer::set3DCamera(const GraphicsCameraState& state)
{
    if (QThread::currentThread() != thread() || !viewState().camera3D || !graphicsCameraStateIsValid(state)) return false;
    return m_vtkBackend->setCameraState(state);
}

bool GraphicsViewer::setActive2DSource(const QString& pageId)
{
    if (QThread::currentThread() != thread()) return false;
    const auto state = viewState();
    if (std::none_of(state.pages.begin(), state.pages.end(), [&](const auto& page) { return page.id == pageId.toStdString(); }))
        return false;
    m_imageBackend->setActiveSource(pageId);
    return true;
}

bool GraphicsViewer::setSourceLayout(const GraphicsSourceLayout layout)
{
    if (QThread::currentThread() != thread() || !graphicsSourceLayoutIsValid(layout)) return false;
    // #854 F2b: an explicit layout choice is the only writer of the stored
    // preference. Grid requires availability; explicit Tabs always persists
    // (including across later compatible selections and accepted revisions).
    if (layout == GraphicsSourceLayout::Grid && !hostSourceLayoutAvailable()) return false;
    applySourceLayoutPreference(layout);
    return true;
}

void GraphicsViewer::requestViewReset()
{
    if (isVisible()) resetView();
    else m_resetViewPending = true;
}

void GraphicsViewer::materializeHiddenPresentation()
{
    // An explicit view query or command on a hidden viewer needs the state showEvent() would render:
    // build the deferred 3D payload once, materialize the active 2D page and apply a pending reset.
    // Hidden commits alone still never render.
    if (isVisible() || m_flushingDisplayUpdate || m_displayUpdateDepth != 0) return;
    if (isThreeDimensionalMode() && std::exchange(m_hiddenRenderPending, false))
    {
        m_materializingHiddenRender = true;
        const auto restore = qScopeGuard([this] { m_materializingHiddenRender = false; });
        requestDisplayRefresh(false, false);
    }
    m_imageBackend->materializeActivePage();
    if (std::exchange(m_resetViewPending, false)) resetView();
}

void GraphicsViewer::resetView()
{
    bumpActiveTabGeneration();
    materializeHiddenPresentation();
    logGraphicsDiagnostic("view_reset", {{"displayMode", static_cast<int>(m_displayMode)}});
    if (isThreeDimensionalMode())
    {
        m_vtkBackend->resetView();
    }
    else
    {
        m_imageBackend->resetView(m_displayOptions);
    }
}

void GraphicsViewer::setSurfaceRenderOptions(const SurfaceRenderOptions& options)
{
    applySettings(displayWithMapping(m_displayOptions, options), rangeDisplayOptions(), options, pointCloudRenderOptions());
}

SurfaceRenderOptions GraphicsViewer::surfaceRenderOptions() const noexcept
{
    SurfaceRenderOptions options;
    static_cast<SurfaceAppearance&>(options) = m_surfaceAppearance;
    static_cast<ColorMappingSettings&>(options) = colorMapping();
    return options;
}

void GraphicsViewer::setPointCloudRenderOptions(const PointCloudRenderOptions& options)
{
    applySettings(displayWithMapping(m_displayOptions, options), rangeDisplayOptions(), surfaceRenderOptions(), options);
}

PointCloudRenderOptions GraphicsViewer::pointCloudRenderOptions() const noexcept
{
    PointCloudRenderOptions options;
    static_cast<PointCloudAppearance&>(options) = m_pointCloudAppearance;
    static_cast<ColorMappingSettings&>(options) = colorMapping();
    return options;
}

void GraphicsViewer::setRangeDisplayOptions(const RangeImageDisplayOptions& options)
{
    applySettings(displayWithMapping(m_displayOptions, options), options, surfaceRenderOptions(), pointCloudRenderOptions());
}

bool GraphicsViewer::applySettings(const GraphicsDisplayOptions& display, const RangeImageDisplayOptions& range,
                                   const SurfaceRenderOptions& surface, const PointCloudRenderOptions& cloud)
{
    if (!display.presentation.isValid()) {
        qWarning().noquote()
            << "[GraphicsEngine] presentation-config-rejected reason=invalid-presentation-config"
            << "policy=" << static_cast<int>(display.presentation.policy)
            << "maxPendingFrames=" << display.presentation.maxPendingFrames
            << "maxPendingBytes=" << display.presentation.maxPendingBytes;
        return false;
    }
    if (const char* field = graphicsDisplayOptionsInvalidField(display)) {
        qWarning("GraphicsEngine rejected invalid display setting: %s.", field);
        return false;
    }
    if (const char* field = graphicsSurfaceAppearanceInvalidField(surface)) {
        qWarning("GraphicsEngine rejected invalid surface setting: %s.", field);
        return false;
    }
    if (const char* field = graphicsPointCloudAppearanceInvalidField(cloud)) {
        qWarning("GraphicsEngine rejected invalid point-cloud setting: %s.", field);
        return false;
    }
    if (!(display.presentation == m_displayOptions.presentation)
        && !m_presentationScheduler->setConfig(display.presentation))
    {
        qWarning().noquote()
            << "[GraphicsEngine] presentation-config-rejected reason=scheduler-rejected";
        return false;
    }
    const auto oldDisplay = m_displayOptions;
    const auto oldRange = rangeDisplayOptions();
    const auto oldSurface = surfaceRenderOptions();
    const auto oldCloud = pointCloudRenderOptions();
    const bool presentationChanged = !(display.presentation == oldDisplay.presentation);
    m_displayOptions = display;
    Q_UNUSED(range);
    m_surfaceAppearance = static_cast<const SurfaceAppearance&>(surface);
    m_pointCloudAppearance = static_cast<const PointCloudAppearance&>(cloud);
    auto visualNow = m_displayOptions;
    auto visualBefore = oldDisplay;
    visualNow.presentation = {};
    visualBefore.presentation = {};
    const bool visualDisplayChanged = !(visualNow == visualBefore);
    if (m_displayOptions.lengthDisplayUnit != oldDisplay.lengthDisplayUnit)
    {
        ++m_livePresentationRevision;
        bumpActiveTabGeneration();
        m_analysisPanelManager->setLengthDisplayUnit(m_displayOptions.lengthDisplayUnit);
    }
    if (visualDisplayChanged)
    {
        const QString pageId = !m_activeView.activeRangeResourceId.isEmpty()
            ? activeRangePageId()
            : (!m_activeView.activeImageResourceId.isEmpty() ? activeImagePageId() : QString());
        if (!pageId.isEmpty())
        {
            m_imageBackend->setDisplayOptions(m_displayOptions, pageId);
        }
        else
        {
            m_imageBackend->setDisplayOptions(m_displayOptions);
        }
    }
    syncActiveTabState(true);
    applyRenderOptions();
    if (visualDisplayChanged)
        logGraphicsDiagnostic("display_settings_applied", {{"fitOnUpdate", m_displayOptions.fitOnUpdate},
            {"limitToMonitorRefresh", m_displayOptions.limitToMonitorRefresh},
            {"lengthUnit", static_cast<int>(m_displayOptions.lengthDisplayUnit)},
            {"colorMode", static_cast<int>(m_displayOptions.colorOptions.colorMode)},
            {"scalarSource", static_cast<int>(m_displayOptions.colorOptions.scalarSource)},
            {"rainbowRangeMode", static_cast<int>(m_displayOptions.rainbowRangeMode)},
            {"rainbowFirstFrame", m_displayOptions.rainbowRangeFirstFrame}});
    if (presentationChanged)
        logGraphicsDiagnostic("presentation_settings_applied", {
            {"policy", static_cast<int>(m_displayOptions.presentation.policy)},
            {"maxPendingFrames", static_cast<int>(m_displayOptions.presentation.maxPendingFrames)},
            {"maxPendingBytes", static_cast<double>(m_displayOptions.presentation.maxPendingBytes)}});
    if (!(surfaceRenderOptions() == oldSurface))
        logGraphicsDiagnostic("surface_settings_applied", {{"shading", static_cast<int>(surfaceRenderOptions().shadingMode)},
            {"opacity", surfaceRenderOptions().opacity}, {"edges", surfaceRenderOptions().showEdges},
            {"wireframe", surfaceRenderOptions().wireframe}, {"backfaceCulling", surfaceRenderOptions().backfaceCulling}});
    if (!(pointCloudRenderOptions() == oldCloud))
        logGraphicsDiagnostic("point_cloud_settings_applied", {{"pointSize", pointCloudRenderOptions().pointSize},
            {"opacity", pointCloudRenderOptions().opacity}, {"spheres", pointCloudRenderOptions().renderPointsAsSpheres}});
    if (visualDisplayChanged || presentationChanged || !(rangeDisplayOptions() == oldRange)
        || !(surfaceRenderOptions() == oldSurface) || !(pointCloudRenderOptions() == oldCloud))
    {
        m_settingsPanel->setOptions(m_displayOptions, rangeDisplayOptions(), surfaceRenderOptions(), pointCloudRenderOptions());
    }
    if (visualDisplayChanged || !(rangeDisplayOptions() == oldRange)
        || !(surfaceRenderOptions() == oldSurface) || !(pointCloudRenderOptions() == oldCloud))
    {
        refreshStatusBar();
    }
    return true;
}

RangeImageDisplayOptions GraphicsViewer::rangeDisplayOptions() const noexcept
{
    RangeImageDisplayOptions options;
    static_cast<ColorMappingSettings&>(options) = colorMapping();
    return options;
}

ColorMappingSettings GraphicsViewer::colorMapping() const
{
    ColorMappingSettings mapping;
    static_cast<GraphicsColorOptions&>(mapping) = m_displayOptions.colorOptions;
    mapping.scalarRangeMode = m_displayOptions.rainbowRangeMode == GraphicsDisplayOptions::RainbowRangeMode::Manual
        ? ScalarRangeMode::Fixed : (m_displayOptions.rainbowRangeFirstFrame ? ScalarRangeMode::FirstFrame : ScalarRangeMode::FrameAuto);
    mapping.rainbowRanges = m_displayOptions.rainbowManualRanges;
    return mapping;
}

void GraphicsViewer::applyRenderOptions()
{
    const QString pageId = !m_activeView.activeRangeResourceId.isEmpty()
        ? activeRangePageId()
        : (!m_activeView.activeImageResourceId.isEmpty() ? activeImagePageId() : QString());
    if (!pageId.isEmpty())
    {
        m_imageBackend->setRangeDisplayOptions(rangeDisplayOptions(), pageId);
    }
    else
    {
        m_imageBackend->setRangeDisplayOptions(rangeDisplayOptions());
    }
    m_vtkBackend->setSurfaceRenderOptions(surfaceRenderOptions());
    m_vtkBackend->setPointCloudRenderOptions(pointCloudRenderOptions());
}
GraphicsDisplayMode GraphicsViewer::displayMode() const noexcept
{
    return m_displayMode;
}

RangeFrameChannel GraphicsViewer::activeChannel() const noexcept
{
    return m_activeChannel;
}

void GraphicsViewer::applyLightSurfacePolicy()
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

void GraphicsViewer::refreshVisibleBackend()
{
    requestDisplayRefresh(false, true);
}

void GraphicsViewer::commitDisplayMode(const GraphicsDisplayMode mode)
{
    if (m_displayMode != mode)
    {
        ++m_viewGeneration;
        saveActiveTabCameraState();
        // Only the outgoing tab's generation advances; sibling tabs keep valid targets.
        const QString outgoingTabId = m_activeView.activeTabId;
        bumpActiveTabGeneration();
        m_vtkBackend->cancelTargetObservations();
        if (!outgoingTabId.isEmpty())
        {
            m_imageBackend->cancelTargetObservations(outgoingTabId);
        }
    }
    m_displayMode = mode;
    syncActiveTabState();
}

void GraphicsViewer::reconcileDisplayState(const bool refreshChrome)
{
    requestDisplayRefresh(true, refreshChrome);
}

void GraphicsViewer::beginDisplayUpdate()
{
    ++m_displayUpdateDepth;
}

void GraphicsViewer::endDisplayUpdate()
{
    Q_ASSERT(m_displayUpdateDepth > 0);
    if (--m_displayUpdateDepth == 0) flushDisplayUpdate();
}

void GraphicsViewer::requestDisplayRefresh(const bool reconcile, const bool chrome)
{
    m_displayPayloadPending = true;
    m_displayReconcilePending |= reconcile;
    m_displayChromePending |= chrome;
    if (m_displayUpdateDepth == 0) flushDisplayUpdate();
}

void GraphicsViewer::flushDisplayUpdate()
{
    if (m_flushingDisplayUpdate || m_displayUpdateDepth != 0) return;
    // `applyDisplayModeFallback()`/`applyVisibleBackendPayload()` and chrome
    // refresh may synchronously run callbacks that destroy this viewer; the
    // guard must therefore check liveness before every member access and the
    // scope guard must never dereference a dead `this`.
    const QPointer<GraphicsViewer> self(this);
    m_flushingDisplayUpdate = true;
    const auto flushing = qScopeGuard([self] {
        if (self) self->m_flushingDisplayUpdate = false;
    });
    while (m_displayPayloadPending || m_displayChromePending || m_displayReconcilePending
           || m_notifiedDisplayMode != m_displayMode)
    {
        const bool reconcile = std::exchange(m_displayReconcilePending, false);
        const bool payload = std::exchange(m_displayPayloadPending, false);
        const bool requestedChrome = std::exchange(m_displayChromePending, false);
        const auto previousMode = m_displayMode;
        if (reconcile) applyDisplayModeFallback();
        if (!self) return;
        if (payload) applyVisibleBackendPayload();
        if (!self) return;
        if (requestedChrome || previousMode != m_displayMode) refreshPresentationChrome();
        if (!self) return;
        // Source selection can request another pass while backend inputs are applied.
        if (m_displayPayloadPending || m_displayReconcilePending || m_displayChromePending) continue;
        if (m_notifiedDisplayMode != m_displayMode)
        {
            m_notifiedDisplayMode = m_displayMode;
            emit displayModeChanged(m_displayMode);
            if (!self) return;
        }
    }
}

GraphicsViewer::SurfaceDisplaySource GraphicsViewer::resolveSurfaceDisplaySource() const noexcept
{
    if (hasSurfaceMeshPayload()) return SurfaceDisplaySource::SurfaceMesh;
    if (currentFrameView().canDeriveSurface()) return SurfaceDisplaySource::RangeFrame;
    if (currentFrameView().canDeriveImageSurface()) return SurfaceDisplaySource::ScalarImage;
    return SurfaceDisplaySource::None;
}

GraphicsScreenProjection::Transform GraphicsViewer::resolveScreenProjection() const
{
    // Only file inputs align to their 2D source grid. A live device frame owns
    // its own presentation, and reading a frame from an arbitrary device does
    // not add file provenance.
    if (!m_activeView.root->metadata().loadedFromFile)
    {
        return {};
    }

    // A producer hint does not replace the projection, it changes the camera the
    // projection must be composed through. `applyInitialViewHint` installs the
    // hint's `viewUp` as the camera up vector, so a hint with `viewUp = {0,-1,0}`
    // (what the Camera adapters use) already sends world +Y down the screen; the
    // grid is correctly aligned by the camera alone and needs no extra flip. A
    // neutral hint such as the struct default `{0,1,0}` instead inverts both axes,
    // which needs a 180-degree correction. Once content is present, use its
    // established camera basis: a mode's different hint does not replace that camera.
    auto hint = m_vtkBackend->establishedView();
    if (!hint.has_value())
        hint = m_displayMode == GraphicsDisplayMode::PointCloud3D
            ? pointCloudHintForActiveResource() : surfaceHintForActiveResource();
    if (!hint.has_value()) hint = m_vtkBackend->currentCameraView();

    // The projection belongs to the source grid, not to a display mode: the
    // derived Surface3D and derived PointCloud3D are two views of one grid.
    const auto* range = currentFrameView().rangeFrame.get();

    // Direct geometry follows only its explicitly identified original XY grid.
    if (m_displayMode == GraphicsDisplayMode::Surface3D && hasSurfaceMeshPayload())
    {
        range = sourceGridForResource(m_activeView.root->surfaces(), m_activeView.activeSurfaceResourceId);
        if (range == nullptr)
        {
            return {};
        }
    }
    else if (m_displayMode == GraphicsDisplayMode::PointCloud3D && m_activeView.pointCloudData)
    {
        range = sourceGridForResource(m_activeView.root->pointClouds(), m_activeView.activePointCloudResourceId);
        if (range == nullptr) return {};
    }

    // A direct image surface has no grid of its own; its rows are image rows,
    // which increase downward on screen.
    if (range == nullptr)
    {
        if (!currentFrameView().canDeriveImageSurface()) return {};
        const auto basis = GraphicsScreenProjection::cameraBasis(hint->lookDirection, hint->viewUp);
        return basis.valid ? GraphicsScreenProjection::gridTransformThroughCamera(
            {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, basis)
                           : GraphicsScreenProjection::Transform{0.0, true};
    }

    // Compose the grid with the camera that will actually present it.
    const GraphicsScreenProjection::CameraBasis basis =
        GraphicsScreenProjection::cameraBasis(hint->lookDirection, hint->viewUp);
    if (!basis.valid)
    {
        return GraphicsScreenProjection::sourceGridTransform(*range);
    }

    // Grid axes in world space, matching `sourceGridTransform`'s convention.
    // For a pixel grid the row index *is* world Y (`heightMapYAt` returns the row),
    // so the row direction stays +Y; the camera-basis composition supplies the
    // screen-down mapping, exactly as the reflection does on the unhinted path.
    std::array<double, 3> columnDirection{1.0, 0.0, 0.0};
    std::array<double, 3> rowDirection{0.0, 1.0, 0.0};
    if (range->usesPixelGridXY() || range->xValues.empty() || range->yValues.empty())
    {
        // Uniform grid: scale signs only flip the axes. A pixel grid ignores
        // xScale/yScale because its coordinates are indices.
        if (!range->usesPixelGridXY())
        {
            if (std::isfinite(range->xScale) && range->xScale < 0.0) columnDirection[0] = -1.0;
            if (std::isfinite(range->yScale) && range->yScale < 0.0) rowDirection[1] = -1.0;
        }
    }
    else
    {
        const auto width = static_cast<std::size_t>(range->width);
        const auto height = static_cast<std::size_t>(range->height);
        if (width == 0 || height == 0) return {};
        const std::size_t lastRow = width * (height - 1);
        const auto edge = [&](std::size_t a, std::size_t b) {
            return std::array<double, 3>{double(range->xValues[b]) - range->xValues[a],
                                         double(range->yValues[b]) - range->yValues[a], 0.0};
        };
        const auto usable = [](const std::array<double, 3>& v) {
            return std::isfinite(v[0]) && std::isfinite(v[1]) && (v[0] != 0.0 || v[1] != 0.0);
        };
        bool found = false;
        for (const auto row : {std::size_t{0}, lastRow})
        {
            if (width < 2) break;
            const auto column = edge(row, row + width - 1);
            if (!usable(column)) continue;
            if (height == 1)
            {
                columnDirection = column;
                rowDirection = {-column[1], column[0], 0.0};
                found = true;
                break;
            }
            for (const auto col : {std::size_t{0}, width - 1})
            {
                const auto rowEdge = edge(col, lastRow + col);
                const double cross = column[0] * rowEdge[1] - column[1] * rowEdge[0];
                if (!usable(rowEdge) || !std::isfinite(cross) || cross == 0.0) continue;
                columnDirection = column;
                rowDirection = rowEdge;
                found = true;
                break;
            }
            if (found) break;
        }
        if (!found && width == 1 && height > 1)
        {
            rowDirection = edge(0, lastRow);
            if (usable(rowDirection))
            {
                columnDirection = {rowDirection[1], -rowDirection[0], 0.0};
                found = true;
            }
        }
        if (!found) return GraphicsScreenProjection::sourceGridTransform(*range);
    }
    return GraphicsScreenProjection::gridTransformThroughCamera(columnDirection, rowDirection, basis);
}

const std::optional<InitialView3D>& GraphicsViewer::surfaceHintForActiveResource() const noexcept
{
    return m_activeView.surfaceInitialView;
}

const std::optional<InitialView3D>& GraphicsViewer::pointCloudHintForActiveResource() const noexcept
{
    return m_activeView.pointCloudInitialView;
}

template<class Resource>
const RangeFrame* GraphicsViewer::sourceGridForResource(GraphicsResourceView<Resource> resources, const QString& activeId) const
{
    const auto id = activeId.toStdString();
    const auto geometry = std::find_if(resources.begin(), resources.end(),
        [&id](const auto& resource) { return resource.descriptor.id == id; });
    if (geometry == resources.end() || geometry->descriptor.sourceGridResourceId.empty()) return nullptr;
    const auto& gridId = geometry->descriptor.sourceGridResourceId;
    const auto grid = std::find_if(m_activeView.root->ranges().begin(), m_activeView.root->ranges().end(),
        [&gridId](const auto& resource) { return resource.descriptor.id == gridId; });
    return grid != m_activeView.root->ranges().end() ? &grid->payload : nullptr;
}

QString GraphicsViewer::activeRangePageId() const
{
    if (!m_activeView.hasActiveSource || m_activeView.activeSlot >= m_sourceState.sourceSlots.size()
        || !m_sourceState.sourceSlots[m_activeView.activeSlot].active) return {};
    return pageIdOf(m_sourceState.sourceSlots[m_activeView.activeSlot], QStringView(m_activeView.activeRangeResourceId));
}

QString GraphicsViewer::activeImagePageId() const
{
    if (!m_activeView.hasActiveSource || m_activeView.activeSlot >= m_sourceState.sourceSlots.size()
        || !m_sourceState.sourceSlots[m_activeView.activeSlot].active
        || m_sourceState.sourceSlots[m_activeView.activeSlot].root == nullptr)
        return m_activeView.activeImageResourceId;
    const SourceSlot& slot = m_sourceState.sourceSlots[m_activeView.activeSlot];
    return pageIdOf(slot, QStringView(m_activeView.activeImageResourceId));
}

QString GraphicsViewer::viewInputSourceId() const
{
    const bool named = m_activeView.hasActiveSource && m_activeView.activeSlot < m_sourceState.sourceSlots.size()
        && m_sourceState.sourceSlots[m_activeView.activeSlot].active
        && namedImagePage(m_sourceState.sourceSlots[m_activeView.activeSlot]);
    return named || m_displayMode == GraphicsDisplayMode::Image2D
        || m_displayMode == GraphicsDisplayMode::Range2D ? m_imageBackend->activeSource() : QString{};
}

std::size_t GraphicsViewer::resolveProducerSlot(const std::string& sourceId)
{
    const std::size_t slot = m_paintCounters->ensureSlot(sourceId);
    reserveContributionBuffers();
    return slot;
}

void GraphicsViewer::reserveContributionBuffers()
{
    const std::size_t count = m_paintCounters->slotCount();
    m_imageBackend->reserveContributionSlots(count);
    m_vtkBackend->reserveContributionSlots(count);
}

std::size_t GraphicsViewer::active3DSourceSlot()
{
    // The selected resource belongs to the active source's counter slot; no string or prefix lookup.
    const std::size_t slot = m_activeView.hasActiveSource
            && m_activeView.activeSlot < m_sourceState.sourceSlots.size()
            && m_sourceState.sourceSlots[m_activeView.activeSlot].active
        ? m_activeView.activeSlot : 0U;
    return producerSlotOf(m_sourceState.sourceSlots[slot]);
}

std::uint64_t GraphicsViewer::submitVtkConversionForResource()
{
    const std::size_t slot = active3DSourceSlot();
    reserveContributionBuffers();
    const std::uint64_t revision = m_vtkBackend->allocateConversionRevision();
    m_vtkBackend->submitConversion(revision, slot);
    return revision;
}

void GraphicsViewer::applyVisibleBackendPayload()
{
    // Backend selection, page filters and mode state follow every commit. A hidden viewer defers
    // only the 3D build and upload (2D pages defer their own conversion while suspended) and
    // records one pending refresh: showEvent() renders the latest state once, so hidden commits
    // never build a render backlog.
    const QPointer<GraphicsViewer> self(this);
    const QPointer<MultiSourceImageBackend> imageBackendGuard(m_imageBackend);
    const bool render = isVisible() || m_materializingHiddenRender;
    if (!render)
    {
        m_hiddenRenderPending = true;
        deferDerivedBuildsWhileHidden();
    }
    // Every backend or layout call below may synchronously drain completion
    // callbacks that destroy this viewer (or the image backend): re-check
    // survival immediately after each such call, before the next member
    // access or argument evaluation on `this`.
    if (!self || !imageBackendGuard) return;
    m_vtkBackend->setPreserveCameraOnHintChange(m_activeView.root->metadata().loadedFromFile);
    m_imageBackend->setPresentationEnabled(isTwoDimensionalMode()
        || m_effectiveSourceLayout == GraphicsSourceLayout::Grid);
    if (!self || !imageBackendGuard) return;
    const auto surfaceSource = m_displayMode == GraphicsDisplayMode::Surface3D
        ? resolveSurfaceDisplaySource() : SurfaceDisplaySource::None;
    const bool rangeSurface = surfaceSource == SurfaceDisplaySource::RangeFrame;
    // Resolve against the established camera before replacing the displayed payload.
    if (render) m_vtkBackend->setScreenProjection(resolveScreenProjection());
    const bool rangeCloud = m_displayMode == GraphicsDisplayMode::PointCloud3D
        && !m_activeView.pointCloudData && currentFrameView().canDerivePointCloud();
    const auto kind = rangeSurface ? DerivedGeometryKind::Surface : DerivedGeometryKind::PointCloud;
    if ((!rangeSurface && !rangeCloud)
        || (m_derivedBuildRunning && m_runningDerivedKind != kind))
        cancelDerivedBuild();

    const bool sourceControlsAllowed = isTwoDimensionalMode()
        || surfaceSource == SurfaceDisplaySource::ScalarImage;
    m_imageBackend->setSourceControlsAllowed(sourceControlsAllowed);
    if (!self || !imageBackendGuard) return;
    m_imageBackend->setRangeSourcesVisible(m_displayMode == GraphicsDisplayMode::Range2D);
    if (!self || !imageBackendGuard) return;

    if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
    {
        // #854 F2b: Grid temporarily renders each participating tab's claimed
        // 2D target through its own backend page. No tab's saved mode,
        // preference, or 3D camera is consulted or overwritten here; the
        // backend presents exactly the host-supplied claim cells.
        cancelDerivedBuild();
        if (!self || !imageBackendGuard) return;
        m_imageBackend->setSourceControlsAllowed(true);
        if (!self || !imageBackendGuard) return;
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (!self || !imageBackendGuard) return;
        if (!m_activeView.activeTabId.isEmpty()
            && m_imageBackend->activeSource() != m_activeView.activeTabId)
        {
            m_imageBackend->setActiveSource(m_activeView.activeTabId);
            // `setActiveSource()` may have drained a callback that destroyed
            // this viewer; never write `m_tabModePendingPayload` on it.
            if (!self || !imageBackendGuard) return;
        }
        m_tabModePendingPayload = false;
        return;
    }

    switch (m_displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (!self || !imageBackendGuard) return;
        if (currentFrameView().hasValidImage() && !m_activeView.activeImageResourceId.isEmpty())
        {
            m_imageBackend->setActiveSource(activeImagePageId());
            if (!self || !imageBackendGuard) return;
        }
        else if (!hasImageDisplayResource())
        {
            m_imageBackend->clearData();
            if (!self || !imageBackendGuard) return;
        }
        break;

    case GraphicsDisplayMode::Range2D:
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (!self || !imageBackendGuard) return;
        if (currentFrameView().hasValidRangeFrame() && !m_activeView.activeRangeResourceId.isEmpty())
        {
            m_imageBackend->setActiveSource(activeRangePageId());
            if (!self || !imageBackendGuard) return;
        }
        else
        {
            m_imageBackend->clearData();
            if (!self || !imageBackendGuard) return;
        }
        break;

    case GraphicsDisplayMode::Surface3D:
    {
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (!self || !imageBackendGuard) return;
        if (surfaceSource == SurfaceDisplaySource::ScalarImage)
        {
            m_imageBackend->setActiveSource(activeImagePageId());
            // `setActiveSource()` may have drained a callback that destroyed
            // this viewer, or cleared the scene while keeping it alive: never
            // touch the VTK backend or the native image before re-verifying
            // both (`currentFrameView()` itself dereferences the root, so the
            // root check must short-circuit first).
            if (!self || !imageBackendGuard) return;
            if (m_activeView.root == nullptr || !currentFrameView().hasValidImage()) return;
        }
        if (surfaceSource == SurfaceDisplaySource::None)
        {
            m_vtkBackend->clearData();
        }
        else if (!render)
        {
            // Deferred until shown; the previous geometry stays in the hidden VTK view.
        }
        else if (surfaceSource == SurfaceDisplaySource::ScalarImage)
        {
            m_vtkBackend->setInitialViewHint(std::nullopt);
            if (!self) return;
            beginVtkRenderTask(tr("Building image surface..."));
            if (!self) return;
            if (m_activeView.root == nullptr || !currentFrameView().hasValidImage()) return;
            m_vtkBackend->setScalarImage(
                *currentFrameView().nativeImage,
                submitVtkConversionForResource());
        }
        else if (surfaceSource == SurfaceDisplaySource::SurfaceMesh)
        {
            if (hasSurfaceMeshData(m_activeView.surfaceMeshData))
            {
                m_vtkBackend->setInitialViewHint(m_activeView.surfaceInitialView);
                presentSurfaceMesh(*m_activeView.surfaceMeshData);
            }
            else if (!m_activeView.hasLiveSurfaceMeshData)
            {
                m_vtkBackend->clearData();
            }
        }
        else if (surfaceSource == SurfaceDisplaySource::RangeFrame)
        {
            m_vtkBackend->setInitialViewHint(m_activeView.surfaceInitialView);
            applyDerivedRange(DerivedGeometryKind::Surface);
        }
        break;
    }

    case GraphicsDisplayMode::PointCloud3D:
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (m_activeView.pointCloudData == nullptr && !currentFrameView().canDerivePointCloud())
        {
            m_vtkBackend->clearData();
        }
        else if (!render)
        {
            // Deferred until shown; the previous geometry stays in the hidden VTK view.
        }
        else if (m_activeView.pointCloudData != nullptr)
        {
            m_vtkBackend->setInitialViewHint(m_activeView.pointCloudInitialView);
            presentPointCloud(*m_activeView.pointCloudData);
        }
        else
        {
            applyPointCloudFromRangeFrame();
        }
        break;
    }
    // The setActiveSource()/clearData() calls above may have run completion
    // callbacks that destroyed the image backend or this viewer.
    if (!self || !imageBackendGuard)
    {
        return;
    }
    if (render && isThreeDimensionalMode() && m_pendingTabCameraRestore.has_value())
    {
        const GraphicsCameraState camera = *m_pendingTabCameraRestore;
        m_pendingTabCameraRestore.reset();
        (void)m_vtkBackend->setCameraState(camera);
    }
    m_tabModePendingPayload = false;
}

void GraphicsViewer::refreshPresentationChrome()
{
    updateModeActions();
    // Apply suppression / restore before rebuildToolBar: the layout QAction is
    // only inserted when visible, so clearing viewport-only first is required.
    applyViewportOnlyVisibility();
    rebuildToolBar();
    refreshStatusBar();
}

void GraphicsViewer::applyViewportOnlyVisibility()
{
    const bool chromeVisible = !m_viewportOnly;
    // Unconditional: isVisible() is false while the engine (or an ancestor) is
    // hidden, so gating on it skips setVisible(false) during HMI detach and the
    // toolbar/status bar reappear when the tile is shown.
    setGraphicsEngineChromeVisible(m_chrome, chromeVisible);
    applySettingsPanelVisibility();
    m_analysisPanelManager->setVisibilitySuppressed(m_viewportOnly);
    // Suppress rather than a one-shot setVisible(false): rebuildLayout / frame
    // updates can re-sync source controls and would otherwise show them again.
    m_imageBackend->setSourceControlsSuppressed(m_viewportOnly);
}

void GraphicsViewer::rebuildToolBar()
{
    QList<QAction*> activeViewActions;
    if (m_displayMode == GraphicsDisplayMode::Image2D)
    {
        // Zoom-out first: chrome slots the percentage readout between the pair.
        activeViewActions = {
            m_imageBackend->actionZoomOut(),
            m_imageBackend->actionZoomIn(),
            m_imageBackend->actionOriginal(),
            m_imageBackend->actionFit()
        };
    }
    else if (m_displayMode == GraphicsDisplayMode::Range2D)
    {
        activeViewActions = {
            m_imageBackend->actionZoomOut(),
            m_imageBackend->actionZoomIn(),
            m_imageBackend->actionOriginal(),
            m_imageBackend->actionFit()
        };
    }
    else if (isThreeDimensionalMode())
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
        hasImageDisplayResource() || hasThreeDimensionalPayload(),
        activeViewActions,
        // #854 F2b: the layout toggle stays in the toolbar whenever Grid is
        // available — in effective Grid and from a 3D Tabs selection alike —
        // so switching back to Tabs is always reachable.
        hostSourceLayoutAvailable() ? m_imageBackend->sourceLayoutAction() : nullptr);
}

void GraphicsViewer::updateModeActions()
{
    const bool hasImage = hasImageDisplayResource();
    const bool hasRange = currentFrameView().hasValidRangeFrame();
    const bool hasSurface = sceneSupportsDisplayMode(GraphicsDisplayMode::Surface3D);
    const bool hasPointCloud = hasPointCloudData();

    m_chrome->updateModeAvailability(hasImage, hasRange, hasSurface, hasPointCloud);
    if (m_displayMode == GraphicsDisplayMode::Range2D && hasRange)
    {
        const RangeFrame& frame = *currentFrameView().rangeFrame;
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
        hasImageDisplayResource() || hasThreeDimensionalPayload());
}

void GraphicsViewer::refreshStatusBar()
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
                             zoomStatusText(),
                             fpsText());
}

bool GraphicsViewer::currentDisplayHasPayload() const noexcept
{
    // Independent named-image preview can retain a displayed source outside the current frame.
    return m_displayMode == GraphicsDisplayMode::Image2D
        ? (hasImageDisplayResource() || (activeRegisteredSourceCount() > 0U && m_imageBackend->hasDisplayableImage()))
        : sceneSupportsDisplayMode(m_displayMode);
}
bool GraphicsViewer::hasThreeDimensionalPayload() const noexcept
{
    return currentFrameView().hasValidRangeFrame()
        || currentFrameView().canDeriveImageSurface()
        || m_activeView.pointCloudData != nullptr
        || hasSurfaceMeshPayload();
}

bool GraphicsViewer::hasImageDisplayResource() const noexcept
{
    // Image2D is available only when the current scene/frame owns an image.
    // Backend-retained named sources are not frame assets and must not affect
    // statusbar mode selection after a frame replacement or clear patch.
    return currentFrameView().hasValidImage();
}

bool GraphicsViewer::hasPointCloudData() const noexcept
{
    return m_activeView.pointCloudData != nullptr
        || currentFrameView().canDerivePointCloud();
}

bool GraphicsViewer::hasSurfaceMeshPayload() const noexcept
{
    return m_activeView.hasLiveSurfaceMeshData || hasSurfaceMeshData(m_activeView.surfaceMeshData);
}

bool GraphicsViewer::sceneSupportsDisplayMode(const GraphicsDisplayMode mode) const noexcept
{
    switch (mode)
    {
    case GraphicsDisplayMode::Image2D:
        return hasImageDisplayResource();
    case GraphicsDisplayMode::Range2D:
        return currentFrameView().hasValidRangeFrame();
    case GraphicsDisplayMode::Surface3D:
        return resolveSurfaceDisplaySource() != SurfaceDisplaySource::None;
    case GraphicsDisplayMode::PointCloud3D:
        return hasPointCloudData();
    }

    return false;
}

void GraphicsViewer::applyDisplayModeFallback()
{
    if (m_effectiveSourceLayout == GraphicsSourceLayout::Grid)
    {
        // #854 F2b: effective Grid renders the active claim's temporary 2D
        // target; the host mode follows the claim without touching the
        // tab's saved preference (sync is suppressed while Grid is effective).
        if (const auto claim = claimForTab(m_activeView.activeTabId))
        {
            commitDisplayMode(claim->mode());
        }
        return;
    }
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

    // Single-kind file imports can carry extra display resources derived from the original.
    // Only honor that provenance while the original component is still present.
    if (m_activeView.root && m_activeView.root->metadata().loadedFromFile)
    {
        const auto prefer = [this](GraphicsDisplayMode mode, bool hasOriginal) {
            if (!hasOriginal || !sceneSupportsDisplayMode(mode)) return false;
            commitDisplayMode(mode);
            return true;
        };
        bool selected = false;
        switch (m_activeView.root->metadata().primaryFileComponent)
        {
        case GraphicsFrameComponent::Image:
            selected = prefer(GraphicsDisplayMode::Image2D, !m_activeView.root->images().empty());
            break;
        case GraphicsFrameComponent::Range:
            selected = prefer(GraphicsDisplayMode::Range2D, !m_activeView.root->ranges().empty());
            break;
        case GraphicsFrameComponent::PointCloud:
            selected = prefer(GraphicsDisplayMode::PointCloud3D, !m_activeView.root->pointClouds().empty());
            break;
        case GraphicsFrameComponent::Surface:
            selected = prefer(GraphicsDisplayMode::Surface3D, !m_activeView.root->surfaces().empty());
            break;
        default:
            break;
        }
        if (selected) return;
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
            qDebug() << "GraphicsEngine selected the first available display mode after the current mode became unavailable."
                       << "previous=" << static_cast<int>(previousMode)
                       << "selected=" << static_cast<int>(candidate);
            return;
        }
    }

    qWarning() << "GraphicsEngine has no displayable payload for the selected display mode."
               << static_cast<int>(previousMode);
}

void GraphicsViewer::noteViewInput(const QString& sourceId)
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

QString GraphicsViewer::statusSummaryText() const
{
    if (!currentDisplayHasPayload())
    {
        return {};
    }

    if (isTwoDimensionalMode())
    {
        return m_imageBackend->statusSummary();
    }
    // A derived cloud still being built has no count yet; the 3D backend then
    // reports the cloud it currently shows.
    if (m_displayMode == GraphicsDisplayMode::PointCloud3D
        && hasPointCloudData()
        && m_activeView.pointCloudPointCount > 0U)
    {
        return tr("%1 pts").arg(m_activeView.pointCloudPointCount);
    }
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        && currentFrameView().rangeFrame != nullptr
        && currentFrameView().rangeFrame->xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid)
    {
        return tr("%1x%2 (pixel grid)")
            .arg(currentFrameView().rangeFrame->width)
            .arg(currentFrameView().rangeFrame->height);
    }
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        && resolveSurfaceDisplaySource() == SurfaceDisplaySource::SurfaceMesh
        && hasSurfaceMeshPayload())
    {
        return tr("%1 pts / %2 tris")
            .arg(m_activeView.surfaceMeshPointCount)
            .arg(m_activeView.surfaceMeshTriangleCount);
    }

    return m_vtkBackend->statusSummary();
}

QString GraphicsViewer::colorViewText() const
{
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        && resolveSurfaceDisplaySource() == SurfaceDisplaySource::ScalarImage) {
        return tr("Image / %1").arg(m_imageBackend->colorViewText());
    }
    if (m_displayMode == GraphicsDisplayMode::Range2D && currentFrameView().hasValidRangeFrame())
    {
        const QString colorMode = [&]()
        {
            switch (rangeDisplayOptions().colorMode)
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

QString GraphicsViewer::zoomStatusText() const
{
    if ((m_displayMode != GraphicsDisplayMode::Image2D && m_displayMode != GraphicsDisplayMode::Range2D)
        || !m_imageBackend->hasDisplayableImage())
    {
        return {};
    }

    return tr("%1%").arg(QString::number(m_imageBackend->zoomPercent(), 'f', 0));
}

QString GraphicsViewer::fpsText()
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

void GraphicsViewer::setPointerStatusText(const QString& text)
{
    // Always refresh the overlay layer: payload state can change while the
    // text stays empty, so an equal cache must not pin a stale coordinate on
    // a cleared view. The overlay itself deduplicates unchanged text.
    m_pointerStatusText = text;
    if (m_viewportOverlay != nullptr)
    {
        m_viewportOverlay->setPointerText(currentDisplayHasPayload() ? text : QString());
    }
}

void GraphicsViewer::showViewportMessage(const QString& text, const ViewportMessageKind kind)
{
    m_viewportMessageText = text;
    m_viewportMessageKind = kind;
    syncViewportOverlayMessage();
}

void GraphicsViewer::clearViewportMessage()
{
    m_viewportMessageText.clear();
    syncViewportOverlayMessage();
}

void GraphicsViewer::openFileFromDialog()
{
    using GraphicsLoadFormatPlan::Context;
    using GraphicsLoadFormatPlan::Group;
    const QString supportedPatterns = GraphicsLoadFormatPlan::patterns(Context::File).join(QLatin1Char(' '));
    const QString imagePatterns = GraphicsLoadFormatPlan::patterns(Context::File, Group::Images).join(QLatin1Char(' '));
    const QString scenePatterns = GraphicsLoadFormatPlan::patterns(Context::File, Group::Scene).join(QLatin1Char(' '));
    // The dialog runs a nested event loop in which this viewer can be closed.
    const QPointer<GraphicsViewer> self(this);
    const QString fileName = GraphicsEngineFileDialog::openFileName(
        this,
        tr("Load a file"),
        QDir::currentPath(),
        tr("Supported (%1);;Image (%2);;Scene and range (%3)").arg(supportedPatterns, imagePatterns, scenePatterns));

    if (!self || fileName.isEmpty())
    {
        return;
    }

    loadFileInternal(fileName, true);
}

GraphicsSaveSnapshot GraphicsViewer::saveSnapshotForSave() const
{
    GraphicsSaveSnapshot snapshot;
    snapshot.frame = m_activeView.root;
    snapshot.scene = sceneSnapshot();
    snapshot.selected.rangeId = m_activeView.activeRangeResourceId.toStdString();
    snapshot.selected.range = currentFrameView().rangeFrame;
    snapshot.selected.rangeView = m_activeView.rangeInitialView;
    snapshot.selected.pointCloudId = m_activeView.activePointCloudResourceId.toStdString();
    snapshot.selected.pointCloud = m_activeView.pointCloudData;
    snapshot.selected.pointCloudView = m_activeView.pointCloudInitialView;
    snapshot.selected.surfaceId = m_activeView.activeSurfaceResourceId.toStdString();
    snapshot.selected.surface = m_activeView.surfaceMeshData;
    snapshot.selected.surfaceView = m_activeView.surfaceInitialView;
    return snapshot;
}

void GraphicsViewer::saveCurrentData()
{
    saveFromDialog(false);
}

void GraphicsViewer::saveCurrentImage()
{
    saveFromDialog(true);
}

void GraphicsViewer::saveFromDialog(const bool currentImageOnly)
{
    // Do not capture a snapshot or open the Save dialog just to discover that
    // the single coordinator slot is occupied. A reentrant submission between
    // this check and submit() is still rejected by the coordinator below.
    if (m_saveCoordinator->isBusy())
    {
        return;
    }

    GraphicsSaveProfiler::Session saveProfile(currentImageOnly
        ? QStringLiteral("GraphicsEngine::saveCurrentImage")
        : QStringLiteral("GraphicsEngine::saveCurrentData"));
    GraphicsSaveSnapshot snapshot;
    if (!currentImageOnly)
    {
        GraphicsSaveProfiler::StageTimer stage("snapshot.frame");
        snapshot = saveSnapshotForSave();
    }
    {
        GraphicsSaveProfiler::StageTimer stage("snapshot.image");
        if (currentImageOnly || (m_displayMode != GraphicsDisplayMode::Surface3D
            && m_displayMode != GraphicsDisplayMode::PointCloud3D))
        {
            snapshot.image = m_imageBackend->saveImageSource();
        }
    }
    if (!snapshot.hasFrame() && !snapshot.image.isValid())
    {
        return;
    }

    GraphicsSaveFormatPlan::Prepared prepared;
    {
        GraphicsSaveProfiler::StageTimer stage("prepare.plan");
        prepared = currentImageOnly
            ? GraphicsSaveFormatPlan::prepare(
                  GraphicsDisplayMode::Image2D, GraphicsSaveFormatPlan::Action::CurrentImage, snapshot)
            : GraphicsSaveFormatPlan::prepare(
                  m_displayMode, GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
    }

    QString selectedFilter;
    QString selectedPath;
    // The dialog runs a nested event loop in which this viewer can be closed;
    // the captured snapshot is then dropped without touching the engine.
    const QPointer<GraphicsViewer> self(this);
    {
        GraphicsSaveProfiler::StageTimer stage("dialog");
        selectedPath = GraphicsEngineFileDialog::saveFileName(
            this,
            currentImageOnly ? tr("Save current image") : tr("Save data"),
            QDir::current().filePath(QStringLiteral("untitled.%1").arg(prepared.defaultExtension)),
            prepared.filters.join(QStringLiteral(";;")),
            &selectedFilter);
    }
    if (!self || selectedPath.isEmpty())
    {
        return;
    }
    saveProfile.setDestination(selectedPath);
    const QString resultSummary = saveResultSummary(snapshot, selectedPath);

    GraphicsSaveFormatPlan::Request request;
    request.plan = std::move(prepared);
    request.snapshot = std::move(snapshot);
    request.destination = selectedPath;
    request.selectedFilter = selectedFilter;

    GraphicsSaveCoordinator::Submission submission;
    {
        GraphicsSaveProfiler::StageTimer stage("write.submit");
        submission = m_saveCoordinator->submit(std::move(request));
    }
    if (submission.status == GraphicsSaveCoordinator::SubmitStatus::Accepted)
    {
        // A save is not a long task: the viewer stays interactive, and the
        // snapshot is immutable, so clearing or replacing the frame from here
        // on does not change what the worker writes.
        m_saveResultSummary = resultSummary;
        m_saveDestination = selectedPath;
        m_chrome->setSaveInProgress(true);
        m_saveOverlayText = tr("Saving %1…").arg(QFileInfo(selectedPath).fileName());
        syncViewportOverlayMessage();
        emit saveStarted(submission.jobId, selectedPath);
        return;
    }
    if (submission.status == GraphicsSaveCoordinator::SubmitStatus::Busy)
    {
        // The UI cannot start a second save; a programmatic re-entry simply returns.
        return;
    }
}

void GraphicsViewer::handleSaveFinished(
    const quint64 jobId, const QString& filePath, const bool success, const QString& error)
{
    // Report the result before presenting it. A saveFinished consumer may close
    // this viewer, so the engine is not used after the signal.
    const QPointer<GraphicsViewer> self(this);
    m_chrome->setSaveInProgress(false);
    m_saveOverlayText.clear();
    syncViewportOverlayMessage();
    refreshStatusBar();
    const QString summary = m_saveResultSummary;
    m_saveResultSummary.clear();
    // Validation failures finish without a published path; the message and log
    // still name the destination the user chose in the dialog.
    const QString destination = filePath.isEmpty() ? m_saveDestination : filePath;
    m_saveDestination.clear();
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
    emit saveFinished(jobId, filePath, success, error);
    if (!self)
    {
        return;
    }
    if (!success)
    {
        GraphicsEngineMessageBox::saveFailed(this, destination, error);
        if (!self) return;
        // Keep a short error marker in the viewport bubble after the dialog.
        m_viewportMessageText = tr("Save failed: %1").arg(QFileInfo(destination).fileName());
        m_viewportMessageKind = ViewportMessageKind::Error;
        syncViewportOverlayMessage();
    }
}

std::uint64_t GraphicsViewer::advanceMeasurementGeneration(const QString& sourceId)
{
    const QString key = AnalysisSourceResolver::canonicalSourceId(sourceId);
    std::uint64_t& generation = m_sourceState.measurementGenerations[key];
    if (generation < (std::numeric_limits<std::uint64_t>::max)())
    {
        ++generation;
    }
    return generation;
}

std::uint64_t GraphicsViewer::measurementGeneration(const QString& sourceId) const noexcept
{
    const auto it = m_sourceState.measurementGenerations.constFind(AnalysisSourceResolver::canonicalSourceId(sourceId));
    return it == m_sourceState.measurementGenerations.cend() ? 0 : it.value();
}

AnalysisSourceResolver GraphicsViewer::analysisSourceResolver() const
{
    return AnalysisSourceResolver({
        m_displayMode,
        currentFrameView(),
        m_imageBackend->activeSource(),
        measurementGeneration(AnalysisSourceResolver::canonicalSourceId(m_imageBackend->activeSource())),
        m_activeView.imageSourcePixelText,
        m_imageBackend->analysisRangeChannel(),
        m_activeChannel,
        !currentFrameView().hasValidImage()
            && !currentFrameView().hasValidRangeFrame()
            && (hasSurfaceMeshPayload() || m_activeView.pointCloudData != nullptr)
    });
}

AnalysisDataset GraphicsViewer::calculateAnalysisDataset(
    const MeasurementSnapshot& snapshot,
    AnalysisRequest& request, std::optional<GraphicsLengthDisplayUnit> lengthUnit,
    const bool liveRecalculation) const
{
    return calculateSnapshotAnalysisDataset(snapshot, request,
        lengthUnit.value_or(tabLengthDisplayUnit(snapshot.sourceId)), liveRecalculation);
}

AnalysisDataset GraphicsViewer::calculateSnapshotAnalysisDataset(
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
        && snapshot.rangeFrame)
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
        return AnalysisCalculator::fromRangeFrame(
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
        return AnalysisCalculator::fromGraphicsImage(image, request);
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
        return AnalysisCalculator::fromImage(image, request);
    }

    throw std::runtime_error("The captured source payload is not valid for analysis.");
}

std::shared_ptr<const GraphicsFrame> GraphicsViewer::liveSourceFrame(const QString& sourceId) const noexcept
{
    const QString canonicalSource = AnalysisSourceResolver::canonicalSourceId(sourceId);
    if (auto root = rootOfPage(canonicalSource)) return root;
    // The default analysis source names the single displayed image or range of the active root.
    return canonicalSource == QStringLiteral("__default__") ? m_activeView.root : nullptr;
}

const GraphicsFrame* GraphicsViewer::sourceProvenanceFrame(const QString& resourceId) const noexcept
{
    // Each page belongs to one source root, whose metadata stays attributed to that source.
    return liveSourceFrame(resourceId).get();
}

std::optional<MeasurementSnapshot> GraphicsViewer::captureLiveSnapshot(
    const QString& sourceId,
    const AnalysisSourceKind kind,
    const std::optional<RangeFrameChannel> rangeChannel) const
{
    const QString canonicalSource = AnalysisSourceResolver::canonicalSourceId(sourceId);
    QString pageResourceId;
    std::shared_ptr<const GraphicsFrame> frame = rootOfPage(canonicalSource, &pageResourceId);
    if (frame == nullptr && canonicalSource == QStringLiteral("__default__")) frame = m_activeView.root;
    if (frame == nullptr)
    {
        return std::nullopt;
    }

    bool matched = false;
    std::optional<MeasurementSnapshot> snapshot;
    const std::uint64_t generation = measurementGeneration(canonicalSource);
    if (kind == AnalysisSourceKind::Image)
    {
        for (const GraphicsImageResource& resource : frame->images())
        {
            if ((!pageResourceId.isEmpty() && QString::fromStdString(resource.descriptor.id) == pageResourceId)
                || (canonicalSource == QStringLiteral("__default__") && frame->images().size() == 1))
            {
                snapshot = MeasurementSnapshot::fromGraphicsImage(
                    canonicalSource, generation, resource.payload);
                const GraphicsFrame* const sourceFrame = sourceProvenanceFrame(canonicalSource);
                if (sourceFrame != nullptr)
                {
                    snapshot->producerFrameId = QString::fromStdString(sourceFrame->metadata().frameId);
                }
                matched = true;
                break;
            }
        }
    }
    else
    {
        for (const GraphicsRangeResource& resource : frame->ranges())
        {
            if (((!pageResourceId.isEmpty() && QString::fromStdString(resource.descriptor.id) == pageResourceId)
                 || (canonicalSource == QStringLiteral("__default__") && frame->ranges().size() == 1))
                && rangeChannel.has_value()
                && rangeFrameHasChannel(resource.payload, *rangeChannel))
            {
                snapshot = MeasurementSnapshot::fromRangeFrame(
                    canonicalSource,
                    generation,
                    std::shared_ptr<const RangeFrame>(frame, &resource.payload),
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

bool GraphicsViewer::liveBindingAvailable(const LiveAnalysisBinding& binding) const
{
    if (binding.fieldUnavailable
        || binding.sourceRegistryEpoch != m_sourceState.liveSourceRegistryEpoch
        || binding.sourceEpoch != m_sourceState.liveSourceEpochs.value(binding.sourceId, 0)
        || binding.regionEpoch != m_sourceState.liveRegionEpochs.value(binding.request.region.key(), 0))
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
    QString pageResourceId;
    std::shared_ptr<const GraphicsFrame> frame = rootOfPage(binding.sourceId, &pageResourceId);
    if (frame == nullptr && binding.sourceId == QStringLiteral("__default__")) frame = m_activeView.root;
    if (frame == nullptr)
    {
        return false;
    }
    if (binding.sourceKind == AnalysisSourceKind::Image)
    {
        return std::any_of(frame->images().cbegin(), frame->images().cend(), [&binding, &pageResourceId, frame](const GraphicsImageResource& resource)
        {
            return resource.payload.isValid()
                && ((!pageResourceId.isEmpty() && QString::fromStdString(resource.descriptor.id) == pageResourceId)
                    || (binding.sourceId == QStringLiteral("__default__") && frame->images().size() == 1));
        });
    }
    return binding.rangeChannel.has_value()
        && std::any_of(frame->ranges().cbegin(), frame->ranges().cend(), [&binding, &pageResourceId, frame](const GraphicsRangeResource& resource)
        {
            return ((!pageResourceId.isEmpty() && QString::fromStdString(resource.descriptor.id) == pageResourceId)
                    || (binding.sourceId == QStringLiteral("__default__") && frame->ranges().size() == 1))
                && rangeFrameHasChannel(resource.payload, *binding.rangeChannel);
        });
}

void GraphicsViewer::handleAnalysisPresented(AnalysisResultPtr result, QWidget* view)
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
    existing->fieldIds = result->dataset != nullptr
        ? analysisFieldIds(*result->dataset) : QVector<QString>{};
    existing->statisticsRow = -1;
    const auto epochIt = m_sourceState.queuedResultEpochs.find(result->resultId);
    const LiveBindingEpochs epochs = epochIt == m_sourceState.queuedResultEpochs.end()
        ? LiveBindingEpochs{existing->sourceId,
                            m_sourceState.liveSourceEpochs.value(existing->sourceId, 0),
                            m_sourceState.liveRegionEpochs.value(result->region.key(), 0),
                            m_sourceState.liveSourceRegistryEpoch}
        : epochIt.value();
    if (epochIt != m_sourceState.queuedResultEpochs.end()) m_sourceState.queuedResultEpochs.erase(epochIt);
    existing->sourceEpoch = epochs.sourceEpoch;
    existing->regionEpoch = epochs.regionEpoch;
    existing->sourceRegistryEpoch = epochs.sourceRegistryEpoch;
    existing->displayedGeneration = result->source.generation;
    existing->fieldUnavailable = false;
    ++existing->requestGeneration;
    plot->setLiveControlVisible(true);
    plot->setLiveControlState(existing->live, liveBindingAvailable(*existing));
}

void GraphicsViewer::handleLivePlotModeRequested(PlotViewWidget* const plot, const bool live)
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

void GraphicsViewer::handleLiveStatisticsModeRequested(const int row, const bool live)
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

QJsonObject GraphicsViewer::liveAnalysisBindingJson(const LiveAnalysisBinding& binding) const
{
    const auto mode = binding.statisticsRow >= 0 ? QStringLiteral("measure")
        : binding.request.mode == AnalysisMode::Histogram ? QStringLiteral("histogram")
        : binding.request.mode == AnalysisMode::ProjectionProfile ? QStringLiteral("projection") : QStringLiteral("line-profile");
    QJsonArray fields;
    if (binding.statisticsRow >= 0) fields.append(binding.fieldId);
    else for (const auto& field : binding.fieldIds) fields.append(field);
    const bool available = liveBindingAvailable(binding);
    return QJsonObject{{"bindingId", binding.bindingId.toString(QUuid::WithoutBraces)},
        {"kind", binding.statisticsRow >= 0 ? "measure-row" : "plot"}, {"mode", mode},
        {"sourceId", binding.sourceId}, {"sourceKind", binding.sourceKind == AnalysisSourceKind::Image ? "image" : "range"},
        {"rangeChannel", binding.rangeChannel ? QJsonValue(*binding.rangeChannel == RangeFrameChannel::Range ? "range"
            : *binding.rangeChannel == RangeFrameChannel::Intensity ? "intensity" : "confidence") : QJsonValue(QJsonValue::Null)},
        {"roiId", QString::number(binding.request.region.id)}, {"fieldIds", fields},
        {"live", binding.live && available}, {"available", available},
        {"displayedGeneration", QString::number(binding.displayedGeneration)}, {"refreshPending", binding.refreshPending}};
}

QJsonArray GraphicsViewer::liveAnalysisBindings() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    QJsonArray copied;
    for (const auto& binding : m_liveAnalysisBindings)
    {
        if (binding.statisticsRow < 0 && binding.plot.isNull()) continue;
        copied.append(liveAnalysisBindingJson(binding));
    }
    return copied;
}

QJsonArray GraphicsViewer::liveAnalysisBindingsForSource(const GraphicsSourceBinding binding) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (const GraphicsViewer* const owner = authoritativeOwner(); owner != nullptr && owner != this)
    {
        return owner->liveAnalysisBindingsForSource(binding);
    }
    if (slotFor(binding) == nullptr)
    {
        return {};
    }
    const QStringList pageIds = pageIdsForSource(binding);
    if (pageIds.isEmpty())
    {
        return {};
    }
    QSet<QString> tabIds;
    for (const QString& pageId : pageIds)
    {
        tabIds.insert(pageId);
    }
    QJsonArray copied;
    auto collectHost = [&](const GraphicsViewer* host) {
        if (host == nullptr)
        {
            return;
        }
        for (const LiveAnalysisBinding& liveBinding : host->m_liveAnalysisBindings)
        {
            if (liveBinding.statisticsRow < 0 && liveBinding.plot.isNull()) continue;
            if (!tabIds.contains(AnalysisSourceResolver::canonicalSourceId(liveBinding.sourceId))) continue;
            copied.append(host->liveAnalysisBindingJson(liveBinding));
        }
    };
    collectHost(this);
    for (const QPointer<GraphicsViewer>& host : m_detachedHosts)
    {
        if (host != nullptr && host.data() != this)
        {
            collectHost(host.data());
        }
    }
    return copied;
}

bool GraphicsViewer::setLiveAnalysisBinding(const QUuid& bindingId, const bool live)
{
    Q_ASSERT(QThread::currentThread() == thread());
    GraphicsViewer* owningHost = nullptr;
    LiveAnalysisBinding* it = findLiveBinding(bindingId, &owningHost);
    if (it == nullptr && isDetachedHost())
    {
        if (GraphicsViewer* const owner = authoritativeOwner(); owner != nullptr)
        {
            it = owner->findLiveBinding(bindingId, &owningHost);
        }
    }
    if (it == nullptr || owningHost == nullptr || !owningHost->liveBindingAvailable(*it)) return false;
    ++owningHost->m_livePresentationRevision;
    ++it->requestGeneration;
    it->live = live;
    if (it->plot) it->plot->setLiveControlState(live, true);
    else if (it->statisticsRow >= 0) owningHost->m_analysisPanelManager->setStatisticsLiveModeState(it->statisticsRow, live, true);
    if (live) owningHost->recalculateLiveBinding(*it);
    return !live || (it->live && owningHost->liveBindingAvailable(*it));
}

void GraphicsViewer::handleHistogramBinSettingsRequested(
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
        ++it->requestGeneration;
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
        || it->regionEpoch != m_sourceState.liveRegionEpochs.value(it->request.region.key(), 0)
        || it->sourceEpoch != m_sourceState.liveSourceEpochs.value(it->sourceId, 0)
        || it->sourceRegistryEpoch != m_sourceState.liveSourceRegistryEpoch)
    {
        AnalysisResult stale = AnalysisResultFactory::error(
            request,
            snapshot,
            AnalysisErrorCode::UnsupportedSource,
            QStringLiteral("The source frame changed; Histogram bin settings were not applied to a different frame."));
        queueAnalysisResult(std::move(stale));
        return;
    }
    try
    {
        AnalysisDataset analysisData = calculateAnalysisDataset(*snapshot, request);
        const QVector<QString> currentFieldIds = analysisFieldIds(analysisData);
        QVector<QString> expectedFieldIds = it->fieldIds;
        std::sort(expectedFieldIds.begin(), expectedFieldIds.end());
        if (!currentFieldIds.isEmpty() && !expectedFieldIds.isEmpty()
            && currentFieldIds != expectedFieldIds)
        {
            queueAnalysisResult(AnalysisResultFactory::error(
                request,
                snapshot,
                AnalysisErrorCode::UnsupportedSource,
                QStringLiteral("The source field changed; Histogram bin settings were not applied to a different field.")));
            return;
        }
        if (plot != nullptr)
        {
            plot->refreshAnalysisDataset(analysisData);
            plot->setAnalysisRequest(request);
            plot->setAnalysisResultId({});
        }
        it->request = request;
        ++it->requestGeneration;
        it->displayedRequest = request;
        it->displayedGeneration = snapshot->generation;
    }
    catch (const std::exception& exception)
    {
        queueAnalysisResult(AnalysisResultFactory::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Histogram recalculation failed: %1").arg(QString::fromUtf8(exception.what()))));
    }
}

void GraphicsViewer::handleLiveRegionChanged(AnalysisRegion region)
{
    ++m_livePresentationRevision;
    const AnalysisRegionKey key = region.key();
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        if (binding.request.region.key() != key
            || binding.regionEpoch != m_sourceState.liveRegionEpochs.value(key, 0))
        {
            continue;
        }
        binding.request.region = region;
        ++binding.requestGeneration;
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

void GraphicsViewer::handleLiveRegionRemoved(const AnalysisRegionKey& regionKey)
{
    ++m_livePresentationRevision;
    std::uint64_t& epoch = m_sourceState.liveRegionEpochs[regionKey];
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
        ++binding.requestGeneration;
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

void GraphicsViewer::refreshLiveAnalysisForSource(const QString& sourceId)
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

void GraphicsViewer::setLiveAnalysisMaxHz(int maxHz)
{
    Q_ASSERT(QThread::currentThread() == thread());
    m_liveAnalysisMaxHz = std::clamp(maxHz, GraphicsLiveAnalysisLimits::kMinimumHz, GraphicsLiveAnalysisLimits::kMaximumHz);
}

void GraphicsViewer::flushLiveAnalysis()
{
    // Automatic Live analysis follows what the viewer renders. While hidden, bindings keep
    // refreshPending and showEvent() recalculates them once on the latest committed data.
    if (!isVisible())
    {
        refreshLiveAnalysisAvailability();
        return;
    }
    for (LiveAnalysisBinding& binding : m_liveAnalysisBindings)
    {
        if (!binding.refreshPending) continue;
        binding.refreshPending = false;
        if (binding.live && liveBindingAvailable(binding)) recalculateLiveBinding(binding);
        else if (m_diagnosticsEnabled) ++m_liveAnalysisSkipped;
    }
    refreshLiveAnalysisAvailability();
}

void GraphicsViewer::refreshLiveAnalysisAvailability()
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

void GraphicsViewer::clearLiveAnalysisBindings()
{
    ++m_livePresentationRevision;
    m_liveAnalysisBindings.clear();
    m_sourceState.liveRegionEpochs.clear();
    m_sourceState.liveSourceEpochs.clear();
    m_sourceState.queuedResultEpochs.clear();
    m_analysisPanelManager->setStatisticsLiveControlsVisible(false);
}

void GraphicsViewer::invalidateLiveSource(const QString& sourceId)
{
    std::uint64_t& epoch = m_sourceState.liveSourceEpochs[AnalysisSourceResolver::canonicalSourceId(sourceId)];
    if (epoch < (std::numeric_limits<std::uint64_t>::max)())
    {
        ++epoch;
    }
    refreshLiveAnalysisAvailability();
}

void GraphicsViewer::recalculateLiveBinding(LiveAnalysisBinding& binding)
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
            : (snapshot->rangeFrame ? snapshot->rangeFrame->width : 0);
        const int height = snapshot->nativeImage.has_value() ? snapshot->nativeImage->height
            : (snapshot->rangeFrame ? snapshot->rangeFrame->height : 0);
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
        AnalysisDataset analysisData = calculateAnalysisDataset(*snapshot, request, {}, true);
        if (liveTimer.isValid())
        {
            m_diagnosticLiveAnalysis.add(liveTimer.nsecsElapsed() / 1000);
            liveTimer.invalidate();
        }
        applyLiveAnalysisDataset(binding, std::move(request), std::move(analysisData), snapshot->generation);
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

void GraphicsViewer::applyLiveAnalysisDataset(LiveAnalysisBinding& binding,
    AnalysisRequest request, AnalysisDataset analysisData, const std::uint64_t generation)
{
    QElapsedTimer elapsed;
    if (m_diagnosticsEnabled) elapsed.start();
    const auto timing = qScopeGuard([this, &elapsed]()
    { if (elapsed.isValid()) m_diagnosticLiveAnalysisGui.add(elapsed.nsecsElapsed() / 1000); });
    if (binding.statisticsRow >= 0)
    {
        if (m_analysisPanelManager->statisticsEntryIdAt(binding.statisticsRow) != binding.statisticsEntryId)
            return;
        const auto statistic = std::find_if(analysisData.statistics.cbegin(), analysisData.statistics.cend(),
                                            [&binding](const AnalysisStatistics& value)
                                            { return QString::fromStdString(value.field.id) == binding.fieldId; });
        if (statistic == analysisData.statistics.cend())
        {
            if (analysisFieldIds(analysisData).isEmpty()) return;
            binding.fieldUnavailable = true;
            binding.live = false;
            m_analysisPanelManager->setStatisticsLiveModeState(
                binding.statisticsRow, false, false);
            refreshLiveAnalysisAvailability();
            return;
        }
        analysisData.statistics = {*statistic};
        analysisData.resultTime = QDateTime::currentDateTime();
        if (!m_analysisPanelManager->updateStatisticsEntryAt(
                binding.statisticsRow, binding.statisticsEntryId, analysisData)) return;
        binding.request = request;
        binding.displayedRequest = request;
        binding.displayedGeneration = generation;
    }
    else if (binding.plot != nullptr)
    {
        const QVector<QString> currentFieldIds = analysisFieldIds(analysisData);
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
        binding.plot->refreshAnalysisDataset(analysisData);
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

void GraphicsViewer::showAnalysisFromRequest(AnalysisRequest request)
{
    queueAnalysisResult(calculateAnalysisRequest(std::move(request)));
}

AnalysisResultPtr GraphicsViewer::requestAnalysis(AnalysisRequest request, bool present)
{
    Q_ASSERT(QThread::currentThread() == thread());
    return queueAnalysisResult(calculateAnalysisRequest(std::move(request)), present);
}

QVector<AnalysisResultPtr> GraphicsViewer::analysisResults() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    // #854 F3: the Originating GV reads the full authoritative store; a Detached GV
    // reads only results owned by its attached tabs.
    if (!isDetachedHost())
    {
        return m_analysisResultStore.results();
    }
    QVector<AnalysisResultPtr> scoped;
    for (const AnalysisResultPtr& result : analysisStore().results())
    {
        if (resultOwnedByAttachedTab(result))
        {
            scoped.push_back(result);
        }
    }
    return scoped;
}

QVector<AnalysisResultPtr> GraphicsViewer::analysisResultsForSource(const GraphicsSourceBinding binding) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (const GraphicsViewer* const owner = authoritativeOwner(); owner != nullptr && owner != this)
    {
        return owner->analysisResultsForSource(binding);
    }
    if (slotFor(binding) == nullptr)
    {
        return {};
    }
    QVector<AnalysisResultPtr> matching;
    for (const AnalysisResultPtr& result : analysisStore().results())
    {
        if (result != nullptr && result->source.sourceBinding.has_value()
            && *result->source.sourceBinding == binding)
        {
            matching.push_back(result);
        }
    }
    return matching;
}

AnalysisResultPtr GraphicsViewer::analysisResult(const QUuid& id) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    for (const auto& result : analysisStore().results())
    {
        if (result && result->resultId == id)
        {
            if (isDetachedHost() && !resultOwnedByAttachedTab(result))
            {
                return {};
            }
            return result;
        }
    }
    return {};
}

std::optional<PlotInteractionState> GraphicsViewer::analysisInteraction(const QUuid& resultId) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    return plot ? std::optional<PlotInteractionState>(plot->interactionState()) : std::nullopt;
}
bool GraphicsViewer::setAnalysisInteraction(const QUuid& resultId, const PlotInteractionState& state)
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    return plot && plot->setInteractionState(state);
}
bool GraphicsViewer::clearAnalysisInteraction(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    if (!plot) return false;
    plot->clearInteractionState(); return true;
}

std::optional<PlotViewSettings> GraphicsViewer::analysisViewSettings(const QUuid& resultId) const
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    return plot ? std::optional<PlotViewSettings>(plot->viewSettings()) : std::nullopt;
}
bool GraphicsViewer::setAnalysisViewSettings(const QUuid& resultId, const PlotViewSettings& settings)
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    return plot && plot->setViewSettings(settings);
}
bool GraphicsViewer::fitAnalysisView(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    auto* plot = m_analysisPanelManager->plotForResult(resultId);
    if (!plot) return false;
    plot->fitToData(); return true;
}

AnalysisResultPtr GraphicsViewer::requestAnalysis(AnalysisRequest request, MeasurementSnapshot snapshot, bool present)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const auto unit = snapshot.rangeFrame ? std::optional<GraphicsLengthDisplayUnit>(GraphicsLengthDisplayUnit::Automatic) : std::nullopt;
    return queueAnalysisResult(calculateCapturedAnalysis(std::move(request), std::move(snapshot), unit), present, false);
}

AnalysisResult GraphicsViewer::calculateAnalysisRequest(AnalysisRequest request)
{
    const auto withLiveBinding = [this](AnalysisResult result) {
        stampLiveSourceBinding(result);
        return result;
    };
    const QString unsupportedReason = AnalysisCalculator::unsupportedReason(request);
    if (!unsupportedReason.isEmpty())
    {
        return withLiveBinding(AnalysisResultFactory::error(
            request,
            std::nullopt,
            AnalysisErrorCode::InvalidRequest,
            unsupportedReason));
    }

    const AnalysisSourceResolver resolver = analysisSourceResolver();
    std::optional<MeasurementSnapshot> snapshot = resolver.capture(request);
    if (!snapshot.has_value())
    {
        return withLiveBinding(resolver.missingSource(
            request,
            QStringLiteral("No accepted GraphicsFrame source is available for this analysis.")));
    }

    if (request.region.sourceId.trimmed().isEmpty())
    {
        request.region.sourceId = snapshot->sourceId;
    }
    else if (AnalysisSourceResolver::canonicalSourceId(request.region.sourceId) != snapshot->sourceId)
    {
        return withLiveBinding(AnalysisResultFactory::error(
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
            snapshot->producerFrameId = QString::fromStdString(sourceFrame->metadata().frameId);
        }
    }

    return withLiveBinding(calculateCapturedAnalysis(std::move(request), std::move(snapshot)));
}

AnalysisResult GraphicsViewer::calculateCapturedAnalysis(AnalysisRequest request, std::optional<MeasurementSnapshot> snapshot,
                                                       std::optional<GraphicsLengthDisplayUnit> lengthUnit)
{
    Q_ASSERT(snapshot.has_value());
    return calculateSnapshotAnalysis(std::move(request), std::move(*snapshot),
        lengthUnit.value_or(tabLengthDisplayUnit(snapshot->sourceId)));
}

AnalysisResult GraphicsViewer::calculateSnapshotAnalysis(AnalysisRequest request, MeasurementSnapshot captured)
{
    return calculateSnapshotAnalysis(std::move(request), std::move(captured), GraphicsLengthDisplayUnit::Automatic);
}

AnalysisResult GraphicsViewer::calculateSnapshotAnalysis(AnalysisRequest request, MeasurementSnapshot captured,
                                                       const GraphicsLengthDisplayUnit lengthUnit)
{
    std::optional<MeasurementSnapshot> snapshot{std::move(captured)};
    const auto& source = *snapshot;
    const auto reason = AnalysisCalculator::unsupportedReason(request);
    if (!reason.isEmpty()) return AnalysisResultFactory::error(request, snapshot, AnalysisErrorCode::InvalidRequest, reason);
    if (!source.isValid()) return AnalysisResultFactory::error(request, snapshot, AnalysisErrorCode::EmptySource, QStringLiteral("Captured analysis source is invalid."));
    if (!request.region.sourceId.isEmpty() && request.region.sourceId != source.sourceId)
        return AnalysisResultFactory::error(request, snapshot, AnalysisErrorCode::UnsupportedSource, QStringLiteral("The request does not identify the captured source."));
    request.region.sourceId = source.sourceId;
    try
    {
        QElapsedTimer diagnosticTiming;
        if (graphicsDiagnosticLog().isDebugEnabled()) diagnosticTiming.start();
        AnalysisDataset analysisData = calculateSnapshotAnalysisDataset(*snapshot, request, lengthUnit, false);
        if (diagnosticTiming.isValid()) logGraphicsDiagnostic("analysis_calculation", {
            {"mode", static_cast<int>(request.mode)}, {"sourceId", snapshot->sourceId},
            {"generation", QString::number(snapshot->generation)}, {"elapsedUs", diagnosticTiming.nsecsElapsed() / 1000.0}});

        qInfo().nospace() << "[GraphicsEngine] Analysis calculated: mode="
                          << static_cast<int>(analysisData.mode)
                          << ", series=" << analysisData.series.size()
                          << ", statistics=" << analysisData.statistics.size()
                          << ", generation=" << snapshot->generation;
        return (AnalysisResultFactory::fromDataset(
            std::move(analysisData),
            request,
            *snapshot));
    }
    catch (const std::invalid_argument& exception)
    {
        return (AnalysisResultFactory::error(
            request,
            snapshot,
            AnalysisErrorCode::InvalidRequest,
            QStringLiteral("Analysis request is unsupported: %1").arg(
                QString::fromUtf8(exception.what()))));
    }
    catch (const std::exception& exception)
    {
        return (AnalysisResultFactory::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Analysis calculation failed: %1").arg(QString::fromUtf8(exception.what()))));
    }
    catch (...)
    {
        return (AnalysisResultFactory::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Analysis calculation failed with an unknown error.")));
    }
}

void GraphicsViewer::recalculateHistogramFromPlot(const QUuid& resultId, AnalysisRequest request)
{
    recalculateAnalysis(resultId, std::move(request), std::nullopt, true);
}

AnalysisResultPtr GraphicsViewer::recalculateAnalysis(const QUuid& resultId, AnalysisRequest request,
    std::optional<MeasurementSnapshot> snapshot, bool present)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const auto parent = analysisResult(resultId); if (!parent) return nullptr;
    const bool explicitCapture = snapshot.has_value();
    const auto refuse = [&](AnalysisErrorCode code, const QString& diagnostic) {
        auto result = AnalysisResultFactory::error(request, snapshot, code, diagnostic);
        result.parentResultId = resultId;
        return queueAnalysisResult(std::move(result), present, !explicitCapture);
    };
    if (request.mode != parent->request.mode || request.sourceKind.value_or(parent->source.kind) != parent->source.kind
        || request.rangeChannel.value_or(parent->source.rangeChannel.value_or(RangeFrameChannel::Range)) != parent->source.rangeChannel.value_or(RangeFrameChannel::Range))
        return refuse(AnalysisErrorCode::InvalidRequest, "Linked recalculation must retain the original mode, source kind and field/channel.");
    request.colorView = parent->request.colorView;
    if (!request.sourceKind) request.sourceKind = parent->source.kind;
    if (!request.rangeChannel) request.rangeChannel = parent->source.rangeChannel;
    const auto unsupported = AnalysisCalculator::unsupportedReason(request);
    if (!unsupported.isEmpty()) return refuse(AnalysisErrorCode::InvalidRequest, unsupported);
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
        auto error = AnalysisResultFactory::error(result.request, std::nullopt, AnalysisErrorCode::UnsupportedSource,
            "The original source field changed; recalculation was refused.");
        error.source = result.source; result = std::move(error);
    }
    result.parentResultId = resultId;
    return queueAnalysisResult(std::move(result), present, !explicitCapture);
}

bool GraphicsViewer::presentAnalysisResult(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const auto result = analysisResult(resultId);
    if (!result) return false;
    queueAnalysisPresentation(result);
    return true;
}

bool GraphicsViewer::closeAnalysisResultViews(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const bool pending = m_pendingAnalysisPresentations.remove(resultId);
    bool closed = m_analysisPanelManager->closeResultViews(resultId) || pending;
    if (!isDetachedHost())
    {
        const QVector<QPointer<GraphicsViewer>> hosts = m_detachedHosts;
        for (const QPointer<GraphicsViewer>& host : hosts)
        {
            if (host != nullptr)
            {
                closed = host->closeAnalysisResultViews(resultId) || closed;
            }
        }
    }
    return closed;
}

bool GraphicsViewer::removeAnalysisResult(const QUuid& resultId)
{
    Q_ASSERT(QThread::currentThread() == thread());
    return removeAnalysisResultFromAuthoritativeStore(resultId);
}

std::optional<GraphicsSourceBinding> GraphicsViewer::liveSourceBindingForPage(const QString& sourceId) const noexcept
{
    const QString key = AnalysisSourceResolver::canonicalSourceId(sourceId);
    if (key == QStringLiteral("__default__"))
    {
        if (m_activeView.hasActiveSource && m_activeView.activeSlot < m_sourceState.sourceSlots.size())
        {
            const SourceSlot& slot = m_sourceState.sourceSlots[m_activeView.activeSlot];
            if (slot.active && slot.binding.valid())
            {
                return slot.binding;
            }
        }
        return std::nullopt;
    }
    const auto page = m_sourceState.pageKeys.constFind(key);
    if (page != m_sourceState.pageKeys.cend() && page->first < m_sourceState.sourceSlots.size())
    {
        const SourceSlot& slot = m_sourceState.sourceSlots[page->first];
        if (slot.active && slot.binding.valid())
        {
            return slot.binding;
        }
    }
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active)
        {
            continue;
        }
        for (const PageEntry& entry : slot.pages)
        {
            if (entry.pageId == key && slot.binding.valid())
            {
                return slot.binding;
            }
        }
    }
    if (!isDetachedHost())
    {
        const auto detached = m_detachedTabBindings.constFind(key);
        if (detached != m_detachedTabBindings.cend() && detached->binding.valid())
        {
            return detached->binding;
        }
    }
    else if (const GraphicsViewer* const owner = authoritativeOwner(); owner != nullptr && owner != this)
    {
        return owner->liveSourceBindingForPage(key);
    }
    return std::nullopt;
}

void GraphicsViewer::stampLiveSourceBinding(AnalysisResult& result) const noexcept
{
    if (result.source.sourceBinding.has_value())
    {
        return;
    }
    std::optional<GraphicsSourceBinding> binding;
    if (!result.source.sourceId.trimmed().isEmpty())
    {
        binding = liveSourceBindingForPage(result.source.sourceId);
    }
    if (!binding.has_value() && !result.region.sourceId.trimmed().isEmpty())
    {
        binding = liveSourceBindingForPage(result.region.sourceId);
    }
    if (binding.has_value())
    {
        result.source.sourceBinding = *binding;
    }
}

AnalysisResultPtr GraphicsViewer::queueAnalysisResult(AnalysisResult result, bool present, bool stampSourceBinding)
{
    // Tab-originated records are tab-qualified by their region's tab identity;
    // explicit captured snapshots and legacy default-source records keep theirs.
    if (result.source.sourceId.isEmpty() && tabEntryFor(result.region.sourceId) != nullptr)
    {
        result.source.sourceId = result.region.sourceId;
    }
    if (stampSourceBinding)
    {
        stampLiveSourceBinding(result);
    }
    const auto published = analysisStore().append(std::move(result));
    const QString sourceId = AnalysisSourceResolver::canonicalSourceId(published->source.sourceId);
    const LiveBindingEpochs epochs{
        sourceId, m_sourceState.liveSourceEpochs.value(sourceId, 0),
        m_sourceState.liveRegionEpochs.value(published->region.key(), 0), m_sourceState.liveSourceRegistryEpoch};
    m_sourceState.queuedResultEpochs.insert(published->resultId, epochs);
    if (isDetachedHost())
    {
        if (GraphicsViewer* const owner = m_authoritativeOwner.data(); owner != nullptr && owner != this)
        {
            owner->m_sourceState.queuedResultEpochs.insert(published->resultId, {
                sourceId, owner->m_sourceState.liveSourceEpochs.value(sourceId, 0),
                owner->m_sourceState.liveRegionEpochs.value(published->region.key(), 0),
                owner->m_sourceState.liveSourceRegistryEpoch});
        }
    }
    if (present) queueAnalysisPresentation(published);
    return published;
}

QVector<QUuid> GraphicsViewer::drainPendingAnalysisPresentationsForSource(const QString& tabId)
{
    QVector<QUuid> drained;
    if (tabId.isEmpty() || m_pendingAnalysisPresentations.isEmpty())
    {
        return drained;
    }
    QHash<QUuid, AnalysisResultPtr> stored;
    for (const AnalysisResultPtr& candidate : analysisStore().results())
    {
        if (candidate != nullptr)
        {
            stored.insert(candidate->resultId, candidate);
        }
    }
    for (auto it = m_pendingAnalysisPresentations.begin(); it != m_pendingAnalysisPresentations.end();)
    {
        const auto found = stored.constFind(it.key());
        const bool matches = found != stored.cend()
            && (AnalysisSourceResolver::canonicalSourceId(found.value()->source.sourceId) == tabId
                || AnalysisSourceResolver::canonicalSourceId(found.value()->region.sourceId) == tabId);
        if (matches)
        {
            drained.push_back(it.key());
            it = m_pendingAnalysisPresentations.erase(it);
        }
        else
        {
            ++it;
        }
    }
    return drained;
}

void GraphicsViewer::queueAnalysisPresentation(AnalysisResultPtr published)
{
    if (m_pendingAnalysisPresentations.contains(published->resultId)) return;
    const auto ticket = ++m_analysisPresentationSequence;
    m_pendingAnalysisPresentations.insert(published->resultId, ticket);
    // Opening an analysis tab changes the splitter layout. Queue that work so
    // a context-menu/overlay event finishes before it can resize the active
    // Range2D view or receive another live frame.
    QMetaObject::invokeMethod(this, [this, published, ticket]()
    {
        if (m_pendingAnalysisPresentations.value(published->resultId) != ticket || !analysisStore().contains(published->resultId))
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

void GraphicsViewer::updateLineProfileFromAnalysis(PlotViewWidget* const source, const QLine line)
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
            queueAnalysisResult(AnalysisResultFactory::error(
                request,
                snapshot,
                AnalysisErrorCode::UnsupportedSource,
                QStringLiteral("The displayed source frame is no longer available for this line edit.")));
            return;
        }
        try
        {
            AnalysisDataset analysisData = calculateAnalysisDataset(*snapshot, request);
            if (!analysisData.region.line.isNull())
            {
                m_imageBackend->setLineProfileLine(
                    liveBinding->sourceId, liveBinding->request.region.id, analysisData.region.line);
            }
            const std::optional<QUuid> parentResultId = source->analysisResultId().isNull()
                ? std::nullopt : std::optional<QUuid>(source->analysisResultId());
            queueAnalysisResult(AnalysisResultFactory::fromDataset(
                std::move(analysisData), request, *snapshot, parentResultId));
        }
        catch (const std::exception& exception)
        {
            queueAnalysisResult(AnalysisResultFactory::error(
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
        for (const AnalysisResultPtr& result : analysisStore().results())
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
        queueAnalysisResult(AnalysisResultFactory::error(
            request,
            snapshot,
            AnalysisErrorCode::UnsupportedSource,
            QStringLiteral("The line profile source is no longer the active accepted source.")));
        return;
    }

    try
    {
        if (!snapshot->isValid())
        {
            queueAnalysisResult(AnalysisResultFactory::error(request, snapshot, AnalysisErrorCode::EmptySource,
                QStringLiteral("The captured source payload is not valid for this line profile.")));
            return;
        }
        AnalysisDataset analysisData = calculateSnapshotAnalysisDataset(
            *snapshot, request, tabLengthDisplayUnit(snapshot->sourceId), true);
        if (!analysisData.region.line.isNull())
        {
            m_imageBackend->setLineProfileLine(analysisData.region.sourceId, analysisData.region.id, analysisData.region.line);
        }
        queueAnalysisResult(AnalysisResultFactory::fromDataset(
            std::move(analysisData),
            request,
            *snapshot,
            parentResultId));
    }
    catch (const std::exception& exception)
    {
        queueAnalysisResult(AnalysisResultFactory::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Line profile calculation failed: %1").arg(QString::fromUtf8(exception.what()))));
    }
    catch (...)
    {
        queueAnalysisResult(AnalysisResultFactory::error(
            request,
            snapshot,
            AnalysisErrorCode::CalculationFailed,
            QStringLiteral("Line profile calculation failed with an unknown error.")));
    }
}

void GraphicsViewer::clearAnalysisResults()
{
    // #854 F3 scoped clear: the Originating GV clears only results projected on it
    // (attached tabs + retired-tab history + untagged/snapshot records) and retires
    // their Live bindings without touching a still-open Detached GV's live tab or
    // results; a Detached GV clears only its own attached tabs' results/bindings.
    // With no detached tabs the Originating GV clears the entire store, as before.
    QVector<QUuid> projected;
    if (isDetachedHost())
    {
        for (const AnalysisResultPtr& result : analysisStore().results())
        {
            if (resultOwnedByAttachedTab(result))
            {
                projected.push_back(result->resultId);
            }
        }
    }
    else
    {
        QSet<QString> detachedTabs;
        for (const auto& [tabId, host] : m_detachedTabHosts.asKeyValueRange())
        {
            Q_UNUSED(host);
            detachedTabs.insert(tabId);
        }
        for (const AnalysisResultPtr& result : m_analysisResultStore.results())
        {
            const QString sourceId = AnalysisSourceResolver::canonicalSourceId(result->source.sourceId);
            const QString regionSourceId = AnalysisSourceResolver::canonicalSourceId(result->region.sourceId);
            if (!detachedTabs.contains(sourceId) && !detachedTabs.contains(regionSourceId))
            {
                projected.push_back(result->resultId);
            }
        }
    }
    clearLiveAnalysisBindings();
    m_analysisPanelManager->closeAll();
    for (const QUuid& resultId : projected)
    {
        m_pendingAnalysisPresentations.remove(resultId);
        (void)analysisStore().remove(resultId);
    }
}

QString GraphicsViewer::displayModeText() const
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

void GraphicsViewer::setDiagnosticsEnabled(bool enabled)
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
    m_imageBackend->setDiagnosticsEnabled(enabled);
}

QJsonObject GraphicsViewer::diagnosticSnapshot() const
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!m_diagnosticsEnabled) return {};
    GraphicsDiagnosticBuffers buffers;
    GraphicsDiagnosticBuffers::addFrame(buffers.spans, *m_activeView.root, false);
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
        if (slot.active && slot.root != nullptr && slot.root != m_activeView.root)
            GraphicsDiagnosticBuffers::addFrame(buffers.spans, *slot.root, false);
    if (currentFrameView().nativeImage) GraphicsDiagnosticBuffers::addImage(buffers.spans, *currentFrameView().nativeImage, false);
    if (currentFrameView().rangeFrame) GraphicsDiagnosticBuffers::addRange(buffers.spans, *currentFrameView().rangeFrame, false);
    if (m_activeView.pointCloudData) GraphicsDiagnosticBuffers::addCloud(buffers.spans, *m_activeView.pointCloudData, false);
    if (m_activeView.surfaceMeshData) GraphicsDiagnosticBuffers::addSurface(buffers.spans, *m_activeView.surfaceMeshData, false);
    if (m_displayedDerivedSource) GraphicsDiagnosticBuffers::addRange(buffers.spans, *m_displayedDerivedSource, false);

    m_vtkBackend->appendDiagnosticBuffers(buffers);
    const auto totals = buffers.totals();
    QJsonArray dimensions;
    for (const auto& image : m_activeView.root->images())
        dimensions.append(QJsonObject{{"kind", "image"}, {"id", QString::fromStdString(image.descriptor.id)},
            {"width", image.payload.width}, {"height", image.payload.height}});
    for (const auto& range : m_activeView.root->ranges())
        dimensions.append(QJsonObject{{"kind", "range"}, {"id", QString::fromStdString(range.descriptor.id)},
            {"width", range.payload.width}, {"height", range.payload.height}});
    return {{"scope", "debug-epoch"}, {"currentRevisionDimensions", dimensions},
        {"currentRevisionResources", QJsonObject{
            {"images", static_cast<qint64>(m_activeView.root->images().size())},
            {"ranges", static_cast<qint64>(m_activeView.root->ranges().size())},
            {"pointClouds", static_cast<qint64>(m_activeView.root->pointClouds().size())},
            {"surfaces", static_cast<qint64>(m_activeView.root->surfaces().size())}}}, {"applyCpuWall", m_diagnosticApply.json()},
        {"imageConversionCpuWall", m_imageBackend->diagnosticTiming()},
        {"vtkRenderCpuWall", m_vtkBackend->diagnosticRenderTiming()},
        {"liveAnalysisCpuWall", m_diagnosticLiveAnalysis.json()},
        {"liveAnalysisGuiWall", m_diagnosticLiveAnalysisGui.json()},
        {"livePresentationWall", m_diagnosticLivePresentation.json()},
        {"livePresentation", QJsonObject{
            {"adaptive", true}, {"inFlight", m_livePresentationWork != nullptr},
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
        {"activeMode", static_cast<int>(m_displayMode)}, {"namedSourceCount", static_cast<qsizetype>(std::count_if(m_sourceState.sourceSlots.begin(), m_sourceState.sourceSlots.end(),
            [](const SourceSlot& slot) { return slot.active && slot.binding.slot != 0U && slot.root != nullptr; }))}};
}
