#include "LineProfileOverlayController.h"

#include <QGraphicsEllipseItem>
#include <QGraphicsLineItem>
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
    , m_view(view)
    , m_menuParent(menuParent)
    , m_lineOutlineItem(new QGraphicsLineItem())
    , m_lineInnerItem(new QGraphicsLineItem())
    , m_previewOutlineItem(new QGraphicsLineItem())
    , m_previewItem(new QGraphicsLineItem())
    , m_startHandle(new QGraphicsEllipseItem())
    , m_endHandle(new QGraphicsEllipseItem())
{
    scene->addItem(m_lineOutlineItem);
    scene->addItem(m_lineInnerItem);
    scene->addItem(m_previewOutlineItem);
    scene->addItem(m_previewItem);
    scene->addItem(m_startHandle);
    scene->addItem(m_endHandle);

    m_lineOutlineItem->setPen(cosmeticPen(Qt::white, 5.0, Qt::RoundCap, Qt::RoundJoin));
    m_lineInnerItem->setPen(cosmeticPen(kBaslerBlue, 2.0, Qt::RoundCap, Qt::RoundJoin));
    m_previewOutlineItem->setPen(cosmeticPen(Qt::white, 5.0, Qt::RoundCap, Qt::RoundJoin));
    m_previewItem->setPen(cosmeticPen(kBaslerBlue, 2.0, Qt::RoundCap, Qt::RoundJoin));
    updateHandleRects();

    for (QGraphicsEllipseItem* handle : {m_startHandle, m_endHandle})
    {
        handle->setPen(cosmeticPen(Qt::white, 2.0));
        handle->setBrush(kBaslerBlue);
        handle->setZValue(12.0);
        handle->setVisible(false);
    }

    m_lineOutlineItem->setZValue(10.0);
    m_lineInnerItem->setZValue(11.0);
    m_previewOutlineItem->setZValue(10.0);
    m_previewItem->setZValue(11.0);
    m_lineOutlineItem->setVisible(false);
    m_lineInnerItem->setVisible(false);
    m_previewOutlineItem->setVisible(false);
    m_previewItem->setVisible(false);
}

void LineProfileOverlayController::setImageSize(const QSize& size)
{
    m_imageSize = size;
    if (!hasImage())
    {
        clearLine();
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

void LineProfileOverlayController::setLineFromExternal(const QLine& line)
{
    if (!hasImage())
    {
        return;
    }

    setLine(clampImagePoint(line.p1()), clampImagePoint(line.p2()));
}

void LineProfileOverlayController::updatePreview(const QPointF& scenePosition)
{
    if (m_dragEndpoint >= 0 && m_hasLine)
    {
        const QPoint point = clampImagePoint(scenePosition);
        if (m_dragEndpoint == 0)
        {
            m_lineStart = point;
        }
        else
        {
            m_lineEnd = point;
        }
        updateItems();
        return;
    }

    if (!m_drawMode || !m_hasStart || !hasImage())
    {
        return;
    }

    const int x = std::clamp(static_cast<int>(std::floor(scenePosition.x())), 0, m_imageSize.width() - 1);
    const int y = std::clamp(static_cast<int>(std::floor(scenePosition.y())), 0, m_imageSize.height() - 1);
    const QLineF line(m_lineStart, QPoint(x, y));
    m_previewOutlineItem->setLine(line);
    m_previewItem->setLine(line);
    m_previewOutlineItem->setVisible(true);
    m_previewItem->setVisible(true);
}

void LineProfileOverlayController::handleSceneClick(const QPointF& scenePosition, const Qt::MouseButton button)
{
    if (button == Qt::LeftButton && !m_drawMode && m_hasLine)
    {
        int endpointIndex = -1;
        if (isNearEndpoint(scenePosition, &endpointIndex))
        {
            m_dragEndpoint = endpointIndex;
            m_view->setDragMode(QGraphicsView::NoDrag);
            m_view->viewport()->setCursor(Qt::SizeAllCursor);
            return;
        }
    }

    if (!m_drawMode || button != Qt::LeftButton || !hasImage())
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
        const QLineF line(m_lineStart, m_lineStart);
        m_previewOutlineItem->setLine(line);
        m_previewItem->setLine(line);
        m_previewOutlineItem->setVisible(true);
        m_previewItem->setVisible(true);
        return;
    }

    setLine(m_lineStart, QPoint(x, y));
    emitLineProfileRequest();
    setDrawMode(false);
}

void LineProfileOverlayController::handleSceneDoubleClick(const QPointF& scenePosition, const Qt::MouseButton button)
{
    if (button == Qt::LeftButton
        && m_hasLine
        && (isNearEndpoint(scenePosition) || isNearLine(scenePosition)))
    {
        emitLineProfileRequest();
    }
}

void LineProfileOverlayController::handleSceneRelease(const Qt::MouseButton button)
{
    if (button != Qt::LeftButton || m_dragEndpoint < 0)
    {
        return;
    }

    m_dragEndpoint = -1;
    m_view->setDragMode(QGraphicsView::ScrollHandDrag);
    m_view->viewport()->setCursor(Qt::CrossCursor);
    emitLineProfileRequest();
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
    if (m_hasLine
        && (isNearEndpoint(scenePosition) || isNearLine(scenePosition)))
    {
        openLineProfileAction = menu.addAction(tr("Open Line Profile"));
        deleteLineProfileAction = menu.addAction(tr("Delete Line Profile"));
        menu.addSeparator();
    }
    else if (m_hasLine)
    {
        clearLineProfileAction = menu.addAction(tr("Clear"));
        menu.addSeparator();
    }

    QAction* lineProfileAction = menu.addAction(tr("Line Profile"));
    QAction* histogramAction = menu.addAction(tr("Histogram"));
    QAction* projectionAction = menu.addAction(tr("Projection Profile"));
    menu.addSeparator();
    QAction* statisticsAction = menu.addAction(tr("Statistics"));

    QAction* selected = menu.exec(globalPosition);
    if (selected == nullptr)
    {
        return;
    }
    if (selected == openLineProfileAction)
    {
        emitLineProfileRequest();
        return;
    }
    if (selected == deleteLineProfileAction)
    {
        clearLine();
        if (m_clearViewsCallback)
        {
            m_clearViewsCallback();
        }
        return;
    }
    if (selected == clearLineProfileAction)
    {
        clearLine();
        if (m_clearViewsCallback)
        {
            m_clearViewsCallback();
        }
        return;
    }

    if (selected == lineProfileAction)
    {
        setDrawMode(true);
        return;
    }

    AnalysisRequest request;
    request.roi = QRect(QPoint(0, 0), m_imageSize);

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

void LineProfileOverlayController::setDrawMode(const bool enabled)
{
    m_drawMode = enabled;
    m_hasStart = false;
    m_previewOutlineItem->setVisible(false);
    m_previewItem->setVisible(false);
    m_view->setDragMode(enabled ? QGraphicsView::NoDrag : QGraphicsView::ScrollHandDrag);
    m_view->viewport()->setCursor(Qt::CrossCursor);
}

void LineProfileOverlayController::setLine(const QPoint& start, const QPoint& end)
{
    m_lineStart = start;
    m_lineEnd = end;
    m_hasLine = true;
    updateItems();
}

void LineProfileOverlayController::updateHandleRects()
{
    const qreal aspect = m_pixelAspectRatio > 0.0 ? m_pixelAspectRatio : 1.0;
    const QRectF rect(-4.5, -4.5 / aspect, 9.0, 9.0 / aspect);
    m_startHandle->setRect(rect);
    m_endHandle->setRect(rect);
}

void LineProfileOverlayController::updateItems()
{
    const bool visible = m_hasLine && hasImage();
    m_lineOutlineItem->setVisible(visible);
    m_lineInnerItem->setVisible(visible);
    m_startHandle->setVisible(visible);
    m_endHandle->setVisible(visible);
    if (!visible)
    {
        return;
    }

    m_lineStart = clampImagePoint(m_lineStart);
    m_lineEnd = clampImagePoint(m_lineEnd);
    const QLineF line(m_lineStart, m_lineEnd);
    m_lineOutlineItem->setLine(line);
    m_lineInnerItem->setLine(line);
    m_startHandle->setPos(m_lineStart);
    m_endHandle->setPos(m_lineEnd);
}

void LineProfileOverlayController::clearLine()
{
    m_hasLine = false;
    m_dragEndpoint = -1;
    m_lineOutlineItem->setVisible(false);
    m_lineInnerItem->setVisible(false);
    m_previewItem->setVisible(false);
    m_previewOutlineItem->setVisible(false);
    m_startHandle->setVisible(false);
    m_endHandle->setVisible(false);
}

void LineProfileOverlayController::emitLineProfileRequest()
{
    if (!m_hasLine || !hasImage() || !m_analysisRequestCallback)
    {
        return;
    }

    AnalysisRequest request;
    request.mode = AnalysisMode::LineProfile;
    request.roi = QRect(QPoint(0, 0), m_imageSize);
    request.line = QLine(m_lineStart, m_lineEnd);
    m_analysisRequestCallback(std::move(request));
}

bool LineProfileOverlayController::hasImage() const noexcept
{
    return m_imageSize.width() > 0 && m_imageSize.height() > 0;
}

bool LineProfileOverlayController::isNearEndpoint(const QPointF& scenePosition, int* endpointIndex) const
{
    if (!m_hasLine)
    {
        return false;
    }

    const qreal startDistance = QLineF(scenePosition, m_lineStart).length();
    const qreal endDistance = QLineF(scenePosition, m_lineEnd).length();
    const qreal bestDistance = std::min(startDistance, endDistance);
    if (bestDistance > kLineProfileHitRadius)
    {
        return false;
    }

    if (endpointIndex != nullptr)
    {
        *endpointIndex = startDistance <= endDistance ? 0 : 1;
    }
    return true;
}

bool LineProfileOverlayController::isNearLine(const QPointF& scenePosition) const
{
    if (!m_hasLine)
    {
        return false;
    }

    const QLineF line(m_lineStart, m_lineEnd);
    if (line.length() <= 0.0)
    {
        return false;
    }

    const QPointF a = line.p1();
    const QPointF b = line.p2();
    const QPointF p = scenePosition;
    const QPointF ab = b - a;
    const QPointF ap = p - a;
    const qreal abLengthSquared = ab.x() * ab.x() + ab.y() * ab.y();
    const qreal t = std::clamp((ap.x() * ab.x() + ap.y() * ab.y()) / abLengthSquared, 0.0, 1.0);
    const QPointF nearest = a + ab * t;
    return QLineF(p, nearest).length() <= kLineProfileHitRadius;
}

QPoint LineProfileOverlayController::clampImagePoint(const QPointF& scenePosition) const
{
    return QPoint(std::clamp(static_cast<int>(std::round(scenePosition.x())), 0, m_imageSize.width() - 1),
                  std::clamp(static_cast<int>(std::round(scenePosition.y())), 0, m_imageSize.height() - 1));
}
