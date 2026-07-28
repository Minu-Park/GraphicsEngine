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
    , m_scene(scene)
    , m_view(view)
    , m_menuParent(menuParent)
    , m_previewOutlineItem(new QGraphicsLineItem())
    , m_previewItem(new QGraphicsLineItem())
{
    scene->addItem(m_previewOutlineItem);
    scene->addItem(m_previewItem);

    m_previewOutlineItem->setPen(cosmeticPen(Qt::white, 5.0, Qt::RoundCap, Qt::RoundJoin));
    m_previewItem->setPen(cosmeticPen(kBaslerBlue, 2.0, Qt::RoundCap, Qt::RoundJoin));
    m_previewOutlineItem->setZValue(10.0);
    m_previewItem->setZValue(11.0);
    m_previewOutlineItem->setVisible(false);
    m_previewItem->setVisible(false);
}

void LineProfileOverlayController::setImageSize(const QSize& size)
{
    m_imageSize = size;
    if (!hasImage())
    {
        clearLines();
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
    if (button == Qt::LeftButton && !m_drawMode)
    {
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

    const int lineIndex = addLine(m_lineStart, QPoint(x, y));
    emitLineProfileRequest(lineIndex);
    setDrawMode(false);
}

void LineProfileOverlayController::handleSceneDoubleClick(const QPointF& scenePosition, const Qt::MouseButton button)
{
    if (button == Qt::LeftButton
        && (lineNearEndpoint(scenePosition) >= 0 || lineNearLine(scenePosition) >= 0))
    {
        const int lineIndex = std::max(lineNearEndpoint(scenePosition), lineNearLine(scenePosition));
        emitLineProfileRequest(lineIndex);
    }
}

void LineProfileOverlayController::handleSceneRelease(const Qt::MouseButton button)
{
    if (button != Qt::LeftButton || m_dragEndpoint < 0 || m_dragLineIndex < 0)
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
    const int selectedLineIndex = std::max(lineNearEndpoint(scenePosition), lineNearLine(scenePosition));
    if (selectedLineIndex >= 0)
    {
        openLineProfileAction = menu.addAction(tr("Open Line Profile"));
        deleteLineProfileAction = menu.addAction(tr("Delete Line Profile"));
        menu.addSeparator();
    }
    else if (!m_lines.isEmpty())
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
        emitLineProfileRequest(selectedLineIndex);
        return;
    }
    if (selected == deleteLineProfileAction)
    {
        const std::uint64_t lineProfileId = m_lines[selectedLineIndex].id;
        removeLine(selectedLineIndex);
        if (m_lineProfileRemovedCallback)
        {
            m_lineProfileRemovedCallback(lineProfileId);
        }
        return;
    }
    if (selected == clearLineProfileAction)
    {
        clearLines();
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

void LineProfileOverlayController::setLineProfileRemovedCallback(std::function<void(std::uint64_t)> callback)
{
    m_lineProfileRemovedCallback = std::move(callback);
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

int LineProfileOverlayController::addLine(const QPoint& start, const QPoint& end)
{
    LineProfileOverlay overlay;
    overlay.id = m_nextLineProfileId++;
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

void LineProfileOverlayController::updateHandleRects()
{
    const qreal aspect = m_pixelAspectRatio > 0.0 ? m_pixelAspectRatio : 1.0;
    const QRectF rect(-4.5, -4.5 / aspect, 9.0, 9.0 / aspect);
    for (LineProfileOverlay& overlay : m_lines)
    {
        overlay.startHandle->setRect(rect);
        overlay.endHandle->setRect(rect);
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

void LineProfileOverlayController::emitLineProfileRequest(const int index)
{
    if (index < 0 || index >= m_lines.size() || !hasImage() || !m_analysisRequestCallback)
    {
        return;
    }

    AnalysisRequest request;
    request.mode = AnalysisMode::LineProfile;
    request.roi = QRect(QPoint(0, 0), m_imageSize);
    request.line = QLine(m_lines[index].start, m_lines[index].end);
    request.lineProfileId = m_lines[index].id;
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

QPoint LineProfileOverlayController::clampImagePoint(const QPointF& scenePosition) const
{
    return QPoint(std::clamp(static_cast<int>(std::round(scenePosition.x())), 0, m_imageSize.width() - 1),
                  std::clamp(static_cast<int>(std::round(scenePosition.y())), 0, m_imageSize.height() - 1));
}
