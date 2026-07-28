#include "LineProfileOverlayController.h"

#include <QBrush>
#include <QGraphicsEllipseItem>
#include <QGraphicsLineItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QMenu>
#include <QPen>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <utility>

namespace
{
constexpr qreal kLineProfileHitRadius = 6.0;
const QColor kBaslerBlue(0, 111, 191);
const QColor kAnalysisHoverOrange(255, 140, 0);

[[nodiscard]] QPen cosmeticPen(const QColor& color,
                               const qreal width,
                               const Qt::PenCapStyle cap = Qt::SquareCap,
                               const Qt::PenJoinStyle join = Qt::BevelJoin)
{
    QPen pen(color, width, Qt::SolidLine, cap, join);
    pen.setCosmetic(true);
    return pen;
}
}

LineProfileOverlayController::LineProfileOverlayController(QGraphicsScene* scene,
                                                           QGraphicsView* view,
                                                           QWidget* menuParent,
                                                           QObject* parent)
    : QObject(parent)
    , m_scene(scene)
    , m_view(view)
    , m_menuParent(menuParent)
    , m_previewOutlineItem(new QGraphicsLineItem())
    , m_previewItem(new QGraphicsLineItem())
    , m_previewRectangleOutline(new QGraphicsRectItem())
    , m_previewRectangle(new QGraphicsRectItem())
{
    scene->addItem(m_previewOutlineItem);
    scene->addItem(m_previewItem);
    scene->addItem(m_previewRectangleOutline);
    scene->addItem(m_previewRectangle);

    m_previewOutlineItem->setPen(cosmeticPen(Qt::white, 5.0, Qt::RoundCap, Qt::RoundJoin));
    m_previewItem->setPen(cosmeticPen(kBaslerBlue, 2.0, Qt::RoundCap, Qt::RoundJoin));
    m_previewOutlineItem->setZValue(10.0);
    m_previewItem->setZValue(11.0);
    m_previewRectangleOutline->setPen(cosmeticPen(Qt::white, 5.0, Qt::SquareCap, Qt::RoundJoin));
    m_previewRectangle->setPen(cosmeticPen(kBaslerBlue, 2.0, Qt::SquareCap, Qt::RoundJoin));
    m_previewRectangleOutline->setZValue(10.0);
    m_previewRectangle->setZValue(11.0);
    m_previewOutlineItem->setVisible(false);
    m_previewItem->setVisible(false);
    m_previewRectangleOutline->setVisible(false);
    m_previewRectangle->setVisible(false);
}

void LineProfileOverlayController::setImageSize(const QSize& size)
{
    m_imageSize = size;
    if (!hasImage())
    {
        clearLines();
        clearRectangles();
        return;
    }

    updateItems();
}

void LineProfileOverlayController::setPixelAspectRatio(const qreal ratio)
{
    if (qFuzzyCompare(m_pixelAspectRatio, ratio) || ratio <= 0.0)
    {
        return;
    }

    m_pixelAspectRatio = ratio;
    updateHandleRects();
}

void LineProfileOverlayController::syncViewportTransform()
{
    updateHandleRects();
}

void LineProfileOverlayController::clearHover()
{
    if (m_hoverLineIndex < 0 && m_hoverRectangleIndex < 0)
    {
        return;
    }

    m_hoverLineIndex = -1;
    m_hoverLineEndpoint = -1;
    m_hoverRectangleIndex = -1;
    m_hoverRectangleHandle = -1;
    updateOverlayAppearance();
}

void LineProfileOverlayController::setActiveRegion(const std::uint64_t regionId)
{
    if (m_activeRegionId == regionId)
    {
        return;
    }

    m_activeRegionId = regionId;
    updateOverlayAppearance();
}

void LineProfileOverlayController::setLineFromExternal(const std::uint64_t lineProfileId, const QLine& line)
{
    if (!hasImage())
    {
        return;
    }

    for (LineProfileOverlay& overlay : m_lines)
    {
        if (overlay.id == lineProfileId)
        {
            overlay.start = clampImagePoint(line.p1());
            overlay.end = clampImagePoint(line.p2());
            updateItems();
            return;
        }
    }
}

void LineProfileOverlayController::updatePreview(const QPointF& scenePosition)
{
    updateHover(scenePosition);

    if (m_dragEndpoint >= 0 && m_dragLineIndex >= 0 && m_dragLineIndex < m_lines.size())
    {
        const QPoint point = clampImagePoint(scenePosition);
        if (m_dragEndpoint == 0)
        {
            m_lines[m_dragLineIndex].start = point;
        }
        else
        {
            m_lines[m_dragLineIndex].end = point;
        }
        updateItems();
        return;
    }

    if (m_dragLineIndex >= 0 && m_dragLineIndex < m_lines.size())
    {
        const QPoint point = clampImagePoint(scenePosition);
        const QPoint delta = point - m_lineDragStart;
        QLine moved = m_lineDragOrigin.translated(delta);
        const QRect bounds(QPoint(0, 0), m_imageSize);
        if (moved.x1() < bounds.left() || moved.x2() < bounds.left()) moved.translate(bounds.left() - std::min(moved.x1(), moved.x2()), 0);
        if (moved.y1() < bounds.top() || moved.y2() < bounds.top()) moved.translate(0, bounds.top() - std::min(moved.y1(), moved.y2()));
        if (moved.x1() > bounds.right() || moved.x2() > bounds.right()) moved.translate(bounds.right() - std::max(moved.x1(), moved.x2()), 0);
        if (moved.y1() > bounds.bottom() || moved.y2() > bounds.bottom()) moved.translate(0, bounds.bottom() - std::max(moved.y1(), moved.y2()));
        m_lines[m_dragLineIndex].start = moved.p1();
        m_lines[m_dragLineIndex].end = moved.p2();
        updateItems();
        return;
    }

    if (m_dragRectangleIndex >= 0 && m_dragRectangleIndex < m_rectangles.size())
    {
        RectangleOverlay& overlay = m_rectangles[m_dragRectangleIndex];
        const QPoint point = clampImagePoint(scenePosition);
        if (m_dragRectangleHandle >= 0)
        {
            const QRect& origin = m_rectangleDragOrigin;
            const QPoint anchor = m_dragRectangleHandle == 0 ? origin.bottomRight()
                : m_dragRectangleHandle == 1 ? origin.bottomLeft()
                : m_dragRectangleHandle == 2 ? origin.topLeft()
                                                : origin.topRight();
            const QPoint movingCorner = m_dragRectangleHandle == 0 ? origin.topLeft()
                : m_dragRectangleHandle == 1 ? origin.topRight()
                : m_dragRectangleHandle == 2 ? origin.bottomRight()
                                                : origin.bottomLeft();
            overlay.region.rectangle = clampedRectangle(QRect(anchor,
                                                               movingCorner + (point - m_rectangleDragStart)).normalized());
        }
        else
        {
            QRect moved = m_rectangleDragOrigin;
            moved.translate(point - m_rectangleDragStart);
            overlay.region.rectangle = clampedRectangle(moved);
        }
        updateItems();
        return;
    }

    if (m_drawShape == DrawShape::None || !m_hasStart || !hasImage())
    {
        return;
    }

    const int x = std::clamp(static_cast<int>(std::floor(scenePosition.x())), 0, m_imageSize.width() - 1);
    const int y = std::clamp(static_cast<int>(std::floor(scenePosition.y())), 0, m_imageSize.height() - 1);
    if (m_drawShape == DrawShape::Line)
    {
        const QLineF line(m_lineStart, QPoint(x, y));
        m_previewOutlineItem->setLine(line);
        m_previewItem->setLine(line);
        m_previewOutlineItem->setVisible(true);
        m_previewItem->setVisible(true);
    }
    else
    {
        const QRectF rect(QRect(m_lineStart, QPoint(x, y)).normalized());
        m_previewRectangleOutline->setRect(rect.adjusted(0.0, 0.0, 1.0, 1.0));
        m_previewRectangle->setRect(rect.adjusted(0.0, 0.0, 1.0, 1.0));
        m_previewRectangleOutline->setVisible(true);
        m_previewRectangle->setVisible(true);
    }
}

void LineProfileOverlayController::handleSceneClick(const QPointF& scenePosition, const Qt::MouseButton button)
{
    updateHover(scenePosition);

    if (button == Qt::LeftButton && m_drawShape == DrawShape::None)
    {
        int handleIndex = -1;
        const int rectangleIndex = rectangleNearHandle(scenePosition, &handleIndex);
        if (rectangleIndex >= 0)
        {
            m_dragRectangleIndex = rectangleIndex;
            m_dragRectangleHandle = handleIndex;
            m_rectangleDragStart = clampImagePoint(scenePosition);
            m_rectangleDragOrigin = m_rectangles[rectangleIndex].region.rectangle;
            m_view->setDragMode(QGraphicsView::NoDrag);
            m_view->viewport()->setCursor(Qt::SizeAllCursor);
            return;
        }
        const int containingRectangle = rectangleContaining(scenePosition);
        if (containingRectangle >= 0)
        {
            m_dragRectangleIndex = containingRectangle;
            m_dragRectangleHandle = -1;
            m_rectangleDragStart = clampImagePoint(scenePosition);
            m_rectangleDragOrigin = m_rectangles[containingRectangle].region.rectangle;
            m_view->setDragMode(QGraphicsView::NoDrag);
            m_view->viewport()->setCursor(Qt::SizeAllCursor);
            return;
        }
        int endpointIndex = -1;
        const int lineIndex = lineNearEndpoint(scenePosition, &endpointIndex);
        if (lineIndex >= 0)
        {
            m_dragLineIndex = lineIndex;
            m_dragEndpoint = endpointIndex;
            m_view->setDragMode(QGraphicsView::NoDrag);
            m_view->viewport()->setCursor(Qt::SizeAllCursor);
            return;
        }
        const int lineBodyIndex = lineNearLine(scenePosition);
        if (lineBodyIndex >= 0)
        {
            m_dragLineIndex = lineBodyIndex;
            m_dragEndpoint = -1;
            m_lineDragStart = clampImagePoint(scenePosition);
            m_lineDragOrigin = QLine(m_lines[lineBodyIndex].start, m_lines[lineBodyIndex].end);
            m_view->setDragMode(QGraphicsView::NoDrag);
            m_view->viewport()->setCursor(Qt::SizeAllCursor);
            return;
        }
    }

    if (m_drawShape == DrawShape::None || button != Qt::LeftButton || !hasImage())
    {
        return;
    }

    const int x = static_cast<int>(std::floor(scenePosition.x()));
    const int y = static_cast<int>(std::floor(scenePosition.y()));
    if (x < 0 || y < 0 || x >= m_imageSize.width() || y >= m_imageSize.height())
    {
        return;
    }

    if (!m_hasStart)
    {
        m_lineStart = QPoint(x, y);
        m_hasStart = true;
        if (m_drawShape == DrawShape::Line)
        {
            const QLineF line(m_lineStart, m_lineStart);
            m_previewOutlineItem->setLine(line);
            m_previewItem->setLine(line);
            m_previewOutlineItem->setVisible(true);
            m_previewItem->setVisible(true);
        }
        else
        {
            const QRectF rect(QRect(m_lineStart, m_lineStart));
            m_previewRectangleOutline->setRect(rect.adjusted(0.0, 0.0, 1.0, 1.0));
            m_previewRectangle->setRect(rect.adjusted(0.0, 0.0, 1.0, 1.0));
            m_previewRectangleOutline->setVisible(true);
            m_previewRectangle->setVisible(true);
        }
        return;
    }

    if (m_drawShape == DrawShape::Line)
    {
        const int lineIndex = addLine(m_lineStart, QPoint(x, y));
        emitLineProfileRequest(lineIndex);
    }
    else
    {
        const int rectangleIndex = addRectangle(m_lineStart, QPoint(x, y));
        emitRectangleRequest(rectangleIndex, m_drawAnalysisMode);
    }
    setDrawMode(DrawShape::None);
}

void LineProfileOverlayController::handleSceneDoubleClick(const QPointF& scenePosition, const Qt::MouseButton button)
{
    const int rectangleIndex = rectangleContaining(scenePosition);
    if (button == Qt::LeftButton && rectangleIndex >= 0)
    {
        emitRectangleRequest(rectangleIndex, AnalysisMode::RoiHistogram);
        return;
    }
    if (button == Qt::LeftButton
        && (lineNearEndpoint(scenePosition) >= 0 || lineNearLine(scenePosition) >= 0))
    {
        const int lineIndex = std::max(lineNearEndpoint(scenePosition), lineNearLine(scenePosition));
        emitLineProfileRequest(lineIndex);
    }
}

void LineProfileOverlayController::handleSceneRelease(const Qt::MouseButton button)
{
    if (button != Qt::LeftButton)
    {
        return;
    }

    if (m_dragRectangleIndex >= 0)
    {
        const int rectangleIndex = std::exchange(m_dragRectangleIndex, -1);
        m_dragRectangleHandle = -1;
        m_view->setDragMode(QGraphicsView::ScrollHandDrag);
        m_view->viewport()->setCursor(Qt::CrossCursor);
        if (m_rectangles[rectangleIndex].hasHistogramResult)
        {
            emitRectangleRequest(rectangleIndex, AnalysisMode::RoiHistogram);
        }
        if (m_rectangles[rectangleIndex].hasProjectionResult)
        {
            emitRectangleRequest(rectangleIndex, AnalysisMode::RoiProjection);
        }
        return;
    }

    if (m_dragLineIndex < 0)
    {
        return;
    }

    m_dragEndpoint = -1;
    const int lineIndex = std::exchange(m_dragLineIndex, -1);
    m_view->setDragMode(QGraphicsView::ScrollHandDrag);
    m_view->viewport()->setCursor(Qt::CrossCursor);
    emitLineProfileRequest(lineIndex);
}

void LineProfileOverlayController::showContextMenu(const QPointF& scenePosition, const QPoint& globalPosition)
{
    if (!hasImage())
    {
        return;
    }

    QMenu menu(m_menuParent);
    QAction* openLineProfileAction = nullptr;
    QAction* deleteLineProfileAction = nullptr;
    QAction* clearLineProfileAction = nullptr;
    const int selectedRectangleIndex = rectangleContaining(scenePosition);
    const int selectedLineIndex = std::max(lineNearEndpoint(scenePosition), lineNearLine(scenePosition));
    QAction* openRoiHistogramAction = nullptr;
    QAction* openRoiProjectionAction = nullptr;
    QAction* deleteRegionAction = nullptr;
    if (selectedRectangleIndex >= 0)
    {
        openRoiHistogramAction = menu.addAction(tr("Open ROI Histogram"));
        openRoiProjectionAction = menu.addAction(tr("Open ROI Projection"));
        deleteRegionAction = menu.addAction(tr("Delete ROI"));
        menu.addSeparator();
    }
    else if (selectedLineIndex >= 0)
    {
        openLineProfileAction = menu.addAction(tr("Open Line Profile"));
        deleteLineProfileAction = menu.addAction(tr("Delete Line Profile"));
        menu.addSeparator();
    }
    if (!m_lines.isEmpty() || !m_rectangles.isEmpty())
    {
        clearLineProfileAction = menu.addAction(tr("Clear"));
        menu.addSeparator();
    }

    QAction* lineProfileAction = menu.addAction(tr("Line Profile"));
    QAction* histogramAction = menu.addAction(tr("Histogram"));
    QAction* projectionAction = menu.addAction(tr("Projection Profile"));
    menu.addSeparator();
    QAction* roiHistogramAction = menu.addAction(tr("ROI Histogram"));
    QAction* roiProjectionAction = menu.addAction(tr("ROI Projection"));
    menu.addSeparator();
    QAction* statisticsAction = menu.addAction(tr("Statistics"));

    QAction* selected = menu.exec(globalPosition);
    if (selected == nullptr)
    {
        return;
    }
    if (selected == openLineProfileAction)
    {
        emitLineProfileRequest(selectedLineIndex);
        return;
    }
    if (selected == openRoiHistogramAction)
    {
        emitRectangleRequest(selectedRectangleIndex, AnalysisMode::RoiHistogram);
        return;
    }
    if (selected == openRoiProjectionAction)
    {
        emitRectangleRequest(selectedRectangleIndex, AnalysisMode::RoiProjection);
        return;
    }
    if (selected == deleteRegionAction)
    {
        const std::uint64_t regionId = m_rectangles[selectedRectangleIndex].region.id;
        removeRectangle(selectedRectangleIndex);
        if (m_regionRemovedCallback)
        {
            m_regionRemovedCallback(regionId);
        }
        return;
    }
    if (selected == deleteLineProfileAction)
    {
        const std::uint64_t lineProfileId = m_lines[selectedLineIndex].id;
        removeLine(selectedLineIndex);
        if (m_regionRemovedCallback)
        {
            m_regionRemovedCallback(lineProfileId);
        }
        return;
    }
    if (selected == clearLineProfileAction)
    {
        clearLines();
        clearRectangles();
        if (m_clearViewsCallback)
        {
            m_clearViewsCallback();
        }
        return;
    }

    if (selected == lineProfileAction)
    {
        setDrawMode(DrawShape::Line);
        return;
    }
    if (selected == roiHistogramAction)
    {
        setDrawMode(DrawShape::Rectangle, AnalysisMode::RoiHistogram);
        return;
    }
    if (selected == roiProjectionAction)
    {
        setDrawMode(DrawShape::Rectangle, AnalysisMode::RoiProjection);
        return;
    }

    AnalysisRequest request;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.rectangle = QRect(QPoint(0, 0), m_imageSize);

    if (selected == histogramAction)
    {
        request.mode = AnalysisMode::Histogram;
    }
    else if (selected == projectionAction)
    {
        request.mode = AnalysisMode::ProjectionProfile;
    }
    else if (selected == statisticsAction)
    {
        request.mode = AnalysisMode::Statistics;
    }

    if (m_analysisRequestCallback)
    {
        m_analysisRequestCallback(std::move(request));
    }
}

void LineProfileOverlayController::setAnalysisRequestCallback(std::function<void(AnalysisRequest)> callback)
{
    m_analysisRequestCallback = std::move(callback);
}

void LineProfileOverlayController::setClearViewsCallback(std::function<void()> callback)
{
    m_clearViewsCallback = std::move(callback);
}

void LineProfileOverlayController::setRegionRemovedCallback(std::function<void(std::uint64_t)> callback)
{
    m_regionRemovedCallback = std::move(callback);
}

void LineProfileOverlayController::setDrawMode(const DrawShape shape, const AnalysisMode analysisMode)
{
    m_drawShape = shape;
    m_drawAnalysisMode = analysisMode;
    m_hasStart = false;
    m_previewOutlineItem->setVisible(false);
    m_previewItem->setVisible(false);
    m_previewRectangleOutline->setVisible(false);
    m_previewRectangle->setVisible(false);
    m_view->setDragMode(shape != DrawShape::None ? QGraphicsView::NoDrag : QGraphicsView::ScrollHandDrag);
    m_view->viewport()->setCursor(Qt::CrossCursor);
}

int LineProfileOverlayController::addLine(const QPoint& start, const QPoint& end)
{
    LineProfileOverlay overlay;
    overlay.id = m_nextRegionId++;
    overlay.start = start;
    overlay.end = end;
    overlay.outline = new QGraphicsLineItem();
    overlay.inner = new QGraphicsLineItem();
    overlay.startHandle = new QGraphicsEllipseItem();
    overlay.endHandle = new QGraphicsEllipseItem();
    m_scene->addItem(overlay.outline);
    m_scene->addItem(overlay.inner);
    m_scene->addItem(overlay.startHandle);
    m_scene->addItem(overlay.endHandle);
    overlay.outline->setPen(cosmeticPen(Qt::white, 5.0, Qt::RoundCap, Qt::RoundJoin));
    overlay.inner->setPen(cosmeticPen(kBaslerBlue, 2.0, Qt::RoundCap, Qt::RoundJoin));
    for (QGraphicsEllipseItem* handle : {overlay.startHandle, overlay.endHandle})
    {
        handle->setPen(cosmeticPen(Qt::white, 2.0));
        handle->setBrush(kBaslerBlue);
        handle->setZValue(12.0);
    }
    overlay.outline->setZValue(10.0);
    overlay.inner->setZValue(11.0);
    m_lines.push_back(overlay);
    updateHandleRects();
    updateItems();
    return m_lines.size() - 1;
}

int LineProfileOverlayController::addRectangle(const QPoint& start, const QPoint& end)
{
    RectangleOverlay overlay;
    overlay.region.id = m_nextRegionId++;
    overlay.region.shape = AnalysisRegionShape::Rectangle;
    overlay.region.rectangle = clampedRectangle(QRect(start, end).normalized());
    overlay.outline = new QGraphicsRectItem();
    overlay.inner = new QGraphicsRectItem();
    m_scene->addItem(overlay.outline);
    m_scene->addItem(overlay.inner);
    overlay.outline->setPen(cosmeticPen(Qt::white, 5.0, Qt::SquareCap, Qt::RoundJoin));
    overlay.inner->setPen(cosmeticPen(kBaslerBlue, 2.0, Qt::SquareCap, Qt::RoundJoin));
    overlay.outline->setZValue(10.0);
    overlay.inner->setZValue(11.0);
    for (int index = 0; index < 4; ++index)
    {
        auto* handle = new QGraphicsEllipseItem();
        handle->setPen(cosmeticPen(Qt::white, 2.0));
        handle->setBrush(kBaslerBlue);
        handle->setZValue(12.0);
        m_scene->addItem(handle);
        overlay.handles.push_back(handle);
    }
    m_rectangles.push_back(std::move(overlay));
    updateHandleRects();
    updateItems();
    return m_rectangles.size() - 1;
}

void LineProfileOverlayController::updateHandleRects()
{
    const QTransform transform = m_view->transform();
    const qreal scaleX = std::hypot(transform.m11(), transform.m12());
    const qreal scaleY = std::hypot(transform.m21(), transform.m22());
    if (scaleX <= 0.0 || scaleY <= 0.0)
    {
        return;
    }

    constexpr qreal kHandleDiameter = 8.0;
    const QRectF rect(-kHandleDiameter / (2.0 * scaleX),
                      -kHandleDiameter / (2.0 * scaleY),
                      kHandleDiameter / scaleX,
                      kHandleDiameter / scaleY);
    for (LineProfileOverlay& overlay : m_lines)
    {
        overlay.startHandle->setRect(rect);
        overlay.endHandle->setRect(rect);
    }
    for (RectangleOverlay& overlay : m_rectangles)
    {
        for (QGraphicsEllipseItem* handle : overlay.handles)
        {
            handle->setRect(rect);
        }
    }
}

void LineProfileOverlayController::updateHover(const QPointF& scenePosition)
{
    int hoveredLineIndex = -1;
    int hoveredLineEndpoint = -1;
    int hoveredRectangleIndex = -1;
    int hoveredRectangleHandle = -1;

    if (hasImage() && m_drawShape == DrawShape::None)
    {
        hoveredRectangleIndex = rectangleNearHandle(scenePosition, &hoveredRectangleHandle);
        if (hoveredRectangleIndex < 0)
        {
            hoveredRectangleIndex = rectangleContaining(scenePosition);
            if (hoveredRectangleIndex < 0)
            {
                hoveredLineIndex = lineNearEndpoint(scenePosition, &hoveredLineEndpoint);
                if (hoveredLineIndex < 0)
                {
                    hoveredLineIndex = lineNearLine(scenePosition);
                }
            }
        }
    }

    if (m_hoverLineIndex == hoveredLineIndex
        && m_hoverLineEndpoint == hoveredLineEndpoint
        && m_hoverRectangleIndex == hoveredRectangleIndex
        && m_hoverRectangleHandle == hoveredRectangleHandle)
    {
        return;
    }

    m_hoverLineIndex = hoveredLineIndex;
    m_hoverLineEndpoint = hoveredLineEndpoint;
    m_hoverRectangleIndex = hoveredRectangleIndex;
    m_hoverRectangleHandle = hoveredRectangleHandle;
    updateOverlayAppearance();
}

void LineProfileOverlayController::updateOverlayAppearance()
{
    for (int index = 0; index < m_lines.size(); ++index)
    {
        LineProfileOverlay& overlay = m_lines[index];
        const bool bodyHovered = index == m_hoverLineIndex && m_hoverLineEndpoint < 0;
        const bool active = overlay.id == m_activeRegionId;
        overlay.outline->setPen(cosmeticPen(Qt::white,
                                            active ? 6.0 : 5.0,
                                            Qt::RoundCap,
                                            Qt::RoundJoin));
        overlay.inner->setPen(cosmeticPen(bodyHovered ? kAnalysisHoverOrange : kBaslerBlue,
                                          2.0,
                                          Qt::RoundCap,
                                          Qt::RoundJoin));
        overlay.startHandle->setBrush(index == m_hoverLineIndex && m_hoverLineEndpoint == 0
                                          ? kAnalysisHoverOrange
                                          : kBaslerBlue);
        overlay.endHandle->setBrush(index == m_hoverLineIndex && m_hoverLineEndpoint == 1
                                        ? kAnalysisHoverOrange
                                        : kBaslerBlue);
    }

    for (int index = 0; index < m_rectangles.size(); ++index)
    {
        RectangleOverlay& overlay = m_rectangles[index];
        const bool bodyHovered = index == m_hoverRectangleIndex && m_hoverRectangleHandle < 0;
        const bool active = overlay.region.id == m_activeRegionId;
        overlay.outline->setPen(cosmeticPen(Qt::white,
                                            active ? 6.0 : 5.0,
                                            Qt::SquareCap,
                                            Qt::RoundJoin));
        QColor fillColor = kBaslerBlue;
        fillColor.setAlpha(32);
        overlay.inner->setBrush(active ? QBrush(fillColor) : QBrush(Qt::NoBrush));
        overlay.inner->setPen(cosmeticPen(bodyHovered ? kAnalysisHoverOrange : kBaslerBlue,
                                          2.0,
                                          Qt::SquareCap,
                                          Qt::RoundJoin));
        for (int handleIndex = 0; handleIndex < overlay.handles.size(); ++handleIndex)
        {
            overlay.handles[handleIndex]->setBrush(index == m_hoverRectangleIndex
                                                       && handleIndex == m_hoverRectangleHandle
                                                   ? kAnalysisHoverOrange
                                                   : kBaslerBlue);
        }
    }
}

void LineProfileOverlayController::updateItems()
{
    for (LineProfileOverlay& overlay : m_lines)
    {
        const bool visible = hasImage();
        overlay.outline->setVisible(visible);
        overlay.inner->setVisible(visible);
        overlay.startHandle->setVisible(visible);
        overlay.endHandle->setVisible(visible);
        if (visible)
        {
            overlay.start = clampImagePoint(overlay.start);
            overlay.end = clampImagePoint(overlay.end);
            const QLineF line(overlay.start, overlay.end);
            overlay.outline->setLine(line);
            overlay.inner->setLine(line);
            overlay.startHandle->setPos(overlay.start);
            overlay.endHandle->setPos(overlay.end);
        }
    }
    for (RectangleOverlay& overlay : m_rectangles)
    {
        const bool visible = hasImage();
        overlay.outline->setVisible(visible);
        overlay.inner->setVisible(visible);
        for (QGraphicsEllipseItem* handle : overlay.handles)
        {
            handle->setVisible(visible);
        }
        if (visible)
        {
            overlay.region.rectangle = clampedRectangle(overlay.region.rectangle);
            const QRectF rect(QPointF(overlay.region.rectangle.topLeft()),
                              QPointF(overlay.region.rectangle.bottomRight()));
            overlay.outline->setRect(rect);
            overlay.inner->setRect(rect);
            for (int index = 0; index < overlay.handles.size(); ++index)
            {
                overlay.handles[index]->setPos(rectangleHandlePosition(overlay.region.rectangle, index));
            }
        }
    }
}

void LineProfileOverlayController::removeLine(const int index)
{
    if (index < 0 || index >= m_lines.size()) return;
    const LineProfileOverlay overlay = m_lines.takeAt(index);
    delete overlay.outline;
    delete overlay.inner;
    delete overlay.startHandle;
    delete overlay.endHandle;
}

void LineProfileOverlayController::clearLines()
{
    while (!m_lines.isEmpty()) removeLine(m_lines.size() - 1);
    m_dragLineIndex = -1;
    m_dragEndpoint = -1;
    m_previewItem->setVisible(false);
    m_previewOutlineItem->setVisible(false);
}

void LineProfileOverlayController::removeRectangle(const int index)
{
    if (index < 0 || index >= m_rectangles.size()) return;
    const RectangleOverlay overlay = m_rectangles.takeAt(index);
    delete overlay.outline;
    delete overlay.inner;
    for (QGraphicsEllipseItem* handle : overlay.handles)
    {
        delete handle;
    }
}

void LineProfileOverlayController::clearRectangles()
{
    while (!m_rectangles.isEmpty()) removeRectangle(m_rectangles.size() - 1);
    m_dragRectangleIndex = -1;
    m_dragRectangleHandle = -1;
    m_previewRectangle->setVisible(false);
    m_previewRectangleOutline->setVisible(false);
}

void LineProfileOverlayController::emitLineProfileRequest(const int index)
{
    if (index < 0 || index >= m_lines.size() || !hasImage() || !m_analysisRequestCallback)
    {
        return;
    }

    AnalysisRequest request;
    request.mode = AnalysisMode::LineProfile;
    request.region.id = m_lines[index].id;
    request.region.shape = AnalysisRegionShape::Line;
    request.region.rectangle = QRect(QPoint(0, 0), m_imageSize);
    request.region.line = QLine(m_lines[index].start, m_lines[index].end);
    m_analysisRequestCallback(std::move(request));
}

void LineProfileOverlayController::emitRectangleRequest(const int index, const AnalysisMode mode)
{
    if (index < 0 || index >= m_rectangles.size() || !hasImage() || !m_analysisRequestCallback)
    {
        return;
    }
    if (mode == AnalysisMode::RoiHistogram)
    {
        m_rectangles[index].hasHistogramResult = true;
    }
    else if (mode == AnalysisMode::RoiProjection)
    {
        m_rectangles[index].hasProjectionResult = true;
    }

    AnalysisRequest request;
    request.mode = mode;
    request.region = m_rectangles[index].region;
    m_analysisRequestCallback(std::move(request));
}

bool LineProfileOverlayController::hasImage() const noexcept
{
    return m_imageSize.width() > 0 && m_imageSize.height() > 0;
}

int LineProfileOverlayController::lineNearEndpoint(const QPointF& scenePosition, int* endpointIndex) const
{
    qreal bestDistance = kLineProfileHitRadius;
    int bestLine = -1;
    for (int index = 0; index < m_lines.size(); ++index)
    {
        const qreal startDistance = QLineF(scenePosition, m_lines[index].start).length();
        const qreal endDistance = QLineF(scenePosition, m_lines[index].end).length();
        const qreal distance = std::min(startDistance, endDistance);
        if (distance <= bestDistance)
        {
            bestDistance = distance;
            bestLine = index;
            if (endpointIndex != nullptr) *endpointIndex = startDistance <= endDistance ? 0 : 1;
        }
    }
    return bestLine;
}

int LineProfileOverlayController::lineNearLine(const QPointF& scenePosition) const
{
    qreal bestDistance = kLineProfileHitRadius;
    int bestLine = -1;
    for (int index = 0; index < m_lines.size(); ++index)
    {
        const QLineF line(m_lines[index].start, m_lines[index].end);
        if (line.length() <= 0.0) continue;
        const QPointF ab = line.p2() - line.p1();
        const QPointF ap = scenePosition - line.p1();
        const qreal abLengthSquared = ab.x() * ab.x() + ab.y() * ab.y();
        const qreal t = std::clamp((ap.x() * ab.x() + ap.y() * ab.y()) / abLengthSquared, 0.0, 1.0);
        const qreal distance = QLineF(scenePosition, line.p1() + ab * t).length();
        if (distance <= bestDistance) { bestDistance = distance; bestLine = index; }
    }
    return bestLine;
}

int LineProfileOverlayController::rectangleNearHandle(const QPointF& scenePosition, int* handleIndex) const
{
    qreal bestDistance = kLineProfileHitRadius;
    int bestRectangle = -1;
    for (int index = 0; index < m_rectangles.size(); ++index)
    {
        const QRect& rectangle = m_rectangles[index].region.rectangle;
        for (int corner = 0; corner < 4; ++corner)
        {
            const qreal distance = QLineF(scenePosition, rectangleHandlePosition(rectangle, corner)).length();
            if (distance <= bestDistance)
            {
                bestDistance = distance;
                bestRectangle = index;
                if (handleIndex != nullptr) *handleIndex = corner;
            }
        }
    }
    return bestRectangle;
}

QPointF LineProfileOverlayController::rectangleHandlePosition(const QRect& rectangle, const int handleIndex) const
{
    switch (handleIndex)
    {
    case 0: return rectangle.topLeft();
    case 1: return rectangle.topRight();
    case 2: return rectangle.bottomRight();
    default: return rectangle.bottomLeft();
    }
}

int LineProfileOverlayController::rectangleContaining(const QPointF& scenePosition) const
{
    for (int index = m_rectangles.size() - 1; index >= 0; --index)
    {
        if (m_rectangles[index].region.rectangle.contains(scenePosition.toPoint()))
        {
            return index;
        }
    }
    return -1;
}

QRect LineProfileOverlayController::clampedRectangle(QRect rectangle) const
{
    if (!hasImage())
    {
        return {};
    }
    rectangle = rectangle.normalized();
    const QRect bounds(QPoint(0, 0), m_imageSize);
    if (rectangle.width() > bounds.width() || rectangle.height() > bounds.height())
    {
        return bounds;
    }
    if (rectangle.left() < bounds.left()) rectangle.moveLeft(bounds.left());
    if (rectangle.top() < bounds.top()) rectangle.moveTop(bounds.top());
    if (rectangle.right() > bounds.right()) rectangle.moveRight(bounds.right());
    if (rectangle.bottom() > bounds.bottom()) rectangle.moveBottom(bounds.bottom());
    return rectangle.intersected(bounds);
}

QPoint LineProfileOverlayController::clampImagePoint(const QPointF& scenePosition) const
{
    return QPoint(std::clamp(static_cast<int>(std::round(scenePosition.x())), 0, m_imageSize.width() - 1),
                  std::clamp(static_cast<int>(std::round(scenePosition.y())), 0, m_imageSize.height() - 1));
}
