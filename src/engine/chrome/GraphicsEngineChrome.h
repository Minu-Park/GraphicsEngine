#pragma once

#include "engine/GraphicsEngineTypes.h"

#include <QObject>

class QAction;
class QLabel;
class QMenu;
class QPalette;
class QStatusBar;
class QToolButton;
class QToolBar;
class QWidget;

/**
 * @brief GraphicsEngine의 공용 chrome을 캡슐화하는 UI 모듈이다.
 *
 * @details
 * 상단 toolbar, 하단 statusbar, 공용 액션 생성과 mode popup 구성을 여기로
 * 모아 두고, 상위 engine은 scene state와 backend 전환만 담당하게 분리한다.
 */
class GraphicsEngineChrome final : public QObject
{
    Q_OBJECT

public:
    explicit GraphicsEngineChrome(QWidget* parent = nullptr);

    [[nodiscard]] QToolBar* toolBar() const noexcept;
    [[nodiscard]] QStatusBar* statusBar() const noexcept;

    void applyPalette(const QPalette& palette);
    void rebuildToolBar(GraphicsDisplayMode mode, bool canSaveImage, const QList<QAction*>& activeViewActions);
    void updateModeAvailability(bool hasImage, bool hasRange, bool hasSurface, bool hasPointCloud);
    void syncCheckedMode(GraphicsDisplayMode mode);
    void setStatusTexts(const QString& modeText,
                        const QString& summaryText,
                        const QString& pointerText,
                        const QString& zoomText,
                        const QString& fpsText);
    void setToolbarSummary(const QString& modeText, const QString& summaryText);

signals:
    void openFileRequested();
    void saveImageRequested();
    void resetViewRequested();
    void displayModeRequested(GraphicsDisplayMode mode);

private:
    // Mode selection is exposed as a statusbar popup, but the actions still
    // live here so toolbar/statusbar can share one enable/checked state.
    void buildActions();
    void buildWidgets();

private:
    QToolBar* m_toolBar = nullptr;
    QStatusBar* m_statusBar = nullptr;
    QLabel* m_toolbarTitleLabel = nullptr;
    QLabel* m_toolbarSummaryLabel = nullptr;
    QLabel* m_statusModeLabel = nullptr;
    QLabel* m_statusSummaryLabel = nullptr;
    QLabel* m_statusPointerLabel = nullptr;
    QLabel* m_statusZoomLabel = nullptr;
    QLabel* m_statusFpsLabel = nullptr;
    QToolButton* m_statusModeButton = nullptr;
    QMenu* m_modeMenu = nullptr;
    QAction* m_actionOpenFile = nullptr;
    QAction* m_actionSaveImage = nullptr;
    QAction* m_actionResetView = nullptr;
    QAction* m_actionModeImage2D = nullptr;
    QAction* m_actionModeRange2D = nullptr;
    QAction* m_actionModeSurface3D = nullptr;
    QAction* m_actionModePointCloud3D = nullptr;
};
