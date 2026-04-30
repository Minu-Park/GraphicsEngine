#include "GraphicsEngine.h"

#include "engine/backends/ImageViewBackend.h"
#include "engine/backends/VtkViewBackend.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/color/ColorLayerCatalog.h"
#include "engine/analysis/AnalysisDataBuilder.h"
#include "engine/analysis/AnalysisDialogManager.h"
#include "engine/io/GraphicsInputFileLoader.h"

#include <QDir>
#include <QFileDialog>
#include <QPalette>
#include <QStackedLayout>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

#include <optional>
#include <utility>

namespace
{
[[nodiscard]] bool hasValidImage(const GraphicsScenePayload& sceneData) noexcept
{
    return sceneData.image.has_value() && !sceneData.image->isNull();
}

[[nodiscard]] bool hasValidRangeFrame(const GraphicsScenePayload& sceneData) noexcept
{
    return sceneData.rangeFrame.has_value() && sceneData.rangeFrame->isValid();
}

[[nodiscard]] bool hasValidPointCloud(const GraphicsScenePayload& sceneData) noexcept
{
    return sceneData.pointCloud.has_value() && sceneData.pointCloud->isValid();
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

}

GraphicsEngine::GraphicsEngine(QWidget* parent)
    : QWidget(parent)
    , m_rootLayout(new QVBoxLayout(this))
    , m_stackedLayout(new QStackedLayout())
    , m_chrome(new GraphicsEngineChrome(this))
    , m_imageBackend(new ImageViewBackend(this))
    , m_vtkBackend(new VtkViewBackend(this))
    , m_analysisDialogManager(new AnalysisDialogManager(this, this))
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
    m_rootLayout->addWidget(m_chrome->toolBar());
    m_rootLayout->addWidget(backendHost, 1);
    m_rootLayout->addWidget(m_chrome->statusBar());

    connect(m_chrome, &GraphicsEngineChrome::openFileRequested, this, &GraphicsEngine::openFileFromDialog);
    connect(m_chrome, &GraphicsEngineChrome::saveImageRequested, this, &GraphicsEngine::saveCurrent2DImage);
    connect(m_chrome, &GraphicsEngineChrome::displayModeRequested, this, &GraphicsEngine::setDisplayMode);
    connect(m_chrome, &GraphicsEngineChrome::colorViewRequested, this, &GraphicsEngine::setColorView);
    connect(m_chrome, &GraphicsEngineChrome::rangeChannelRequested, this, &GraphicsEngine::setActiveChannel);

    connect(m_imageBackend, &ImageViewBackend::hoverInfoChanged, this, [this](const QString& text)
    {
        if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
        {
            setPointerStatusText(text);
        }
    });
    connect(m_imageBackend, &ImageViewBackend::zoomChanged, this, [this](const qreal)
    {
        if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
        {
            refreshStatusBar();
        }
    });
    connect(m_imageBackend, &ImageViewBackend::analysisRequestCreated, this, &GraphicsEngine::showAnalysisFromRequest);
    connect(m_imageBackend, &ImageViewBackend::analysisViewsClearRequested, this, &GraphicsEngine::closeActiveAnalysisViews);
    connect(m_analysisDialogManager,
            &AnalysisDialogManager::lineProfileLineEdited,
            this,
            &GraphicsEngine::updateLineProfileFromAnalysis);
    connect(m_vtkBackend, &VtkViewBackend::hoverInfoChanged, this, [this](const QString& text)
    {
        if (m_displayMode == GraphicsDisplayMode::Surface3D || m_displayMode == GraphicsDisplayMode::PointCloud3D)
        {
            setPointerStatusText(text);
        }
    });
    m_statusRefreshTimer->setInterval(500);
    connect(m_statusRefreshTimer, &QTimer::timeout, this, [this]()
    {
        refreshStatusBar();
    });
    m_statusRefreshTimer->start();

    applyLightSurfacePolicy();
    setDisplayOptions(m_displayOptions);
    refreshVisibleBackend();
}

void GraphicsEngine::loadFile(const QString& filePath)
{
    // Loading a new file replaces the current scene instead of merging payloads.
    clearData();

    if (GraphicsInputFileLoader::isImageFile(filePath))
    {
        setImage(GraphicsInputFileLoader::loadImage(filePath));
        resetView();
        return;
    }

    if (GraphicsInputFileLoader::isGocatorCsvFile(filePath))
    {
        const auto frame = GraphicsInputFileLoader::loadGocatorCsv(filePath);
        if (frame.has_value())
        {
            setRangeFrame(std::move(*frame));
            setDisplayMode(GraphicsDisplayMode::Surface3D);
            resetView();
        }
        return;
    }

    if (VtkViewBackend::canLoadGeometryFile(filePath))
    {
        if (m_vtkBackend->loadGeometryFile(filePath))
        {
            m_hasStandaloneGeometryData = true;
            m_displayMode = GraphicsDisplayMode::Surface3D;
            noteFramePresented();
            refreshVisibleBackend();
            resetView();
        }
    }
}

void GraphicsEngine::setImage(const QImage& image, const QString& sourcePixelText)
{
    const bool hadImage = hasValidImage(m_sceneData);
    const bool modeChanged = (m_displayMode != GraphicsDisplayMode::Image2D);
    m_hasStandaloneGeometryData = false;
    m_imageSourcePixelText = sourcePixelText;

    m_sceneData.image = image;
    if (image.isNull())
    {
        m_sceneData.image.reset();
        m_imageSourcePixelText.clear();
    }
    else
    {
        noteFramePresented();
    }

    if (!hasValidImage(m_sceneData))
    {
        if (hasValidRangeFrame(m_sceneData))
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
        if (hasValidImage(m_sceneData))
        {
            m_imageBackend->setImage(*m_sceneData.image, m_imageSourcePixelText);
            m_imageBackend->setColorView(m_colorView);
            m_colorView = m_imageBackend->colorView();
        }
        else
        {
            m_imageBackend->clearData();
        }

        updateModeActions();
        m_chrome->setSaveImageEnabled(m_imageBackend->hasDisplayableImage());
        refreshStatusBar();

    }
}

void GraphicsEngine::setRangeFrame(const RangeFrame& frame)
{
    applyRangeFrame(RangeFrame(frame));
}

void GraphicsEngine::setRangeFrame(RangeFrame&& frame)
{
    applyRangeFrame(std::move(frame));
}

void GraphicsEngine::applyRangeFrame(RangeFrame&& frame)
{
    const bool hadRange = hasValidRangeFrame(m_sceneData);
    const bool modeChanged = (m_displayMode != GraphicsDisplayMode::Range2D);
    m_hasStandaloneGeometryData = false;
    m_imageSourcePixelText.clear();
    if (frame.isValid())
    {
        m_sceneData.rangeFrame = std::move(frame);
        if (!rangeFrameHasChannel(*m_sceneData.rangeFrame, m_activeChannel))
        {
            m_activeChannel = RangeFrameChannel::Range;
        }
        noteFramePresented();
    }
    else
    {
        m_sceneData.rangeFrame.reset();
    }

    if (!hasValidRangeFrame(m_sceneData))
    {
        if (hasValidImage(m_sceneData))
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
        if (hasValidRangeFrame(m_sceneData))
        {
            m_imageBackend->setRangeFrame(*m_sceneData.rangeFrame, m_activeChannel);
        }
        else
        {
            m_imageBackend->clearData();
        }

        if (!hadRange)
        {
            updateModeActions();
        }
        m_chrome->setSaveImageEnabled(m_imageBackend->hasDisplayableImage());
        refreshStatusBar();

    }
}

void GraphicsEngine::setPointCloud(const PointCloudData& cloud)
{
    applyPointCloud(PointCloudData(cloud));
}

void GraphicsEngine::setPointCloud(PointCloudData&& cloud)
{
    applyPointCloud(std::move(cloud));
}

void GraphicsEngine::applyPointCloud(PointCloudData&& cloud)
{
    const bool wasPointCloudMode = (m_displayMode == GraphicsDisplayMode::PointCloud3D);
    const bool hadPointCloud = hasPointCloudData();
    m_hasStandaloneGeometryData = false;
    m_imageSourcePixelText.clear();
    if (cloud.isValid())
    {
        m_livePointCloudPointCount = cloud.xyz.size() / 3U;
        m_hasLivePointCloudData = true;
        m_sceneData.pointCloud.reset();
        noteFramePresented();
    }
    else
    {
        m_sceneData.pointCloud.reset();
        m_hasLivePointCloudData = false;
        m_livePointCloudPointCount = 0;
    }
    if (m_hasLivePointCloudData)
    {
        m_displayMode = GraphicsDisplayMode::PointCloud3D;
    }
    else if (hasValidRangeFrame(m_sceneData))
    {
        m_displayMode = GraphicsDisplayMode::Surface3D;
    }
    else if (hasValidImage(m_sceneData))
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
    }

    if (wasPointCloudMode && m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        if (m_hasLivePointCloudData)
        {
            m_vtkBackend->setPointCloud(std::move(cloud));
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
        else if (!m_hasLivePointCloudData)
        {
            refreshStatusBar();
        }
        return;
    }

    refreshVisibleBackend();
    if (m_displayMode == GraphicsDisplayMode::PointCloud3D && m_hasLivePointCloudData)
    {
        m_vtkBackend->setPointCloud(std::move(cloud));
        refreshToolBarSummary();
        refreshStatusBar();
    }
}

void GraphicsEngine::setSceneData(const GraphicsScenePayload& sceneData)
{
    applySceneData(GraphicsScenePayload(sceneData));
}

void GraphicsEngine::setSceneData(GraphicsScenePayload&& sceneData)
{
    applySceneData(std::move(sceneData));
}

void GraphicsEngine::applySceneData(GraphicsScenePayload&& sceneData)
{
    const bool hadPayload = currentDisplayHasPayload();
    const GraphicsDisplayMode previousMode = m_displayMode;
    const bool previousHasImage = hasValidImage(m_sceneData);
    const bool previousHasRange = hasValidRangeFrame(m_sceneData);
    const bool previousHasPointCloud = hasPointCloudData();
    const bool previousHasIntensity = previousHasRange
        && rangeFrameHasChannel(*m_sceneData.rangeFrame, RangeFrameChannel::Intensity);
    const bool previousHasConfidence = previousHasRange
        && rangeFrameHasChannel(*m_sceneData.rangeFrame, RangeFrameChannel::Confidence);

    m_hasStandaloneGeometryData = false;
    m_imageSourcePixelText.clear();
    const GraphicsSceneContent content = sceneData.content;
    GraphicsScenePayload mergedSceneData = std::move(sceneData);
    std::optional<PointCloudData> livePointCloud;
    if (!hasSceneContent(content, GraphicsSceneContent::Image))
    {
        mergedSceneData.image = std::move(m_sceneData.image);
    }
    if (!hasSceneContent(content, GraphicsSceneContent::RangeFrame))
    {
        mergedSceneData.rangeFrame = std::move(m_sceneData.rangeFrame);
    }
    if (hasSceneContent(content, GraphicsSceneContent::PointCloud))
    {
        if (mergedSceneData.pointCloud.has_value() && mergedSceneData.pointCloud->isValid())
        {
            m_livePointCloudPointCount = mergedSceneData.pointCloud->xyz.size() / 3U;
            m_hasLivePointCloudData = true;
            livePointCloud = std::move(mergedSceneData.pointCloud);
        }
        else
        {
            m_hasLivePointCloudData = false;
            m_livePointCloudPointCount = 0;
        }
    }
    mergedSceneData.pointCloud.reset();
    if (!hasSceneContent(content, GraphicsSceneContent::AuxiliaryImages))
    {
        mergedSceneData.intensityImage = std::move(m_sceneData.intensityImage);
        mergedSceneData.confidenceImage = std::move(m_sceneData.confidenceImage);
    }
    m_sceneData = std::move(mergedSceneData);
    if (m_sceneData.image.has_value() && m_sceneData.image->isNull())
    {
        m_sceneData.image.reset();
    }
    if (m_sceneData.rangeFrame.has_value() && !m_sceneData.rangeFrame->isValid())
    {
        m_sceneData.rangeFrame.reset();
    }
    if (hasValidRangeFrame(m_sceneData) && !rangeFrameHasChannel(*m_sceneData.rangeFrame, m_activeChannel))
    {
        m_activeChannel = RangeFrameChannel::Range;
    }

    if (hasValidImage(m_sceneData) || hasValidRangeFrame(m_sceneData) || livePointCloud.has_value())
    {
        noteFramePresented();
    }

    if (!sceneSupportsDisplayMode(m_displayMode))
    {
        m_displayMode = fallbackDisplayMode();
    }

    if (hadPayload && previousMode == m_displayMode && currentDisplayHasPayload())
    {
        switch (m_displayMode)
        {
        case GraphicsDisplayMode::Image2D:
            if (hasValidImage(m_sceneData))
            {
                m_imageBackend->setImage(*m_sceneData.image, m_imageSourcePixelText);
                m_imageBackend->setColorView(m_colorView);
                m_colorView = m_imageBackend->colorView();
            }
            break;

        case GraphicsDisplayMode::Range2D:
            if (hasValidRangeFrame(m_sceneData))
            {
                m_imageBackend->setRangeFrame(*m_sceneData.rangeFrame, m_activeChannel);
            }
            break;

        case GraphicsDisplayMode::Surface3D:
            if (hasValidRangeFrame(m_sceneData))
            {
                m_vtkBackend->setRangeFrame(*m_sceneData.rangeFrame);
            }
            break;

        case GraphicsDisplayMode::PointCloud3D:
            if (livePointCloud.has_value())
            {
                m_vtkBackend->setPointCloud(std::move(*livePointCloud));
            }
            break;
        }

        const bool availabilityChanged = previousHasImage != hasValidImage(m_sceneData)
            || previousHasRange != hasValidRangeFrame(m_sceneData)
            || previousHasPointCloud != hasPointCloudData();
        const bool rangeChannelAvailabilityChanged = hasValidRangeFrame(m_sceneData)
            && (previousHasIntensity != rangeFrameHasChannel(*m_sceneData.rangeFrame, RangeFrameChannel::Intensity)
                || previousHasConfidence != rangeFrameHasChannel(*m_sceneData.rangeFrame, RangeFrameChannel::Confidence));
        if (availabilityChanged || rangeChannelAvailabilityChanged || m_displayMode == GraphicsDisplayMode::Image2D)
        {
            updateModeActions();
        }

        if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
        {
            m_chrome->setSaveImageEnabled(m_imageBackend->hasDisplayableImage());
        }
        const bool pointCloudHotFrame = m_displayMode == GraphicsDisplayMode::PointCloud3D
            && livePointCloud.has_value()
            && !availabilityChanged
            && !rangeChannelAvailabilityChanged;
        if (!pointCloudHotFrame)
        {
            refreshStatusBar();
        }
        return;
    }

    refreshVisibleBackend();
    if (m_displayMode == GraphicsDisplayMode::PointCloud3D && livePointCloud.has_value())
    {
        m_vtkBackend->setPointCloud(std::move(*livePointCloud));
        refreshToolBarSummary();
        refreshStatusBar();
    }
}

void GraphicsEngine::setDisplayMode(const GraphicsDisplayMode mode)
{
    const GraphicsDisplayMode previousMode = m_displayMode;
    switch (mode)
    {
    case GraphicsDisplayMode::Image2D:
        if (!hasValidImage(m_sceneData))
        {
            return;
        }
        break;
    case GraphicsDisplayMode::Range2D:
        if (!hasValidRangeFrame(m_sceneData))
        {
            return;
        }
        break;
    case GraphicsDisplayMode::Surface3D:
        if (!hasValidRangeFrame(m_sceneData) && !m_hasStandaloneGeometryData)
        {
            return;
        }
        break;
    case GraphicsDisplayMode::PointCloud3D:
        if (!hasPointCloudData())
        {
            return;
        }
        break;
    }

    m_displayMode = mode;
    refreshVisibleBackend();
    if (previousMode != m_displayMode)
    {
        emit displayModeChanged(m_displayMode);
    }
}

void GraphicsEngine::setActiveChannel(const RangeFrameChannel channel)
{
    if (m_activeChannel == channel)
    {
        return;
    }
    if (hasValidRangeFrame(m_sceneData) && !rangeFrameHasChannel(*m_sceneData.rangeFrame, channel))
    {
        return;
    }

    m_activeChannel = channel;
    if (m_displayMode == GraphicsDisplayMode::Range2D)
    {
        if (hasValidRangeFrame(m_sceneData))
        {
            m_imageBackend->setRangeFrame(*m_sceneData.rangeFrame, m_activeChannel);
        }
        updateModeActions();
        refreshStatusBar();
    }
}

void GraphicsEngine::setColorView(const ImageColorView view)
{
    if (ColorLayerCatalog::sameView(m_colorView, view))
    {
        return;
    }

    m_colorView = view;
    if (m_displayMode == GraphicsDisplayMode::Image2D && hasValidImage(m_sceneData))
    {
        m_imageBackend->setColorView(m_colorView);
        m_colorView = m_imageBackend->colorView();
        m_chrome->updateColorViewState(m_imageBackend->colorLayerModel(),
                                       m_colorView,
                                       m_imageBackend->hasColorLayerView());
        refreshStatusBar();
    }
}

void GraphicsEngine::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    m_displayOptions = options;

    m_imageBackend->setDisplayOptions(options);
    refreshStatusBar();
}

void GraphicsEngine::clearData()
{
    m_sceneData = {};
    m_hasStandaloneGeometryData = false;
    m_hasLivePointCloudData = false;
    m_livePointCloudPointCount = 0;
    m_pointerStatusText.clear();
    m_imageSourcePixelText.clear();
    m_imageBackend->clearData();
    m_vtkBackend->clearData();
    m_framePresentationTimesMs.clear();
    m_cachedFpsText.clear();
    m_lastFpsRefreshMs = -1;
    updateModeActions();
    refreshStatusBar();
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

GraphicsDisplayMode GraphicsEngine::displayMode() const noexcept
{
    return m_displayMode;
}

GraphicsSceneContent GraphicsEngine::preferredSceneContent() const noexcept
{
    const GraphicsSceneContent pointCloudBootstrap = hasPointCloudData()
        ? GraphicsSceneContent::None
        : GraphicsSceneContent::PointCloud;

    switch (m_displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        return GraphicsSceneContent::Image | GraphicsSceneContent::RangeFrame | pointCloudBootstrap;
    case GraphicsDisplayMode::Range2D:
    case GraphicsDisplayMode::Surface3D:
        return GraphicsSceneContent::RangeFrame | pointCloudBootstrap;
    case GraphicsDisplayMode::PointCloud3D:
        return GraphicsSceneContent::PointCloud;
    }

    return GraphicsSceneContent::All;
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
    setPointerStatusText(QString());

    switch (m_displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (hasValidImage(m_sceneData))
        {
            m_imageBackend->setImage(*m_sceneData.image, m_imageSourcePixelText);
            m_imageBackend->setColorView(m_colorView);
            m_colorView = m_imageBackend->colorView();
        }
        else
        {
            m_imageBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::Range2D:
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (hasValidRangeFrame(m_sceneData))
        {
            m_imageBackend->setRangeFrame(*m_sceneData.rangeFrame, m_activeChannel);
        }
        else
        {
            m_imageBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::Surface3D:
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (hasValidRangeFrame(m_sceneData))
        {
            m_vtkBackend->setRangeFrame(*m_sceneData.rangeFrame);
        }
        else if (!m_hasStandaloneGeometryData)
        {
            m_vtkBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::PointCloud3D:
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (hasValidPointCloud(m_sceneData))
        {
            m_vtkBackend->setPointCloud(*m_sceneData.pointCloud);
        }
        else if (!m_hasLivePointCloudData)
        {
            m_vtkBackend->clearData();
        }
        break;
    }

    updateModeActions();
    rebuildToolBar();
    refreshStatusBar();

}

void GraphicsEngine::rebuildToolBar()
{
    QList<QAction*> activeViewActions;
    if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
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
        (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
            && m_imageBackend->hasDisplayableImage(),
        activeViewActions);
    refreshToolBarSummary();
}

void GraphicsEngine::updateModeActions()
{
    const bool hasImage = hasValidImage(m_sceneData);
    const bool hasRange = hasValidRangeFrame(m_sceneData);
    const bool hasSurface = hasRange || m_hasStandaloneGeometryData;
    const bool hasPointCloud = hasPointCloudData();

    m_chrome->updateModeAvailability(hasImage, hasRange, hasSurface, hasPointCloud);
    if (m_displayMode == GraphicsDisplayMode::Range2D && hasRange)
    {
        const RangeFrame& frame = *m_sceneData.rangeFrame;
        m_chrome->updateRangeChannelMenu(m_activeChannel,
                                         rangeFrameHasChannel(frame, RangeFrameChannel::Intensity),
                                         rangeFrameHasChannel(frame, RangeFrameChannel::Confidence),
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
}

void GraphicsEngine::refreshStatusBar()
{
    const bool hasPayload = currentDisplayHasPayload();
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
        return hasValidImage(m_sceneData) && m_imageBackend->hasDisplayableImage();
    case GraphicsDisplayMode::Range2D:
        return hasValidRangeFrame(m_sceneData);
    case GraphicsDisplayMode::Surface3D:
        return hasValidRangeFrame(m_sceneData) || m_hasStandaloneGeometryData;
    case GraphicsDisplayMode::PointCloud3D:
        return hasPointCloudData();
    }

    return false;
}

bool GraphicsEngine::hasPointCloudData() const noexcept
{
    return hasValidPointCloud(m_sceneData) || m_hasLivePointCloudData;
}

bool GraphicsEngine::sceneSupportsDisplayMode(const GraphicsDisplayMode mode) const noexcept
{
    switch (mode)
    {
    case GraphicsDisplayMode::Image2D:
        return hasValidImage(m_sceneData);
    case GraphicsDisplayMode::Range2D:
        return hasValidRangeFrame(m_sceneData);
    case GraphicsDisplayMode::Surface3D:
        return hasValidRangeFrame(m_sceneData) || m_hasStandaloneGeometryData;
    case GraphicsDisplayMode::PointCloud3D:
        return hasPointCloudData();
    }

    return false;
}

GraphicsDisplayMode GraphicsEngine::fallbackDisplayMode() const noexcept
{
    if (hasValidImage(m_sceneData))
    {
        return GraphicsDisplayMode::Image2D;
    }
    if (hasValidRangeFrame(m_sceneData))
    {
        return GraphicsDisplayMode::Range2D;
    }
    if (hasPointCloudData())
    {
        return GraphicsDisplayMode::PointCloud3D;
    }

    return GraphicsDisplayMode::Image2D;
}

void GraphicsEngine::noteFramePresented()
{
    if (!m_frameRateTimer.isValid())
    {
        m_frameRateTimer.start();
    }

    const qint64 nowMs = m_frameRateTimer.elapsed();
    m_framePresentationTimesMs.push_back(nowMs);

    // Keep only the recent cadence window so the statusbar reflects live input
    // rate instead of a long-running average that reacts too slowly.
    while (!m_framePresentationTimesMs.empty() && (nowMs - m_framePresentationTimesMs.front()) > 1000)
    {
        m_framePresentationTimesMs.pop_front();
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
    if (m_displayMode == GraphicsDisplayMode::PointCloud3D && m_hasLivePointCloudData)
    {
        return tr("Point cloud %1 pts").arg(m_livePointCloudPointCount);
    }

    return m_vtkBackend->statusSummary();
}

QString GraphicsEngine::colorViewText() const
{
    if (m_displayMode == GraphicsDisplayMode::Range2D && hasValidRangeFrame(m_sceneData))
    {
        switch (m_activeChannel)
        {
        case RangeFrameChannel::Range:
            return tr("Range");
        case RangeFrameChannel::Intensity:
            return tr("Intensity");
        case RangeFrameChannel::Confidence:
            return tr("Confidence");
        }
    }

    if (m_displayMode != GraphicsDisplayMode::Image2D || !hasValidImage(m_sceneData))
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
    while (!m_framePresentationTimesMs.empty() && (nowMs - m_framePresentationTimesMs.front()) > 1000)
    {
        m_framePresentationTimesMs.pop_front();
    }

    if (m_lastFpsRefreshMs >= 0 && (nowMs - m_lastFpsRefreshMs) < 500)
    {
        return m_cachedFpsText;
    }

    m_lastFpsRefreshMs = nowMs;
    if (m_framePresentationTimesMs.size() < 2)
    {
        m_cachedFpsText.clear();
        return {};
    }

    const qint64 durationMs = m_framePresentationTimesMs.back() - m_framePresentationTimesMs.front();
    if (durationMs <= 0)
    {
        m_cachedFpsText.clear();
        return {};
    }

    const double frames = static_cast<double>(m_framePresentationTimesMs.size() - 1);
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
    const QString imagePatterns = QStringLiteral(
#ifdef GRAPHICSENGINE_HAS_TIFF
        "*.png *.jpg *.jpeg *.bmp *.tiff *.tif *.webp"
#else
        "*.png *.jpg *.jpeg *.bmp *.webp"
#endif
    );
    const QString fileName = QFileDialog::getOpenFileName(
        this,
        tr("Load a file"),
        QDir::currentPath(),
        tr("Supported (%1 *.csv *.ply *.stl *.obj *.vtp);;"
           "Image (%1);;"
           "3D (*.csv *.ply *.stl *.obj *.vtp)").arg(imagePatterns));

    if (fileName.isEmpty())
    {
        return;
    }

    loadFile(fileName);
}

void GraphicsEngine::saveCurrent2DImage()
{
    m_imageBackend->saveCurrentImage(this);
    refreshStatusBar();
}

void GraphicsEngine::showAnalysisFromRequest(AnalysisRequest request)
{
    if (m_displayMode != GraphicsDisplayMode::Image2D && m_displayMode != GraphicsDisplayMode::Range2D)
    {
        return;
    }

    if (m_displayMode == GraphicsDisplayMode::Range2D
        && request.mode == AnalysisMode::LineProfile
        && hasValidRangeFrame(m_sceneData))
    {
        const RangeFrame& frame = *m_sceneData.rangeFrame;
        if (request.roi.isNull() || request.roi.isEmpty())
        {
            request.roi = QRect(0, 0, frame.width, frame.height);
        }

        m_analysisDialogManager->show(AnalysisDataBuilder::fromRangeFrame(frame, m_activeChannel, request));
        return;
    }

    const QImage image = m_imageBackend->analysisSourceImage();
    if (image.isNull())
    {
        return;
    }

    if (request.roi.isNull() || request.roi.isEmpty())
    {
        request.roi = QRect(QPoint(0, 0), image.size());
    }

    m_analysisDialogManager->show(AnalysisDataBuilder::fromImage(image, request));
}

void GraphicsEngine::updateLineProfileFromAnalysis(const QLine line)
{
    if (m_displayMode == GraphicsDisplayMode::Range2D && hasValidRangeFrame(m_sceneData))
    {
        const RangeFrame& frame = *m_sceneData.rangeFrame;
        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;
        request.roi = QRect(0, 0, frame.width, frame.height);
        request.line = line;
        const AnalysisData data = AnalysisDataBuilder::fromRangeFrame(frame, m_activeChannel, request);
        if (data.hasLine)
        {
            m_imageBackend->setLineProfileLine(data.line);
        }
        m_analysisDialogManager->show(data);
        return;
    }

    const QImage image = m_imageBackend->analysisSourceImage();
    if (image.isNull())
    {
        return;
    }

    AnalysisRequest request;
    request.mode = AnalysisMode::LineProfile;
    request.roi = QRect(QPoint(0, 0), image.size());
    request.line = line;
    const AnalysisData data = AnalysisDataBuilder::fromImage(image, request);
    if (data.hasLine)
    {
        m_imageBackend->setLineProfileLine(data.line);
    }
    m_analysisDialogManager->show(data);
}

void GraphicsEngine::closeActiveAnalysisViews()
{
    m_analysisDialogManager->closeAll();
}

bool GraphicsEngine::has2DData() const noexcept
{
    return hasValidImage(m_sceneData) || hasValidRangeFrame(m_sceneData);
}

bool GraphicsEngine::has3DData() const noexcept
{
    return hasValidRangeFrame(m_sceneData) || hasPointCloudData() || m_hasStandaloneGeometryData;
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
