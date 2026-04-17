#include "GraphicsEngine.h"

#include "engine/backends/ImageViewBackend.h"
#include "engine/backends/VtkViewBackend.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/io/SceneFileLoader.h"

#include <QDir>
#include <QFileDialog>
#include <QPalette>
#include <QStackedLayout>
#include <QStatusBar>
#include <QToolBar>
#include <QVBoxLayout>

GraphicsEngine::GraphicsEngine(QWidget* parent)
    : QWidget(parent)
    , m_rootLayout(new QVBoxLayout(this))
    , m_stackedLayout(new QStackedLayout())
    , m_chrome(new GraphicsEngineChrome(this))
    , m_imageBackend(new ImageViewBackend(this))
    , m_vtkBackend(new VtkViewBackend(this))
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
    connect(m_chrome, &GraphicsEngineChrome::resetViewRequested, this, &GraphicsEngine::resetView);
    connect(m_chrome, &GraphicsEngineChrome::displayModeRequested, this, &GraphicsEngine::setDisplayMode);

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
    connect(m_vtkBackend, &VtkViewBackend::hoverInfoChanged, this, [this](const QString& text)
    {
        if (m_displayMode == GraphicsDisplayMode::Surface3D || m_displayMode == GraphicsDisplayMode::PointCloud3D)
        {
            setPointerStatusText(text);
        }
    });

    applyLightSurfacePolicy();
    setDisplayOptions(m_displayOptions);
    refreshVisibleBackend();
}

void GraphicsEngine::loadFile(const QString& filePath)
{
    // Loading a new file replaces the current scene instead of merging payloads.
    clearData();

    if (SceneFileLoader::isImageFile(filePath))
    {
        setImage(QImage(filePath));
        return;
    }

    if (SceneFileLoader::isGocatorCsvFile(filePath))
    {
        const auto frame = SceneFileLoader::loadGocatorCsv(filePath);
        if (frame.has_value())
        {
            setRangeFrame(*frame);
            setDisplayMode(GraphicsDisplayMode::Surface3D);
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
        }
    }
}

void GraphicsEngine::setImage(const QImage& image)
{
    const bool modeChanged = (m_displayMode != GraphicsDisplayMode::Image2D);
    m_hasStandaloneGeometryData = false;

    m_sceneData.image = image;
    if (image.isNull())
    {
        m_sceneData.image.reset();
    }
    else
    {
        noteFramePresented();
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
        if (m_sceneData.image.has_value())
        {
            m_imageBackend->setImage(*m_sceneData.image);
        }
        else
        {
            m_imageBackend->clearData();
        }

        updateModeActions();
        refreshStatusBar();

        if (m_displayOptions.fitOnUpdate)
        {
            // ImageViewWidget::setImage already calls applyViewTransform,
            // which handles fit mode if enabled.
            // We only need to ensure the backend is aware of the fit request.
            m_imageBackend->resetView(m_displayOptions);
        }
    }
}

void GraphicsEngine::setRangeFrame(const RangeFrame& frame)
{
    const bool modeChanged = (m_displayMode != GraphicsDisplayMode::Range2D);
    m_hasStandaloneGeometryData = false;
    m_sceneData.rangeFrame = frame;
    if (frame.isValid())
    {
        noteFramePresented();
    }

    if (modeChanged)
    {
        m_displayMode = GraphicsDisplayMode::Range2D;
        refreshVisibleBackend();
    }
    else
    {
        if (m_sceneData.rangeFrame.has_value() && m_sceneData.rangeFrame->isValid())
        {
            m_imageBackend->setRangeFrame(*m_sceneData.rangeFrame, m_activeChannel);
        }
        else
        {
            m_imageBackend->clearData();
        }

        updateModeActions();
        refreshStatusBar();

        if (m_displayOptions.fitOnUpdate)
        {
            m_imageBackend->resetView(m_displayOptions);
        }
    }
}

void GraphicsEngine::setPointCloud(const PointCloudData& cloud)
{
    m_hasStandaloneGeometryData = false;
    m_sceneData.pointCloud = cloud;
    noteFramePresented();
    m_displayMode = GraphicsDisplayMode::PointCloud3D;
    refreshVisibleBackend();
}

void GraphicsEngine::setSceneData(const GraphicsSceneData& sceneData)
{
    m_hasStandaloneGeometryData = false;
    m_sceneData = sceneData;
    if (m_sceneData.image.has_value()
        || (m_sceneData.rangeFrame.has_value() && m_sceneData.rangeFrame->isValid())
        || m_sceneData.pointCloud.has_value())
    {
        noteFramePresented();
    }

    if (m_sceneData.image.has_value())
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
    }
    else if (m_sceneData.rangeFrame.has_value())
    {
        m_displayMode = GraphicsDisplayMode::Range2D;
    }
    else if (m_sceneData.pointCloud.has_value())
    {
        m_displayMode = GraphicsDisplayMode::PointCloud3D;
    }

    refreshVisibleBackend();
}

void GraphicsEngine::setDisplayMode(const GraphicsDisplayMode mode)
{
    switch (mode)
    {
    case GraphicsDisplayMode::Image2D:
        if (!m_sceneData.image.has_value())
        {
            return;
        }
        break;
    case GraphicsDisplayMode::Range2D:
        if (!m_sceneData.rangeFrame.has_value())
        {
            return;
        }
        break;
    case GraphicsDisplayMode::Surface3D:
        if (!m_sceneData.rangeFrame.has_value() && !m_hasStandaloneGeometryData)
        {
            return;
        }
        break;
    case GraphicsDisplayMode::PointCloud3D:
        if (!m_sceneData.pointCloud.has_value())
        {
            return;
        }
        break;
    }

    m_displayMode = mode;
    refreshVisibleBackend();
}

void GraphicsEngine::setActiveChannel(const GraphicsChannel channel)
{
    if (m_activeChannel == channel)
    {
        return;
    }

    m_activeChannel = channel;
    if (m_displayMode == GraphicsDisplayMode::Range2D)
    {
        if (m_sceneData.rangeFrame.has_value() && m_sceneData.rangeFrame->isValid())
        {
            m_imageBackend->setRangeFrame(*m_sceneData.rangeFrame, m_activeChannel);
        }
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
    m_imageBackend->clearData();
    m_vtkBackend->clearData();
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

GraphicsChannel GraphicsEngine::activeChannel() const noexcept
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
        if (m_sceneData.image.has_value())
        {
            m_imageBackend->setImage(*m_sceneData.image);
        }
        else
        {
            m_imageBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::Range2D:
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (m_sceneData.rangeFrame.has_value() && m_sceneData.rangeFrame->isValid())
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
        if (m_sceneData.rangeFrame.has_value() && m_sceneData.rangeFrame->isValid())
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
        if (m_sceneData.pointCloud.has_value())
        {
            m_vtkBackend->setPointCloud(*m_sceneData.pointCloud);
        }
        else if (m_sceneData.rangeFrame.has_value() && m_sceneData.rangeFrame->isValid())
        {
            m_vtkBackend->setRangeFrame(*m_sceneData.rangeFrame);
        }
        else
        {
            m_vtkBackend->clearData();
        }
        break;
    }

    updateModeActions();
    rebuildToolBar();
    refreshStatusBar();

    if (m_displayMode == GraphicsDisplayMode::Image2D
        || m_displayMode == GraphicsDisplayMode::Range2D)
    {
        if (m_displayOptions.fitOnUpdate)
        {
            m_imageBackend->resetView(m_displayOptions);
        }
    }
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

    m_chrome->rebuildToolBar(
        m_displayMode,
        (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
            && m_imageBackend->hasDisplayableImage(),
        activeViewActions);
    refreshToolBarSummary();
}

void GraphicsEngine::updateModeActions()
{
    const bool hasImage = m_sceneData.image.has_value();
    const bool hasRange = m_sceneData.rangeFrame.has_value();
    const bool hasSurface = hasRange || m_hasStandaloneGeometryData;
    const bool hasPointCloud = m_sceneData.pointCloud.has_value();

    m_chrome->updateModeAvailability(hasImage, hasRange, hasSurface, hasPointCloud);

    if (!hasImage && m_displayMode == GraphicsDisplayMode::Image2D && has2DData())
    {
        m_displayMode = hasRange ? GraphicsDisplayMode::Range2D : m_displayMode;
    }
    if (!hasRange && m_displayMode == GraphicsDisplayMode::Range2D && hasImage)
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
    }
    if (!hasSurface && m_displayMode == GraphicsDisplayMode::Surface3D && hasPointCloud)
    {
        m_displayMode = GraphicsDisplayMode::PointCloud3D;
    }
    if (!hasPointCloud && m_displayMode == GraphicsDisplayMode::PointCloud3D && hasSurface)
    {
        m_displayMode = GraphicsDisplayMode::Surface3D;
    }
}

void GraphicsEngine::refreshStatusBar()
{
    QString summaryText;
    QString zoomText;

    if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
    {
        summaryText = m_imageBackend->statusSummary();
        zoomText = tr("%1%").arg(QString::number(m_imageBackend->zoomPercent(), 'f', 0));
    }
    else
    {
        summaryText = m_vtkBackend->statusSummary();
    }

    m_chrome->setStatusTexts(displayModeText(), summaryText, m_pointerStatusText, zoomText, fpsText());
    refreshToolBarSummary();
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

QString GraphicsEngine::fpsText() const
{
    if (m_framePresentationTimesMs.size() < 2)
    {
        return tr("FPS 0.0");
    }

    const qint64 durationMs = m_framePresentationTimesMs.back() - m_framePresentationTimesMs.front();
    if (durationMs <= 0)
    {
        return tr("FPS 0.0");
    }

    const double frames = static_cast<double>(m_framePresentationTimesMs.size() - 1);
    const double fps = frames * 1000.0 / static_cast<double>(durationMs);
    return tr("FPS %1").arg(QString::number(fps, 'f', 1));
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
        summaryText = m_vtkBackend->statusSummary();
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
    const QString fileName = QFileDialog::getOpenFileName(
        this,
        tr("Load a file"),
        QDir::currentPath(),
        tr("Supported (*.png *.jpg *.jpeg *.bmp *.tiff *.tif *.csv *.ply *.stl *.obj *.vtp);;"
           "Image (*.png *.jpg *.jpeg *.bmp *.tiff *.tif);;"
           "3D (*.csv *.ply *.stl *.obj *.vtp)"));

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

bool GraphicsEngine::has2DData() const noexcept
{
    return m_sceneData.image.has_value() || m_sceneData.rangeFrame.has_value();
}

bool GraphicsEngine::has3DData() const noexcept
{
    return m_sceneData.rangeFrame.has_value() || m_sceneData.pointCloud.has_value() || m_hasStandaloneGeometryData;
}

QString GraphicsEngine::displayModeText() const
{
    switch (m_displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        return tr("Image 2D");
    case GraphicsDisplayMode::Range2D:
        return tr("Range 2D");
    case GraphicsDisplayMode::Surface3D:
        return tr("Surface 3D");
    case GraphicsDisplayMode::PointCloud3D:
        return tr("PointCloud 3D");
    }

    return tr("Unknown");
}
