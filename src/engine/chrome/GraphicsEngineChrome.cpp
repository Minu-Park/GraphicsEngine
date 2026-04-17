#include "GraphicsEngineChrome.h"

#include <QAction>
#include <QActionGroup>
#include <QIcon>
#include <QLabel>
#include <QMenu>
#include <QPalette>
#include <QSize>
#include <QSizePolicy>
#include <QStatusBar>
#include <QToolButton>
#include <QToolBar>
#include <QWidget>

GraphicsEngineChrome::GraphicsEngineChrome(QWidget* parent)
    : QObject(parent)
    , m_toolBar(new QToolBar(parent))
    , m_statusBar(new QStatusBar(parent))
    , m_toolbarTitleLabel(new QLabel(tr("GRAPHICS ENGINE"), m_toolBar))
    , m_toolbarSummaryLabel(new QLabel(m_toolBar))
    , m_statusModeLabel(new QLabel(m_statusBar))
    , m_statusSummaryLabel(new QLabel(m_statusBar))
    , m_statusPointerLabel(new QLabel(m_statusBar))
    , m_statusZoomLabel(new QLabel(m_statusBar))
    , m_statusFpsLabel(new QLabel(m_statusBar))
    , m_statusModeButton(new QToolButton(m_statusBar))
    , m_modeMenu(new QMenu(m_statusModeButton))
{
    buildActions();
    buildWidgets();
}

QToolBar* GraphicsEngineChrome::toolBar() const noexcept
{
    return m_toolBar;
}

QStatusBar* GraphicsEngineChrome::statusBar() const noexcept
{
    return m_statusBar;
}

void GraphicsEngineChrome::applyPalette(const QPalette& palette)
{
    m_toolBar->setPalette(palette);
    m_statusBar->setPalette(palette);
}

void GraphicsEngineChrome::rebuildToolBar(const GraphicsDisplayMode mode,
                                          const bool canSaveImage,
                                          const QList<QAction*>& activeViewActions)
{
    m_toolBar->clear();

    auto* headerSpacer = new QWidget(m_toolBar);
    headerSpacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    m_toolBar->addAction(m_actionOpenFile);
    m_toolBar->addSeparator();

    // View mode switching moved to the statusbar popup. The toolbar keeps only
    // direct manipulation actions such as save/zoom/reset.
    if (mode == GraphicsDisplayMode::Image2D || mode == GraphicsDisplayMode::Range2D)
    {
        m_toolBar->addAction(m_actionSaveImage);
        m_toolBar->addSeparator();
        for (QAction* action : activeViewActions)
        {
            if (action != nullptr)
            {
                m_toolBar->addAction(action);
            }
        }
    }

    m_toolBar->addAction(m_actionResetView);
    m_toolBar->addSeparator();
    m_toolBar->addWidget(headerSpacer);
    m_toolBar->addWidget(m_toolbarTitleLabel);
    m_toolBar->addSeparator();
    m_toolBar->addWidget(m_toolbarSummaryLabel);

    m_actionSaveImage->setEnabled(canSaveImage);
    syncCheckedMode(mode);
}

void GraphicsEngineChrome::updateModeAvailability(const bool hasImage,
                                                  const bool hasRange,
                                                  const bool hasSurface,
                                                  const bool hasPointCloud)
{
    m_actionModeImage2D->setEnabled(hasImage);
    m_actionModeRange2D->setEnabled(hasRange);
    m_actionModeSurface3D->setEnabled(hasSurface);
    m_actionModePointCloud3D->setEnabled(hasPointCloud);
}

void GraphicsEngineChrome::syncCheckedMode(const GraphicsDisplayMode mode)
{
    m_actionModeImage2D->setChecked(mode == GraphicsDisplayMode::Image2D);
    m_actionModeRange2D->setChecked(mode == GraphicsDisplayMode::Range2D);
    m_actionModeSurface3D->setChecked(mode == GraphicsDisplayMode::Surface3D);
    m_actionModePointCloud3D->setChecked(mode == GraphicsDisplayMode::PointCloud3D);
}

void GraphicsEngineChrome::setStatusTexts(const QString& modeText,
                                          const QString& summaryText,
                                          const QString& pointerText,
                                          const QString& zoomText,
                                          const QString& fpsText)
{
    // The mode button itself shows the current state and opens the mode menu.
    // Keeping that text on the button makes the control self-describing.
    m_statusModeLabel->clear();
    m_statusModeButton->setText(modeText.isEmpty() ? QString() : tr("Mode: %1").arg(modeText));
    m_statusSummaryLabel->setText(summaryText);
    m_statusPointerLabel->setText(pointerText);
    m_statusZoomLabel->setText(zoomText);
    m_statusFpsLabel->setText(fpsText);

    m_statusModeLabel->setVisible(false);
    m_statusModeButton->setVisible(!modeText.isEmpty());
    m_statusSummaryLabel->setVisible(!summaryText.isEmpty());
    m_statusPointerLabel->setVisible(!pointerText.isEmpty());
    m_statusZoomLabel->setVisible(!zoomText.isEmpty());
    m_statusFpsLabel->setVisible(!fpsText.isEmpty());
}

void GraphicsEngineChrome::setToolbarSummary(const QString& modeText, const QString& summaryText)
{
    m_toolbarSummaryLabel->setText(tr("%1  |  %2").arg(modeText, summaryText));
}

void GraphicsEngineChrome::buildActions()
{
    auto* modeActionGroup = new QActionGroup(this);
    modeActionGroup->setExclusive(true);

    const QIcon openIcon(QStringLiteral(":/Resources/Icons/icons8-image-file-add-48.png"));
    const QIcon saveIcon(QStringLiteral(":/Resources/Icons/icons8-save-as-48.png"));
    const QIcon resetIcon(QStringLiteral(":/Resources/Icons/icons8-refresh-48.png"));
    const QIcon imageIcon(QStringLiteral(":/Resources/Icons/icons8-photo-editor-48.png"));
    const QIcon rangeIcon(QStringLiteral(":/Resources/Icons/icons8-view-48.png"));
    const QIcon surfaceIcon(QStringLiteral(":/Resources/Icons/icons8-surface-48.png"));
    const QIcon pointCloudIcon(QStringLiteral(":/Resources/Icons/icons8-network-card-48-3.png"));

    m_actionOpenFile = new QAction(openIcon, tr("Open"), this);
    m_actionSaveImage = new QAction(saveIcon, tr("Save 2D"), this);
    m_actionResetView = new QAction(resetIcon, tr("Reset View"), this);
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

    connect(m_actionOpenFile, &QAction::triggered, this, &GraphicsEngineChrome::openFileRequested);
    connect(m_actionSaveImage, &QAction::triggered, this, &GraphicsEngineChrome::saveImageRequested);
    connect(m_actionResetView, &QAction::triggered, this, &GraphicsEngineChrome::resetViewRequested);
    connect(m_actionModeImage2D, &QAction::triggered, this, [this]() { emit displayModeRequested(GraphicsDisplayMode::Image2D); });
    connect(m_actionModeRange2D, &QAction::triggered, this, [this]() { emit displayModeRequested(GraphicsDisplayMode::Range2D); });
    connect(m_actionModeSurface3D, &QAction::triggered, this, [this]() { emit displayModeRequested(GraphicsDisplayMode::Surface3D); });
    connect(m_actionModePointCloud3D, &QAction::triggered, this, [this]() { emit displayModeRequested(GraphicsDisplayMode::PointCloud3D); });

    m_modeMenu->addAction(m_actionModeImage2D);
    m_modeMenu->addAction(m_actionModeRange2D);
    m_modeMenu->addAction(m_actionModeSurface3D);
    m_modeMenu->addAction(m_actionModePointCloud3D);
}

void GraphicsEngineChrome::buildWidgets()
{
    m_toolBar->setIconSize(QSize(18, 18));
    m_toolBar->setMovable(false);
    m_toolBar->setFloatable(false);
    m_toolBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_toolBar->setContextMenuPolicy(Qt::PreventContextMenu);
    m_toolBar->setObjectName(QStringLiteral("EngineToolBar"));

    m_statusBar->setSizeGripEnabled(false);
    m_statusBar->setContentsMargins(0, 0, 0, 0);
    m_statusBar->setObjectName(QStringLiteral("EngineStatusBar"));

    m_toolbarTitleLabel->setObjectName(QStringLiteral("EngineToolbarTitle"));
    m_toolbarSummaryLabel->setObjectName(QStringLiteral("EngineToolbarSummary"));
    m_statusModeLabel->setObjectName(QStringLiteral("EngineStatusMode"));
    m_statusSummaryLabel->setObjectName(QStringLiteral("EngineStatusSummary"));
    m_statusPointerLabel->setObjectName(QStringLiteral("EngineStatusPointer"));
    m_statusZoomLabel->setObjectName(QStringLiteral("EngineStatusZoom"));
    m_statusFpsLabel->setObjectName(QStringLiteral("EngineStatusFps"));
    m_statusModeButton->setObjectName(QStringLiteral("EngineStatusModeButton"));
    m_statusSummaryLabel->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    m_statusModeButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_statusModeButton->setPopupMode(QToolButton::InstantPopup);
    m_statusModeButton->setMenu(m_modeMenu);
    m_statusModeButton->setAutoRaise(false);

    // Statusbar order is chosen so the mode popup stays at the far left and
    // hover/telemetry remain in the trailing permanent widgets.
    m_statusBar->addWidget(m_statusModeButton);
    m_statusBar->addWidget(m_statusSummaryLabel);
    m_statusBar->addPermanentWidget(m_statusPointerLabel, 1);
    m_statusBar->addPermanentWidget(m_statusFpsLabel);
    m_statusBar->addPermanentWidget(m_statusZoomLabel);
}
