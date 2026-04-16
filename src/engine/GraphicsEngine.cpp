#include "GraphicsEngine.h"

#include "engine/backends/ImageViewBackend.h"
#include "engine/backends/VtkViewBackend.h"
#include "engine/io/SceneFileLoader.h"

#include <QActionGroup>
#include <QDir>
#include <QFileDialog>
#include <QLabel>
#include <QPalette>
#include <QSizePolicy>
#include <QStackedLayout>
#include <QStatusBar>
#include <QToolBar>
#include <QVBoxLayout>

GraphicsEngine::GraphicsEngine(QWidget* parent)
    : QWidget(parent)
    , m_rootLayout(new QVBoxLayout(this))
    , m_toolBar(new QToolBar(this))
    , m_statusBar(new QStatusBar(this))
    , m_stackedLayout(new QStackedLayout())
    , m_imageBackend(new ImageViewBackend(this))
    , m_vtkBackend(new VtkViewBackend(this))
{
    m_rootLayout->setSpacing(0);
    m_rootLayout->setContentsMargins(0, 0, 0, 0);

    buildChrome();
    m_stackedLayout->setContentsMargins(0, 0, 0, 0);
    m_stackedLayout->addWidget(m_imageBackend);
    m_stackedLayout->addWidget(m_vtkBackend);

    auto* backendHost = new QWidget(this);
    backendHost->setLayout(m_stackedLayout);
    m_rootLayout->addWidget(m_toolBar);
    m_rootLayout->addWidget(backendHost, 1);
    m_rootLayout->addWidget(m_statusBar);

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
    m_displayMode = GraphicsDisplayMode::PointCloud3D;
    refreshVisibleBackend();
}

void GraphicsEngine::setSceneData(const GraphicsSceneData& sceneData)
{
    m_hasStandaloneGeometryData = false;
    m_sceneData = sceneData;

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

    m_toolBar->setPalette(windowPalette);
    m_statusBar->setPalette(windowPalette);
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

void GraphicsEngine::buildChrome()
{
    auto* modeActionGroup = new QActionGroup(this);
    modeActionGroup->setExclusive(true);

    m_toolBar->setIconSize(QSize(18, 18));
    m_toolBar->setMovable(false);
    m_toolBar->setFloatable(false);
    m_toolBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_toolBar->setContextMenuPolicy(Qt::PreventContextMenu);
    m_toolBar->setObjectName(QStringLiteral("EngineToolBar"));

    const QIcon openIcon(QStringLiteral(":/Resources/Icons/icons8-image-file-add-48.png"));
    const QIcon saveIcon(QStringLiteral(":/Resources/Icons/icons8-save-as-48.png"));
    const QIcon resetIcon(QStringLiteral(":/Resources/Icons/icons8-refresh-48.png"));
    const QIcon imageIcon(QStringLiteral(":/Resources/Icons/icons8-photo-editor-48.png"));
    const QIcon rangeIcon(QStringLiteral(":/Resources/Icons/icons8-view-48.png"));
    const QIcon surfaceIcon(QStringLiteral(":/Resources/Icons/icons8-surface-48.png"));
    const QIcon pointCloudIcon(QStringLiteral(":/Resources/Icons/icons8-network-card-48-3.png"));

    m_actionOpenFile = new QAction(openIcon, tr("Open"), this);
    connect(m_actionOpenFile, &QAction::triggered, this, &GraphicsEngine::openFileFromDialog);

    m_actionSaveImage = new QAction(saveIcon, tr("Save 2D"), this);
    connect(m_actionSaveImage, &QAction::triggered, this, &GraphicsEngine::saveCurrent2DImage);

    m_actionResetView = new QAction(resetIcon, tr("Reset View"), this);
    connect(m_actionResetView, &QAction::triggered, this, &GraphicsEngine::resetView);

    m_actionModeImage2D = new QAction(imageIcon, tr("Image 2D"), this);
    m_actionModeRange2D = new QAction(rangeIcon, tr("Range 2D"), this);
    m_actionModeSurface3D = new QAction(surfaceIcon, tr("Surface 3D"), this);
    m_actionModePointCloud3D = new QAction(pointCloudIcon, tr("PointCloud 3D"), this);
    m_actionModeImage2D->setCheckable(true);
    m_actionModeRange2D->setCheckable(true);
    m_actionModeSurface3D->setCheckable(true);
    m_actionModePointCloud3D->setCheckable(true);
    modeActionGroup->addAction(m_actionModeImage2D);
    modeActionGroup->addAction(m_actionModeRange2D);
    modeActionGroup->addAction(m_actionModeSurface3D);
    modeActionGroup->addAction(m_actionModePointCloud3D);

    connect(m_actionModeImage2D, &QAction::triggered, this, [this]() { setDisplayMode(GraphicsDisplayMode::Image2D); });
    connect(m_actionModeRange2D, &QAction::triggered, this, [this]() { setDisplayMode(GraphicsDisplayMode::Range2D); });
    connect(m_actionModeSurface3D, &QAction::triggered, this, [this]() { setDisplayMode(GraphicsDisplayMode::Surface3D); });
    connect(m_actionModePointCloud3D, &QAction::triggered, this, [this]() { setDisplayMode(GraphicsDisplayMode::PointCloud3D); });

    // Shared chrome belongs to the engine so backends stay focused on payload
    // conversion/rendering and expose state upward by signals only.
    m_statusBar->setSizeGripEnabled(false);
    m_statusBar->setContentsMargins(0, 0, 0, 0);
    m_statusBar->setObjectName(QStringLiteral("EngineStatusBar"));
    m_toolbarTitleLabel = new QLabel(tr("GRAPHICS ENGINE"), this);
    m_toolbarSummaryLabel = new QLabel(this);
    m_statusModeLabel = new QLabel(this);
    m_statusSummaryLabel = new QLabel(this);
    m_statusPointerLabel = new QLabel(this);
    m_statusZoomLabel = new QLabel(this);
    m_toolbarTitleLabel->setObjectName(QStringLiteral("EngineToolbarTitle"));
    m_toolbarSummaryLabel->setObjectName(QStringLiteral("EngineToolbarSummary"));
    m_statusModeLabel->setObjectName(QStringLiteral("EngineStatusMode"));
    m_statusSummaryLabel->setObjectName(QStringLiteral("EngineStatusSummary"));
    m_statusPointerLabel->setObjectName(QStringLiteral("EngineStatusPointer"));
    m_statusZoomLabel->setObjectName(QStringLiteral("EngineStatusZoom"));
    m_statusBar->addWidget(m_statusModeLabel);
    m_statusBar->addWidget(m_statusSummaryLabel, 1);
    m_statusBar->addPermanentWidget(m_statusPointerLabel, 1);
    m_statusBar->addPermanentWidget(m_statusZoomLabel);
}

void GraphicsEngine::rebuildToolBar()
{
    m_toolBar->clear();

    auto* headerSpacer = new QWidget(m_toolBar);
    headerSpacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    m_toolBar->addAction(m_actionOpenFile);
    m_toolBar->addSeparator();
    m_toolBar->addAction(m_actionModeImage2D);
    m_toolBar->addAction(m_actionModeRange2D);
    m_toolBar->addAction(m_actionModeSurface3D);
    m_toolBar->addAction(m_actionModePointCloud3D);
    m_toolBar->addSeparator();

    if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
    {
        m_toolBar->addAction(m_actionSaveImage);
        m_toolBar->addSeparator();
        m_toolBar->addAction(m_imageBackend->actionZoomIn());
        m_toolBar->addAction(m_imageBackend->actionZoomOut());
        m_toolBar->addAction(m_imageBackend->actionOriginal());
        m_toolBar->addAction(m_imageBackend->actionFit());
    }
    else
    {
        m_vtkBackend->setPointInspectionEnabled(true);
    }

    m_toolBar->addAction(m_actionResetView);
    m_toolBar->addSeparator();
    m_toolBar->addWidget(headerSpacer);
    m_toolBar->addWidget(m_toolbarTitleLabel);
    m_toolBar->addSeparator();
    m_toolBar->addWidget(m_toolbarSummaryLabel);

    m_actionSaveImage->setEnabled((m_displayMode == GraphicsDisplayMode::Image2D
                                   || m_displayMode == GraphicsDisplayMode::Range2D)
                                  && m_imageBackend->hasDisplayableImage());
    syncCheckedModeAction();
    refreshToolBarSummary();
}

void GraphicsEngine::updateModeActions()
{
    m_actionModeImage2D->setEnabled(m_sceneData.image.has_value());
    m_actionModeRange2D->setEnabled(m_sceneData.rangeFrame.has_value());
    m_actionModeSurface3D->setEnabled(m_sceneData.rangeFrame.has_value() || m_hasStandaloneGeometryData);
    m_actionModePointCloud3D->setEnabled(m_sceneData.pointCloud.has_value());

    if (!m_actionModeImage2D->isEnabled() && m_displayMode == GraphicsDisplayMode::Image2D && has2DData())
    {
        m_displayMode = m_sceneData.rangeFrame.has_value() ? GraphicsDisplayMode::Range2D : m_displayMode;
    }
    if (!m_actionModeRange2D->isEnabled() && m_displayMode == GraphicsDisplayMode::Range2D && m_sceneData.image.has_value())
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
    }
    if (!m_actionModeSurface3D->isEnabled() && m_displayMode == GraphicsDisplayMode::Surface3D && m_sceneData.pointCloud.has_value())
    {
        m_displayMode = GraphicsDisplayMode::PointCloud3D;
    }
    if (!m_actionModePointCloud3D->isEnabled() && m_displayMode == GraphicsDisplayMode::PointCloud3D
        && (m_sceneData.rangeFrame.has_value() || m_hasStandaloneGeometryData))
    {
        m_displayMode = GraphicsDisplayMode::Surface3D;
    }
}

void GraphicsEngine::refreshStatusBar()
{
    m_statusModeLabel->setText(tr("Mode %1").arg(displayModeText()));

    if (m_displayMode == GraphicsDisplayMode::Image2D || m_displayMode == GraphicsDisplayMode::Range2D)
    {
        m_statusSummaryLabel->setText(m_imageBackend->statusSummary());
        m_statusZoomLabel->setText(tr("Zoom %1%").arg(QString::number(m_imageBackend->zoomPercent(), 'f', 1)));
    }
    else
    {
        m_statusSummaryLabel->setText(m_vtkBackend->statusSummary());
        m_statusZoomLabel->setText(QString());
    }

    m_statusPointerLabel->setText(m_pointerStatusText);
    m_statusModeLabel->setVisible(!m_statusModeLabel->text().isEmpty());
    m_statusSummaryLabel->setVisible(!m_statusSummaryLabel->text().isEmpty());
    m_statusPointerLabel->setVisible(!m_statusPointerLabel->text().isEmpty());
    m_statusZoomLabel->setVisible(!m_statusZoomLabel->text().isEmpty());

    refreshToolBarSummary();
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

    m_toolbarSummaryLabel->setText(tr("%1  |  %2").arg(displayModeText(), summaryText));
}

void GraphicsEngine::setPointerStatusText(const QString& text)
{
    m_pointerStatusText = text;
    if (m_statusPointerLabel != nullptr)
    {
        m_statusPointerLabel->setText(m_pointerStatusText);
        m_statusPointerLabel->setVisible(!m_pointerStatusText.isEmpty());
    }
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

void GraphicsEngine::syncCheckedModeAction()
{
    m_actionModeImage2D->setChecked(m_displayMode == GraphicsDisplayMode::Image2D);
    m_actionModeRange2D->setChecked(m_displayMode == GraphicsDisplayMode::Range2D);
    m_actionModeSurface3D->setChecked(m_displayMode == GraphicsDisplayMode::Surface3D);
    m_actionModePointCloud3D->setChecked(m_displayMode == GraphicsDisplayMode::PointCloud3D);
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
