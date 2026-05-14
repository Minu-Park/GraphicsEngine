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

#include <functional>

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
    void setLineFromExternal(const QLine& line);
    void updatePreview(const QPointF& scenePosition);
    void handleSceneClick(const QPointF& scenePosition, Qt::MouseButton button);
    void handleSceneDoubleClick(const QPointF& scenePosition, Qt::MouseButton button);
    void handleSceneRelease(Qt::MouseButton button);
    void showContextMenu(const QPointF& scenePosition, const QPoint& globalPosition);

    void setAnalysisRequestCallback(std::function<void(AnalysisRequest)> callback);
    void setClearViewsCallback(std::function<void()> callback);

private:
    void setDrawMode(bool enabled);
    void setLine(const QPoint& start, const QPoint& end);
    void updateHandleRects();
    void updateItems();
    void clearLine();
    void emitLineProfileRequest();
    [[nodiscard]] bool hasImage() const noexcept;
    [[nodiscard]] bool isNearEndpoint(const QPointF& scenePosition, int* endpointIndex = nullptr) const;
    [[nodiscard]] bool isNearLine(const QPointF& scenePosition) const;
    [[nodiscard]] QPoint clampImagePoint(const QPointF& scenePosition) const;

    QGraphicsView* m_view = nullptr;
    QWidget* m_menuParent = nullptr;
    QGraphicsLineItem* m_lineOutlineItem = nullptr;
    QGraphicsLineItem* m_lineInnerItem = nullptr;
    QGraphicsLineItem* m_previewOutlineItem = nullptr;
    QGraphicsLineItem* m_previewItem = nullptr;
    QGraphicsEllipseItem* m_startHandle = nullptr;
    QGraphicsEllipseItem* m_endHandle = nullptr;

    QSize m_imageSize;
    qreal m_pixelAspectRatio = 1.0;
    bool m_drawMode = false;
    bool m_hasStart = false;
    bool m_hasLine = false;
    int m_dragEndpoint = -1;
    QPoint m_lineStart;
    QPoint m_lineEnd;
    std::function<void(AnalysisRequest)> m_analysisRequestCallback;
    std::function<void()> m_clearViewsCallback;
};
