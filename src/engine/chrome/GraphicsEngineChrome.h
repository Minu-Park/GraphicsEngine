#pragma once

#include "GraphicsEnginePresentationExport.h"

/**
 * @file GraphicsEngineChrome.h
 * @brief Encapsulates the shared toolbar, statusbar, actions, and menus for GraphicsViewer.
 *
 * Keeps mode popup, color view popup, status text, and file action state out of
 * rendering backends.
 */

#include "engine/GraphicsSceneTypes.h"

#include <QList>
#include <QObject>
#include <QTimer>

class QAction;
class QLabel;
class QMenu;
class QPalette;
class QStatusBar;
class QToolButton;
class QToolBar;
class QWidget;
class QWidgetAction;
class GraphicsSaveWaitSpinner;
class GraphicsPointerStatusLabel;

/**
 * @brief Owns the GraphicsViewer chrome: toolbar, status bar, shared actions,
 *        and the display-mode popup.
 *
 * @details Keeping the chrome here leaves the engine responsible only for scene
 *          state and backend switching.
 */
class GRAPHICSENGINEPRESENTATION_EXPORT GraphicsEngineChrome final : public QObject
{
    Q_OBJECT

public:
    explicit GraphicsEngineChrome(QWidget* parent = nullptr);

    [[nodiscard]] QToolBar* toolBar() const noexcept;
    [[nodiscard]] QStatusBar* statusBar() const noexcept;

    void applyPalette(const QPalette& palette);
    void rebuildToolBar(GraphicsDisplayMode mode,
                        bool canSaveImage,
                        const QList<QAction*>& activeViewActions,
                        QAction* groupEndViewAction = nullptr);
    void setSaveImageEnabled(bool enabled);
    /** Shows the save-progress bubble for a nonempty path and suppresses a second Save. */
    void setSaveInProgress(const QString& filePath);
    /** Shows only supported modes and uses a non-interactive label when no choice exists. */
    void updateModeAvailability(bool hasImage, bool hasRange, bool hasSurface, bool hasPointCloud);
    void updateColorViewMenu(ColorLayerModel model, ImageColorView activeView, bool enabled);
    void updateColorViewState(ColorLayerModel model, ImageColorView activeView, bool enabled);
    void updateRangeChannelMenu(RangeFrameChannel activeChannel,
                                bool hasIntensity,
                                bool hasConfidence,
                                ImageColorView activeView,
                                bool enabled);
    void syncCheckedMode(GraphicsDisplayMode mode);
    /** Updates pointer telemetry independently of the other status fields. */
    void setPointerStatusText(const QString& text);
    /** Synchronizes status fields and the toolbar zoom readout with the current presentation state. */
    void setStatusTexts(const QString& modeText,
                        const QString& viewText,
                        const QString& summaryText,
                        const QString& pointerText,
                        const QString& zoomText,
                        const QString& fpsText);
    /**
     * @brief Marks the summary bubble when a completed native tile is displayed.
     * @param displayed True to expose the native-tile semantic style state.
     */
    void setNativeTileDisplayed(bool displayed);
    /** Marks the summary bubble while Fit displays a downsampled native source. */
    void setFitSamplingDisplayed(bool displayed);
    void setAnalysisPanelVisible(bool visible);
    void setAnalysisPanelAvailable(bool available);
    void setSettingsPanelVisible(bool visible);

signals:
    void openFileRequested();
    void saveImageRequested();
    void displayModeRequested(GraphicsDisplayMode mode);
    void colorViewRequested(ImageColorView view);
    void rangeChannelRequested(RangeFrameChannel channel);
    void settingsPanelVisibilityRequested(bool visible);
    void analysisPanelVisibilityRequested(bool visible);

private:
    bool eventFilter(QObject* watched, QEvent* event) override;

    // Mode selection is exposed as a statusbar popup, but the actions still
    // live here so toolbar/statusbar can share one enable/checked state.
    void buildActions();
    void buildWidgets();
    bool shiftMonoView(int delta);
    void updateStatusVisibility();
    void updateToolbarZoomWidth();
    void updateSummaryPresentationPath();
    [[nodiscard]] bool isSameViewMenuState(ColorLayerModel model,
                                           const ImageColorView& activeView,
                                           bool enabled) const noexcept;

private:
    QToolBar* m_toolBar = nullptr;
    QStatusBar* m_statusBar = nullptr;
    QLabel* m_statusModeLabel = nullptr;
    QLabel* m_statusSummaryLabel = nullptr;
    QWidget* m_statusSaveBubble = nullptr;
    GraphicsSaveWaitSpinner* m_statusSaveSpinner = nullptr;
    QLabel* m_statusSaveText = nullptr;
    GraphicsPointerStatusLabel* m_statusPointerLabel = nullptr;
    QLabel* m_toolbarZoomLabel = nullptr;
    QWidgetAction* m_actionToolbarZoom = nullptr;
    QWidgetAction* m_actionToolbarZoomSpacer = nullptr;
    QWidgetAction* m_actionToolbarZoomLeftSpacer = nullptr;
    QWidget* m_toolbarZoomCluster = nullptr;
    QToolButton* m_toolbarZoomOutButton = nullptr;
    QToolButton* m_toolbarZoomInButton = nullptr;
    QLabel* m_statusFpsLabel = nullptr;
    QToolButton* m_statusModeButton = nullptr;
    QToolButton* m_statusViewButton = nullptr;
    QMenu* m_modeMenu = nullptr;
    QMenu* m_viewMenu = nullptr;
    QAction* m_actionOpenFile = nullptr;
    QAction* m_actionSaveImage = nullptr;
    QAction* m_actionSettings = nullptr;
    QAction* m_actionAnalysisPanel = nullptr;
    QAction* m_actionModeImage2D = nullptr;
    QAction* m_actionModeRange2D = nullptr;
    QAction* m_actionModeSurface3D = nullptr;
    QAction* m_actionModePointCloud3D = nullptr;
    ColorLayerModel m_activeViewModel = ColorLayerModel::Source;
    ImageColorView m_activeView;
    RangeFrameChannel m_activeRangeChannel = RangeFrameChannel::Range;
    bool m_colorViewEnabled = false;
    bool m_rangeChannelViewEnabled = false;
    bool m_hasRangeIntensityChannel = false;
    bool m_hasRangeConfidenceChannel = false;
    bool m_hasImageMode = false;
    bool m_modeAvailabilityInitialized = false;
    bool m_hasRangeMode = false;
    bool m_hasSurfaceMode = false;
    bool m_hasPointCloudMode = false;
    bool m_saveImageEnabled = false;
    bool m_saveInProgress = false;
    QString m_statusSaveFileName;
    bool m_toolBarBuilt = false;
    GraphicsDisplayMode m_rebuiltToolBarMode = GraphicsDisplayMode::Image2D;
    bool m_rebuiltCanSave = false;
    QList<QAction*> m_rebuiltViewActions;
    QAction* m_rebuiltGroupEndAction = nullptr;
    bool m_rebuiltGroupEndVisible = false;
    QString m_statusModeText;
    QString m_statusViewText;
    QString m_statusSummaryText;
    QTimer m_statusMetricsRefresh;
    QString m_toolbarZoomText;
    QString m_statusFpsText;
    bool m_nativeTileDisplayed = false;
    bool m_fitSamplingDisplayed = false;
};
