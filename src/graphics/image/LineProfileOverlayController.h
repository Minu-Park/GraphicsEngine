#pragma once

/**
 * @file LineProfileOverlayController.h
 * @brief Owns 2D line-profile graphics items and analysis request creation.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QObject>
#include <QLine>
#include <QPoint>
#include <QSize>
#include <QVector>

#include <functional>
#include <cstdint>

class QGraphicsEllipseItem;
class QGraphicsLineItem;
class QGraphicsScene;
class QGraphicsView;
class QWidget;

class LineProfileOverlayController final : public QObject
{
public:
    explicit LineProfileOverlayController(QGraphicsScene* scene,
                                          QGraphicsView* view,
                                          QWidget* menuParent,
                                          QObject* parent = nullptr);

    void setImageSize(const QSize& size);
    void setPixelAspectRatio(qreal ratio);
    void setLineFromExternal(std::uint64_t lineProfileId, const QLine& line);
    void updatePreview(const QPointF& scenePosition);
    void handleSceneClick(const QPointF& scenePosition, Qt::MouseButton button);
    void handleSceneDoubleClick(const QPointF& scenePosition, Qt::MouseButton button);
    void handleSceneRelease(Qt::MouseButton button);
    void showContextMenu(const QPointF& scenePosition, const QPoint& globalPosition);

    void setAnalysisRequestCallback(std::function<void(AnalysisRequest)> callback);
    void setClearViewsCallback(std::function<void()> callback);
    void setLineProfileRemovedCallback(std::function<void(std::uint64_t)> callback);

private:
    void setDrawMode(bool enabled);
    struct LineProfileOverlay
    {
        std::uint64_t id = 0;
        QPoint start;
        QPoint end;
        QGraphicsLineItem* outline = nullptr;
        QGraphicsLineItem* inner = nullptr;
        QGraphicsEllipseItem* startHandle = nullptr;
        QGraphicsEllipseItem* endHandle = nullptr;
    };

    [[nodiscard]] int addLine(const QPoint& start, const QPoint& end);
    void updateHandleRects();
    void updateItems();
    void removeLine(int index);
    void clearLines();
    void emitLineProfileRequest(int index);
    [[nodiscard]] bool hasImage() const noexcept;
    [[nodiscard]] int lineNearEndpoint(const QPointF& scenePosition, int* endpointIndex = nullptr) const;
    [[nodiscard]] int lineNearLine(const QPointF& scenePosition) const;
    [[nodiscard]] QPoint clampImagePoint(const QPointF& scenePosition) const;

    QGraphicsScene* m_scene = nullptr;
    QGraphicsView* m_view = nullptr;
    QWidget* m_menuParent = nullptr;
    QGraphicsLineItem* m_previewOutlineItem = nullptr;
    QGraphicsLineItem* m_previewItem = nullptr;

    QSize m_imageSize;
    qreal m_pixelAspectRatio = 1.0;
    bool m_drawMode = false;
    bool m_hasStart = false;
    int m_dragLineIndex = -1;
    int m_dragEndpoint = -1;
    QPoint m_lineStart;
    std::uint64_t m_nextLineProfileId = 1;
    QVector<LineProfileOverlay> m_lines;
    std::function<void(AnalysisRequest)> m_analysisRequestCallback;
    std::function<void()> m_clearViewsCallback;
    std::function<void(std::uint64_t)> m_lineProfileRemovedCallback;
};
