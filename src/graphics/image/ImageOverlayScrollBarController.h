#pragma once

/**
 * @file ImageOverlayScrollBarController.h
 * @brief Owns non-layout overlay scrollbars for ImageViewWidget.
 */

#include <QObject>

#include <functional>

class QGraphicsView;
class QPropertyAnimation;
class QScrollBar;
class QTimer;

class ImageOverlayScrollBarController final : public QObject
{
public:
    explicit ImageOverlayScrollBarController(QGraphicsView* view, QObject* parent = nullptr);

    void sync();
    void reveal();
    void hide();
    void notifyViewportEntered();
    void notifyViewportLeft();
    void updateGeometry();
    void setScrollRequestHandler(std::function<bool(Qt::Orientation, int)> handler);

private:
    QGraphicsView* m_view = nullptr;
    QScrollBar* m_horizontalScrollBar = nullptr;
    QScrollBar* m_verticalScrollBar = nullptr;
    QPropertyAnimation* m_horizontalFadeAnimation = nullptr;
    QPropertyAnimation* m_verticalFadeAnimation = nullptr;
    QTimer* m_hideTimer = nullptr;
    bool m_active = false;
    std::function<bool(Qt::Orientation, int)> m_scrollRequestHandler;
};
