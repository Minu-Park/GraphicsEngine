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
class QGraphicsRectItem;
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
    void syncViewportTransform();
    void clearHover();
    void setActiveRegion(std::uint64_t regionId);
    void setLineFromExternal(std::uint64_t lineProfileId, const QLine& line);
    void updatePreview(const QPointF& scenePosition);
    void handleSceneClick(const QPointF& scenePosition, Qt::MouseButton button);
    void handleSceneDoubleClick(const QPointF& scenePosition, Qt::MouseButton button);
    void handleSceneRelease(Qt::MouseButton button);
    void showContextMenu(const QPointF& scenePosition, const QPoint& globalPosition);

    void setAnalysisRequestCallback(std::function<void(AnalysisRequest)> callback);
    void setClearViewsCallback(std::function<void()> callback);
    void setRegionRemovedCallback(std::function<void(std::uint64_t)> callback);

private:
    enum class DrawShape { None, Line, Rectangle };
    void setDrawMode(DrawShape shape, AnalysisMode analysisMode = AnalysisMode::LineProfile);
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
    struct RectangleOverlay
    {
        AnalysisRegion region;
        bool hasHistogramResult = false;
        bool hasProjectionResult = false;
        QGraphicsRectItem* outline = nullptr;
        QGraphicsRectItem* inner = nullptr;
        QVector<QGraphicsEllipseItem*> handles;
    };

    [[nodiscard]] int addLine(const QPoint& start, const QPoint& end);
    [[nodiscard]] int addRectangle(const QPoint& start, const QPoint& end);
    void updateHandleRects();
    void updateHover(const QPointF& scenePosition);
    void updateOverlayAppearance();
    void updateItems();
    void removeLine(int index);
    void removeRectangle(int index);
    void clearLines();
    void clearRectangles();
    void emitLineProfileRequest(int index);
    void emitRectangleRequest(int index, AnalysisMode mode);
    [[nodiscard]] bool hasImage() const noexcept;
    [[nodiscard]] int lineNearEndpoint(const QPointF& scenePosition, int* endpointIndex = nullptr) const;
    [[nodiscard]] int lineNearLine(const QPointF& scenePosition) const;
    [[nodiscard]] int rectangleNearHandle(const QPointF& scenePosition, int* handleIndex = nullptr) const;
    [[nodiscard]] int rectangleContaining(const QPointF& scenePosition) const;
    [[nodiscard]] QPointF rectangleHandlePosition(const QRect& rectangle, int handleIndex) const;
    [[nodiscard]] QRect clampedRectangle(QRect rectangle) const;
    [[nodiscard]] QPoint clampImagePoint(const QPointF& scenePosition) const;

    QGraphicsScene* m_scene = nullptr;
    QGraphicsView* m_view = nullptr;
    QWidget* m_menuParent = nullptr;
    QGraphicsLineItem* m_previewOutlineItem = nullptr;
    QGraphicsLineItem* m_previewItem = nullptr;
    QGraphicsRectItem* m_previewRectangleOutline = nullptr;
    QGraphicsRectItem* m_previewRectangle = nullptr;

    QSize m_imageSize;
    qreal m_pixelAspectRatio = 1.0;
    DrawShape m_drawShape = DrawShape::None;
    AnalysisMode m_drawAnalysisMode = AnalysisMode::LineProfile;
    bool m_hasStart = false;
    int m_dragLineIndex = -1;
    int m_dragEndpoint = -1;
    QPoint m_lineDragStart;
    QLine m_lineDragOrigin;
    int m_dragRectangleIndex = -1;
    int m_dragRectangleHandle = -1;
    int m_hoverLineIndex = -1;
    int m_hoverLineEndpoint = -1;
    int m_hoverRectangleIndex = -1;
    int m_hoverRectangleHandle = -1;
    std::uint64_t m_activeRegionId = 0;
    QPoint m_rectangleDragStart;
    QRect m_rectangleDragOrigin;
    QPoint m_lineStart;
    std::uint64_t m_nextRegionId = 1;
    QVector<LineProfileOverlay> m_lines;
    QVector<RectangleOverlay> m_rectangles;
    std::function<void(AnalysisRequest)> m_analysisRequestCallback;
    std::function<void()> m_clearViewsCallback;
    std::function<void(std::uint64_t)> m_regionRemovedCallback;
};
