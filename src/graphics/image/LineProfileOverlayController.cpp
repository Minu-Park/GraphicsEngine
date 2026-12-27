#include "LineProfileOverlayController.h"

#include <QApplication>
#include <QBrush>
#include <QFont>
#include <QGraphicsEllipseItem>
#include <QGraphicsLineItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsSimpleTextItem>
#include <QGraphicsView>
#include <QKeyEvent>
#include <QMenu>
#include <QPen>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace
{
constexpr qreal kLineProfileHitRadius = 6.0;
constexpr qreal kPixelCenterOffset = 0.5;
constexpr qreal kRectangleRotationHitRadius = 12.0;
constexpr qreal kRectangleRotationOffsetPixels = 18.0;
constexpr qreal kMinimumRectangleSize = 1.0;
constexpr int kRectangleRotationHandleFirst = 4;
constexpr int kRectangleRotationHandleLast = 7;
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

/**
 * @brief Formats the stable overlay ID shown beside an analysis shape.
 * @param shape Shape owning the ID.
 * @param id Stable source-local region ID.
 * @return A shape-prefixed label such as `L1` or `R2`.
 */
[[nodiscard]] QString overlayIdLabel(const AnalysisRegionShape shape,
                                     const std::uint64_t id)
{
    const QChar prefix = shape == AnalysisRegionShape::Line ? QLatin1Char('L') : QLatin1Char('R');
    return QStringLiteral("%1%2").arg(prefix).arg(static_cast<qulonglong>(id));
}

/**
 * @brief Initializes a screen-fixed ID label and its readable background.
 * @param label Text item that displays the overlay ID.
 * @param background Background item placed behind the text.
 * @param text Shape-prefixed stable overlay ID.
 */
void initializeOverlayLabel(QGraphicsSimpleTextItem* const label,
                            QGraphicsRectItem* const background,
                            const QString& text)
{
    const QPalette palette = QApplication::palette();
    QFont font = QApplication::font();
    font.setBold(true);

    label->setText(text);
    label->setFont(font);
    label->setBrush(palette.color(QPalette::ToolTipText));
    label->setFlag(QGraphicsItem::ItemIgnoresTransformations);
    label->setAcceptedMouseButtons(Qt::NoButton);
    label->setZValue(14.0);

    QColor backgroundColor = palette.color(QPalette::ToolTipBase);
    backgroundColor.setAlpha(220);
    background->setRect(label->boundingRect().adjusted(-3.0, -2.0, 3.0, 2.0));
    background->setPen(Qt::NoPen);
    background->setBrush(backgroundColor);
    background->setFlag(QGraphicsItem::ItemIgnoresTransformations);
    background->setAcceptedMouseButtons(Qt::NoButton);
    background->setZValue(13.0);
}

/**
 * @brief Converts a viewport-pixel offset into an image-scene offset.
 * @param view Image graphics view whose current transform is applied.
 * @param viewportOffset Offset measured in screen pixels.
 * @return Equivalent scene-space offset, or the input when the transform is singular.
 */
[[nodiscard]] QPointF sceneOffsetForViewportPixels(QGraphicsView* const view,
                                                    const QPointF& viewportOffset)
{
    bool invertible = false;
    const QTransform inverse = view->transform().inverted(&invertible);
    if (!invertible)
    {
        return viewportOffset;
    }
    return inverse.map(viewportOffset) - inverse.map(QPointF());
}

/** @brief Converts pixel-index coordinates to their scene-space pixel centers. */
[[nodiscard]] QPointF pixelCenterInScene(const QPointF& pixelPosition)
{
    return pixelPosition + QPointF(kPixelCenterOffset, kPixelCenterOffset);
}

/** @brief Converts a scene position to the pixel-index coordinate space. */
[[nodiscard]] QPointF pixelPositionInScene(const QPointF& scenePosition)
{
    return scenePosition - QPointF(kPixelCenterOffset, kPixelCenterOffset);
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
    updateItems();
}

void LineProfileOverlayController::syncViewportTransform()
{
    updateHandleRects();
    updateItems();
}

void LineProfileOverlayController::clearHover()
{
    if (m_hoverLineIndex < 0 && m_hoverRectangleIndex < 0)
    {
        updateCursor();
        return;
    }

    m_hoverLineIndex = -1;
    m_hoverLineEndpoint = -1;
    m_hoverRectangleIndex = -1;
    m_hoverRectangleHandle = -1;
    updateOverlayAppearance();
    updateCursor();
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

QVector<AnalysisRegion> LineProfileOverlayController::regionGeometry() const
{
    QVector<AnalysisRegion> result;
    result.reserve(m_lines.size() + m_rectangles.size());
    for (const auto& overlay : m_lines)
    {
        AnalysisRegion region;
        region.id = overlay.geometry->id;
        region.shape = AnalysisRegionShape::Line;
        region.line = QLine(overlay.geometry->start, overlay.geometry->end);
        result.push_back(region);
    }
    for (const auto& overlay : m_rectangles) result.push_back(static_cast<const AnalysisRegion&>(*overlay.geometry));
    return result;
}

void LineProfileOverlayController::setRegionChangedCallback(std::function<void(AnalysisRegion)> callback)
{
    m_regionChangedCallback = std::move(callback);
}

void LineProfileOverlayController::setLineFromExternal(const std::uint64_t lineProfileId, const QLine& line)
{
    if (!hasImage())
    {
        return;
    }

    for (LineProfileOverlay& overlay : m_lines)
    {
        if (overlay.geometry->id == lineProfileId)
        {
            overlay.geometry->start = clampImagePoint(line.p1());
            overlay.geometry->end = clampImagePoint(line.p2());
            updateItems();
            if (m_regionChangedCallback)
            {
                AnalysisRegion region;
                region.id = overlay.geometry->id;
                region.shape = AnalysisRegionShape::Line;
                region.line = QLine(overlay.geometry->start, overlay.geometry->end);
                m_regionChangedCallback(std::move(region));
            }
            return;
        }
    }
}

void LineProfileOverlayController::updatePreview(const QPointF& scenePosition,
                                                 const Qt::KeyboardModifiers modifiers)
{
    updateHover(scenePosition);

    if (m_dragEndpoint >= 0 && m_dragLineIndex >= 0 && m_dragLineIndex < m_lines.size())
    {
        const QPoint point = m_dragEndpoint == 0
            ? snappedLineEndpoint(scenePosition, m_lines[m_dragLineIndex].geometry->end, modifiers)
            : snappedLineEndpoint(scenePosition, m_lines[m_dragLineIndex].geometry->start, modifiers);
        if (m_dragEndpoint == 0)
        {
            m_lines[m_dragLineIndex].geometry->start = point;
        }
        else
        {
            m_lines[m_dragLineIndex].geometry->end = point;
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
        m_lines[m_dragLineIndex].geometry->start = moved.p1();
        m_lines[m_dragLineIndex].geometry->end = moved.p2();
        updateItems();
        return;
    }

    if (m_dragRectangleIndex >= 0 && m_dragRectangleIndex < m_rectangles.size())
    {
        RectangleOverlay& overlay = m_rectangles[m_dragRectangleIndex];
        if (m_dragRectangleHandle >= kRectangleRotationHandleFirst)
        {
            const QPointF point = pixelPositionInScene(scenePosition);
            constexpr double kPi = 3.14159265358979323846;
            const QPointF delta = point - m_rectangleDragOrigin.center;
            if (QLineF(m_rectangleDragOrigin.center, point).length() > 0.0)
            {
                const double currentAngle = std::atan2(delta.y(), delta.x()) * 180.0 / kPi;
                const double angleDelta = normalizedRectangleAngle(
                    currentAngle - m_rectangleDragStartAngle);
                double targetAngle = m_rectangleDragOrigin.angle + angleDelta;
                if ((modifiers & Qt::ShiftModifier) != Qt::NoModifier)
                {
                    targetAngle = std::round(targetAngle / 45.0) * 45.0;
                }
                overlay.geometry->angle = normalizedRectangleAngle(targetAngle);
            }
        }
        else if (m_dragRectangleHandle >= 0)
        {
            const AnalysisRegion& origin = m_rectangleDragOrigin;
            const QPointF cornerDirection(
                m_dragRectangleHandle == 0 || m_dragRectangleHandle == 3 ? -1.0 : 1.0,
                m_dragRectangleHandle < 2 ? -1.0 : 1.0);
            const QPointF outward = rectangleScenePoint(origin, cornerDirection) - origin.center;
            const QPoint pixel = clampImagePoint(scenePosition);
            const QPointF point = QPointF(pixel)
                + QPointF(outward.x() < 0.0 ? -0.5 : 0.5,
                          outward.y() < 0.0 ? -0.5 : 0.5);
            const QPointF localPoint = rectangleLocalPoint(origin, point);
            const QPointF anchor = m_dragRectangleHandle == 0
                ? QPointF(origin.width / 2.0, origin.height / 2.0)
                : m_dragRectangleHandle == 1
                    ? QPointF(-origin.width / 2.0, origin.height / 2.0)
                    : m_dragRectangleHandle == 2
                        ? QPointF(-origin.width / 2.0, -origin.height / 2.0)
                        : QPointF(origin.width / 2.0, -origin.height / 2.0);
            const QPointF localCenter = (anchor + localPoint) / 2.0;
            overlay.geometry->center = rectangleScenePoint(origin, localCenter);
            overlay.geometry->width = std::max(kMinimumRectangleSize,
                                            std::abs(localPoint.x() - anchor.x()));
            overlay.geometry->height = std::max(kMinimumRectangleSize,
                                             std::abs(localPoint.y() - anchor.y()));
            overlay.geometry->angle = origin.angle;
        }
        else
        {
            const QPointF point = clampImagePoint(scenePosition);
            overlay.geometry->center = m_rectangleDragOrigin.center
                + (point - m_rectangleDragStart);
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
        const QLineF line(pixelCenterInScene(m_lineStart),
                          pixelCenterInScene(snappedLineEndpoint(scenePosition,
                                                                m_lineStart,
                                                                modifiers)));
        m_previewOutlineItem->setLine(line);
        m_previewItem->setLine(line);
        m_previewOutlineItem->setVisible(true);
        m_previewItem->setVisible(true);
    }
    else
    {
        const QRectF rect(QRect(m_lineStart, QPoint(x, y)).normalized());
        m_previewRectangleOutline->setRect(rect);
        m_previewRectangle->setRect(rect);
        m_previewRectangleOutline->setVisible(true);
        m_previewRectangle->setVisible(true);
    }
}

void LineProfileOverlayController::handleSceneClick(const QPointF& scenePosition,
                                                    const Qt::MouseButton button,
                                                    const Qt::KeyboardModifiers modifiers)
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
            m_rectangleDragStart = handleIndex >= kRectangleRotationHandleFirst
                ? pixelPositionInScene(scenePosition)
                : clampImagePoint(scenePosition);
            m_rectangleDragOrigin = *m_rectangles[rectangleIndex].geometry;
            if (handleIndex >= kRectangleRotationHandleFirst)
            {
                constexpr double kPi = 3.14159265358979323846;
                const QPointF delta = m_rectangleDragStart - m_rectangleDragOrigin.center;
                m_rectangleDragStartAngle = std::atan2(delta.y(), delta.x()) * 180.0 / kPi;
            }
            m_view->setDragMode(QGraphicsView::NoDrag);
            m_view->viewport()->setCursor(handleIndex >= kRectangleRotationHandleFirst
                                              ? Qt::ClosedHandCursor
                                              : Qt::SizeAllCursor);
            return;
        }
        const int containingRectangle = rectangleContaining(scenePosition);
        if (containingRectangle >= 0)
        {
            m_dragRectangleIndex = containingRectangle;
            m_dragRectangleHandle = -1;
            m_rectangleDragStart = clampImagePoint(scenePosition);
            m_rectangleDragOrigin = *m_rectangles[containingRectangle].geometry;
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
            m_lineDragOrigin = QLine(m_lines[lineBodyIndex].geometry->start, m_lines[lineBodyIndex].geometry->end);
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
            const QLineF line(pixelCenterInScene(m_lineStart), pixelCenterInScene(m_lineStart));
            m_previewOutlineItem->setLine(line);
            m_previewItem->setLine(line);
            m_previewOutlineItem->setVisible(true);
            m_previewItem->setVisible(true);
        }
        else
        {
            const QRectF rect(QRect(m_lineStart, m_lineStart));
            m_previewRectangleOutline->setRect(rect);
            m_previewRectangle->setRect(rect);
            m_previewRectangleOutline->setVisible(true);
            m_previewRectangle->setVisible(true);
        }
        return;
    }

    if (m_drawShape == DrawShape::Line)
    {
        const int lineIndex = addLine(
            m_lineStart,
            snappedLineEndpoint(scenePosition, m_lineStart, modifiers));
        Q_UNUSED(lineIndex);
    }
    else
    {
        const int rectangleIndex = addRectangle(m_lineStart, QPoint(x, y));
        Q_UNUSED(rectangleIndex);
    }
    setDrawMode(DrawShape::None);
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
    if (button != Qt::LeftButton)
    {
        return;
    }

    if (m_dragRectangleIndex >= 0 && m_dragRectangleIndex < m_rectangles.size())
    {
        const auto region = static_cast<const AnalysisRegion&>(*m_rectangles[m_dragRectangleIndex].geometry);
        m_dragRectangleIndex = -1;
        m_dragRectangleHandle = -1;
        m_view->setDragMode(QGraphicsView::ScrollHandDrag);
        updateOverlayAppearance();
        updateCursor();
        if (m_regionChangedCallback) m_regionChangedCallback(region);
        return;
    }

    if (m_dragLineIndex < 0 || m_dragLineIndex >= m_lines.size())
    {
        m_dragRectangleIndex = m_dragRectangleHandle = -1;
        m_dragLineIndex = m_dragEndpoint = -1;
        m_view->setDragMode(QGraphicsView::ScrollHandDrag);
        updateOverlayAppearance();
        updateCursor();
        return;
    }

    AnalysisRegion region;
    region.id = m_lines[m_dragLineIndex].geometry->id;
    region.shape = AnalysisRegionShape::Line;
    region.line = QLine(m_lines[m_dragLineIndex].geometry->start, m_lines[m_dragLineIndex].geometry->end);
    m_dragEndpoint = -1;
    m_dragLineIndex = -1;
    m_view->setDragMode(QGraphicsView::ScrollHandDrag);
    updateCursor();
    if (m_regionChangedCallback) m_regionChangedCallback(region);
}

bool LineProfileOverlayController::handleKeyPress(QKeyEvent* const event)
{
    if (event == nullptr || !hasImage() || event->isAutoRepeat())
    {
        return false;
    }

    const Qt::KeyboardModifiers unsupportedModifiers = Qt::ControlModifier
        | Qt::AltModifier
        | Qt::MetaModifier;
    if ((event->modifiers() & unsupportedModifiers) != Qt::NoModifier)
    {
        return false;
    }

    const bool left = event->key() == Qt::Key_BracketLeft
        || event->key() == Qt::Key_BraceLeft;
    const bool right = event->key() == Qt::Key_BracketRight
        || event->key() == Qt::Key_BraceRight;
    if (!left && !right)
    {
        return false;
    }
    if (shortcutRectangleIndex() < 0)
    {
        return false;
    }

    const bool ninetyDegrees = event->key() == Qt::Key_BraceLeft
        || event->key() == Qt::Key_BraceRight
        || (event->modifiers() & Qt::ShiftModifier) != Qt::NoModifier;
    rotateRectangleByShortcut(left ? -1 : 1, ninetyDegrees ? 90.0 : 45.0);
    event->accept();
    return true;
}

void LineProfileOverlayController::rotateRectangleByShortcut(const int direction,
                                                              const double step)
{
    const int index = shortcutRectangleIndex();
    if (index < 0 || index >= m_rectangles.size())
    {
        return;
    }

    RectangleOverlay& overlay = m_rectangles[index];
    const double target = overlay.geometry->angle + static_cast<double>(direction) * step;
    overlay.geometry->angle = normalizedRectangleAngle(
        std::round(target / step) * step);
    updateItems();
    if (m_regionChangedCallback) m_regionChangedCallback(static_cast<const AnalysisRegion&>(*overlay.geometry));
}

int LineProfileOverlayController::shortcutRectangleIndex() const
{
    if (m_hoverRectangleIndex >= 0 && m_hoverRectangleIndex < m_rectangles.size())
    {
        return m_hoverRectangleIndex;
    }

    for (int index = m_rectangles.size() - 1; index >= 0; --index)
    {
        if (m_rectangles[index].geometry->id == m_activeRegionId)
        {
            return index;
        }
    }
    return -1;
}

void LineProfileOverlayController::showContextMenu(const QPointF& scenePosition, const QPoint& globalPosition)
{
    dismissContextMenu();
    if (!hasImage())
    {
        return;
    }

    updateHover(scenePosition);

    // The menu belongs to the hovered region's identity, not its current
    // position in the list. A host edit can reorder surviving ROIs.
    const std::uint64_t selectedRectangleId = m_hoverRectangleIndex >= 0
        ? m_rectangles[m_hoverRectangleIndex].geometry->id : 0;
    const std::uint64_t selectedLineId = m_hoverLineIndex >= 0
        ? m_lines[m_hoverLineIndex].geometry->id : 0;

    auto* const menu = new QMenu(m_menuParent);
    m_contextMenu = menu;
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    const auto addAction = [&](const QString& text, const ContextAction action) {
        menu->addAction(text, this, [this, menu, action, selectedRectangleId, selectedLineId] {
            if (m_contextMenu.data() == menu)
                performContextAction(action, selectedRectangleId, selectedLineId);
        });
    };

    addAction(tr("Line"), ContextAction::Line);
    addAction(tr("Rectangle"), ContextAction::Rectangle);
    menu->addSeparator();
    addAction(tr("Histogram"), ContextAction::Histogram);
    addAction(selectedLineId != 0 ? tr("Profile") : tr("Projection"), ContextAction::Projection);
    addAction(tr("Measure"), ContextAction::Measure);
    if (selectedRectangleId != 0 || selectedLineId != 0)
    {
        menu->addSeparator();
        addAction(tr("Delete"), ContextAction::Delete);
    }
    const bool hasRois = !m_lines.isEmpty() || !m_rectangles.isEmpty();
    const bool hasAnalysis = m_analysisAvailabilityCallback && m_analysisAvailabilityCallback();
    if (hasRois)
    {
        menu->addSeparator();
        addAction(tr("Clear ROIs"), ContextAction::ClearRois);
    }
    if (hasAnalysis)
    {
        if (!hasRois)
        {
            menu->addSeparator();
        }
        addAction(tr("Clear Results"), ContextAction::ClearResults);
    }
    // Menu actions belong to this view's transient popup, not a separate
    // synchronous event loop in the context-menu event handler.
    menu->popup(globalPosition);
}

void LineProfileOverlayController::dismissContextMenu()
{
    const auto menu = m_contextMenu;
    m_contextMenu.clear();
    if (menu) menu->close();
}

void LineProfileOverlayController::performContextAction(const ContextAction action,
                                                        const std::uint64_t selectedRectangleId,
                                                        const std::uint64_t selectedLineId)
{
    if (action == ContextAction::ClearRois)
    {
        clearLines();
        clearRectangles();
        return;
    }
    if (action == ContextAction::ClearResults)
    {
        if (m_clearResultsCallback)
        {
            m_clearResultsCallback();
        }
        return;
    }
    if (action == ContextAction::Rectangle)
    {
        setDrawMode(DrawShape::Rectangle);
        return;
    }
    if (action == ContextAction::Line)
    {
        setDrawMode(DrawShape::Line);
        return;
    }
    // Resolve the original identity against the current overlay list before
    // acting. A removed target is not a full-image analysis request.
    const auto indexForId = [](const auto& overlays, const std::uint64_t regionId) {
        if (regionId != 0)
        {
            for (int index = 0; index < overlays.size(); ++index)
            {
                if (overlays[index].geometry->id == regionId) return index;
            }
        }
        return -1;
    };
    const int selectedRectangleIndex = indexForId(m_rectangles, selectedRectangleId);
    const int selectedLineIndex = indexForId(m_lines, selectedLineId);
    if ((selectedRectangleId != 0 && selectedRectangleIndex < 0)
        || (selectedLineId != 0 && selectedLineIndex < 0))
    {
        return;
    }
    if (action == ContextAction::Histogram)
    {
        if (selectedRectangleIndex >= 0)
        {
            emitRectangleAnalysisRequest(selectedRectangleIndex, AnalysisMode::Histogram);
        }
        else if (selectedLineIndex >= 0)
        {
            emitLineAnalysisRequest(selectedLineIndex, AnalysisMode::Histogram);
        }
        else
        {
            emitFullImageAnalysisRequest(AnalysisMode::Histogram);
        }
        return;
    }
    if (action == ContextAction::Projection)
    {
        if (selectedRectangleIndex >= 0)
        {
            emitRectangleAnalysisRequest(selectedRectangleIndex, AnalysisMode::ProjectionProfile);
        }
        else if (selectedLineIndex >= 0)
        {
            emitLineProfileRequest(selectedLineIndex);
        }
        else
        {
            emitFullImageAnalysisRequest(AnalysisMode::ProjectionProfile);
        }
        return;
    }
    if (action == ContextAction::Measure)
    {
        if (selectedRectangleIndex >= 0)
        {
            emitRectangleAnalysisRequest(selectedRectangleIndex, AnalysisMode::Measure);
        }
        else if (selectedLineIndex >= 0)
        {
            emitLineAnalysisRequest(selectedLineIndex, AnalysisMode::Measure);
        }
        else
        {
            emitFullImageAnalysisRequest(AnalysisMode::Measure);
        }
        return;
    }
    if (action == ContextAction::Delete)
    {
        if (selectedRectangleIndex >= 0)
        {
            const std::uint64_t regionId = m_rectangles[selectedRectangleIndex].geometry->id;
            removeRectangle(selectedRectangleIndex);
            if (m_regionRemovedCallback)
            {
                m_regionRemovedCallback(regionId);
            }
        }
        else if (selectedLineIndex >= 0)
        {
            const std::uint64_t regionId = m_lines[selectedLineIndex].geometry->id;
            removeLine(selectedLineIndex);
            if (m_regionRemovedCallback)
            {
                m_regionRemovedCallback(regionId);
            }
        }
        m_hoverLineIndex = -1;
        m_hoverLineEndpoint = -1;
        m_hoverRectangleIndex = -1;
        m_hoverRectangleHandle = -1;
        updateOverlayAppearance();
        updateCursor();
    }
}

void LineProfileOverlayController::setAnalysisRequestCallback(std::function<void(AnalysisRequest)> callback)
{
    m_analysisRequestCallback = std::move(callback);
}

void LineProfileOverlayController::setClearResultsCallback(std::function<void()> callback)
{
    m_clearResultsCallback = std::move(callback);
}

void LineProfileOverlayController::setAnalysisAvailabilityCallback(std::function<bool()> callback)
{
    m_analysisAvailabilityCallback = std::move(callback);
}

void LineProfileOverlayController::setRegionRemovedCallback(std::function<void(std::uint64_t)> callback)
{
    m_regionRemovedCallback = std::move(callback);
}

void LineProfileOverlayController::setDrawMode(const DrawShape shape)
{
    m_drawShape = shape;
    m_hasStart = false;
    m_previewOutlineItem->setVisible(false);
    m_previewItem->setVisible(false);
    m_previewRectangleOutline->setVisible(false);
    m_previewRectangle->setVisible(false);
    m_view->setDragMode(shape != DrawShape::None ? QGraphicsView::NoDrag : QGraphicsView::ScrollHandDrag);
    updateOverlayAppearance();
    updateCursor();
}

int LineProfileOverlayController::addLine(const QPoint& start, const QPoint& end)
{
    LineProfileOverlay overlay;
    overlay.geometry = m_regions.create(AnalysisRegionShape::Line);
    overlay.geometry->start = start;
    overlay.geometry->end = end;
    overlay.outline = new QGraphicsLineItem();
    overlay.inner = new QGraphicsLineItem();
    overlay.startHandle = new QGraphicsEllipseItem();
    overlay.endHandle = new QGraphicsEllipseItem();
    overlay.labelBackground = new QGraphicsRectItem();
    overlay.label = new QGraphicsSimpleTextItem();
    m_scene->addItem(overlay.outline);
    m_scene->addItem(overlay.inner);
    m_scene->addItem(overlay.startHandle);
    m_scene->addItem(overlay.endHandle);
    m_scene->addItem(overlay.labelBackground);
    m_scene->addItem(overlay.label);
    initializeOverlayLabel(overlay.label,
                           overlay.labelBackground,
                           overlayIdLabel(AnalysisRegionShape::Line, overlay.geometry->id));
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
    if (m_regionChangedCallback)
    {
        AnalysisRegion region;
        region.id = overlay.geometry->id;
        region.shape = AnalysisRegionShape::Line;
        region.line = QLine(overlay.geometry->start, overlay.geometry->end);
        m_regionChangedCallback(region);
    }
    return m_lines.size() - 1;
}

int LineProfileOverlayController::addRectangle(const QPoint& start, const QPoint& end)
{
    AnalysisRegion region;
    region.shape = AnalysisRegionShape::Rectangle;
    region.center = (QPointF(start) + QPointF(end)) / 2.0;
    region.width = std::abs(end.x() - start.x()) + 1.0;
    region.height = std::abs(end.y() - start.y()) + 1.0;
    return addRectangle(region);
}

int LineProfileOverlayController::addRectangle(const AnalysisRegion& region)
{
    RectangleOverlay overlay;
    overlay.geometry = m_regions.create(AnalysisRegionShape::Rectangle);
    overlay.geometry->shape = AnalysisRegionShape::Rectangle;
    overlay.geometry->center = region.center;
    overlay.geometry->width = region.width;
    overlay.geometry->height = region.height;
    overlay.geometry->angle = normalizedRectangleAngle(region.angle);
    overlay.outline = new QGraphicsRectItem();
    overlay.inner = new QGraphicsRectItem();
    overlay.labelBackground = new QGraphicsRectItem();
    overlay.label = new QGraphicsSimpleTextItem();
    m_scene->addItem(overlay.outline);
    m_scene->addItem(overlay.inner);
    m_scene->addItem(overlay.labelBackground);
    m_scene->addItem(overlay.label);
    initializeOverlayLabel(overlay.label,
                           overlay.labelBackground,
                           overlayIdLabel(AnalysisRegionShape::Rectangle, overlay.geometry->id));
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
    if (m_regionChangedCallback) m_regionChangedCallback(static_cast<const AnalysisRegion&>(*m_rectangles.back().geometry));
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
    updateCursor();
}

void LineProfileOverlayController::updateCursor()
{
    if (m_dragRectangleIndex >= 0)
    {
        m_view->viewport()->setCursor(Qt::ClosedHandCursor);
        return;
    }

    if (m_dragLineIndex >= 0)
    {
        m_view->viewport()->setCursor(Qt::ClosedHandCursor);
        return;
    }

    if (m_drawShape != DrawShape::None)
    {
        m_view->viewport()->setCursor(Qt::CrossCursor);
        return;
    }

    if (m_hoverRectangleIndex >= 0)
    {
        switch (m_hoverRectangleHandle)
        {
        case kRectangleRotationHandleFirst:
        case kRectangleRotationHandleFirst + 1:
        case kRectangleRotationHandleFirst + 2:
        case kRectangleRotationHandleLast:
            m_view->viewport()->setCursor(Qt::OpenHandCursor);
            return;
        case 0:
        case 2:
            m_view->viewport()->setCursor(Qt::SizeFDiagCursor);
            return;
        case 1:
        case 3:
            m_view->viewport()->setCursor(Qt::SizeBDiagCursor);
            return;
        default:
            m_view->viewport()->setCursor(Qt::SizeAllCursor);
            return;
        }
    }

    if (m_hoverLineIndex >= 0)
    {
        m_view->viewport()->setCursor(Qt::SizeAllCursor);
        return;
    }

    m_view->viewport()->setCursor(Qt::CrossCursor);
}

void LineProfileOverlayController::updateOverlayAppearance()
{
    for (int index = 0; index < m_lines.size(); ++index)
    {
        LineProfileOverlay& overlay = m_lines[index];
        const bool bodyHovered = index == m_hoverLineIndex && m_hoverLineEndpoint < 0;
        const bool active = overlay.geometry->id == m_activeRegionId;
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
        const bool rotationZoneHovered = index == m_hoverRectangleIndex
            && m_hoverRectangleHandle >= kRectangleRotationHandleFirst;
        const bool active = overlay.geometry->id == m_activeRegionId;
        overlay.outline->setPen(cosmeticPen(Qt::white,
                                            active ? 6.0 : 5.0,
                                            Qt::SquareCap,
                                            Qt::RoundJoin));
        QColor fillColor = kBaslerBlue;
        fillColor.setAlpha(32);
        overlay.inner->setBrush(active ? QBrush(fillColor) : QBrush(Qt::NoBrush));
        overlay.inner->setPen(cosmeticPen(bodyHovered || rotationZoneHovered
                                              ? kAnalysisHoverOrange
                                              : kBaslerBlue,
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
        overlay.labelBackground->setVisible(visible);
        overlay.label->setVisible(visible);
        if (visible)
        {
            overlay.geometry->start = clampImagePoint(overlay.geometry->start);
            overlay.geometry->end = clampImagePoint(overlay.geometry->end);
            const QLineF line(pixelCenterInScene(overlay.geometry->start), pixelCenterInScene(overlay.geometry->end));
            overlay.outline->setLine(line);
            overlay.inner->setLine(line);
            overlay.startHandle->setPos(pixelCenterInScene(overlay.geometry->start));
            overlay.endHandle->setPos(pixelCenterInScene(overlay.geometry->end));
            const QPointF labelPosition = (line.p1() + line.p2()) / 2.0
                + sceneOffsetForViewportPixels(m_view, QPointF(6.0, -16.0));
            overlay.labelBackground->setPos(labelPosition);
            overlay.label->setPos(labelPosition);
        }
    }
    for (RectangleOverlay& overlay : m_rectangles)
    {
        const bool visible = hasImage();
        overlay.outline->setVisible(visible);
        overlay.inner->setVisible(visible);
        overlay.labelBackground->setVisible(visible);
        overlay.label->setVisible(visible);
        for (QGraphicsEllipseItem* handle : overlay.handles)
        {
            handle->setVisible(visible);
        }
        if (visible)
        {
            const QRectF rect(-overlay.geometry->width / 2.0,
                              -overlay.geometry->height / 2.0,
                              overlay.geometry->width,
                              overlay.geometry->height);
            overlay.outline->setRect(rect);
            overlay.inner->setRect(rect);
            overlay.outline->setPos(pixelCenterInScene(overlay.geometry->center));
            overlay.inner->setPos(pixelCenterInScene(overlay.geometry->center));
            overlay.outline->setRotation(overlay.geometry->angle);
            overlay.inner->setRotation(overlay.geometry->angle);
            for (int index = 0; index < overlay.handles.size(); ++index)
            {
                overlay.handles[index]->setPos(
                    pixelCenterInScene(rectangleHandlePosition(*overlay.geometry, index)));
            }
            const QPointF labelAnchor = rectangleScenePoint(
                *overlay.geometry,
                QPointF(-overlay.geometry->width / 2.0, -overlay.geometry->height / 2.0));
            const QPointF labelPosition = pixelCenterInScene(labelAnchor)
                + sceneOffsetForViewportPixels(m_view, QPointF(5.0, 5.0));
            overlay.labelBackground->setPos(labelPosition);
            overlay.label->setPos(labelPosition);
        }
    }
}

void LineProfileOverlayController::removeLine(const int index)
{
    if (index < 0 || index >= m_lines.size()) return;
    const LineProfileOverlay overlay = m_lines.takeAt(index);
    m_regions.remove(overlay.geometry->id);
    delete overlay.outline;
    delete overlay.inner;
    delete overlay.startHandle;
    delete overlay.endHandle;
    delete overlay.label;
    delete overlay.labelBackground;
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
    m_regions.remove(overlay.geometry->id);
    delete overlay.outline;
    delete overlay.inner;
    delete overlay.label;
    delete overlay.labelBackground;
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

QVector<RoiRecord> LineProfileOverlayController::regions()
{
    return m_regions.records();
}

std::optional<RoiRecord> LineProfileOverlayController::activeRegion()
{
    return m_regions.read(m_activeRegionId);
}

bool LineProfileOverlayController::regionEditBusy() const
{
    return m_hasStart || m_dragLineIndex >= 0 || m_dragRectangleIndex >= 0;
}
bool LineProfileOverlayController::validGeometry(const AnalysisRegion& region) const
{
    const auto pointValid = [this](const QPointF& point) {
        return std::isfinite(point.x()) && std::isfinite(point.y()) && point.x() >= 0 && point.y() >= 0
            && point.x() <= m_imageSize.width() - 1 && point.y() <= m_imageSize.height() - 1;
    };
    if (region.shape == AnalysisRegionShape::Line) return pointValid(region.line.p1()) && pointValid(region.line.p2());
    if (region.shape != AnalysisRegionShape::Rectangle) return false;
    return pointValid(region.center) && std::isfinite(region.width) && std::isfinite(region.height) && std::isfinite(region.angle)
        && region.width >= 1 && region.height >= 1 && region.width <= m_imageSize.width() && region.height <= m_imageSize.height()
        && region.angle >= -180 && region.angle <= 180;
}
std::optional<RoiRecord> LineProfileOverlayController::findRegion(const QString& id)
{
    for (const auto& record : m_regions.records()) if (record.id == id) return record;
    return {};
}
RoiResult LineProfileOverlayController::createRegion(const AnalysisRegion& region)
{
    if (!hasImage()) return {RoiError::Unsupported};
    if (regionEditBusy()) return {RoiError::Busy};
    if (!validGeometry(region)) return {RoiError::InvalidArgument};
    std::shared_ptr<RoiGeometry> geometry;
    if (region.shape == AnalysisRegionShape::Line) {
        geometry = m_lines[addLine(region.line.p1(), region.line.p2())].geometry;
    } else {
        geometry = m_rectangles[addRectangle(region)].geometry;
    }
    return {RoiError::None, m_regions.read(geometry->id)};
}
RoiResult LineProfileOverlayController::updateRegion(const QString& id, const AnalysisRegion& region, std::optional<quint64> revision)
{
    if (regionEditBusy()) return {RoiError::Busy};
    const auto before = findRegion(id); if (!before) return {RoiError::NotFound};
    if (revision && before->revision != *revision) return {RoiError::Conflict};
    if (!hasImage() || before->region.shape != region.shape) return {RoiError::Unsupported};
    if (!validGeometry(region)) return {RoiError::InvalidArgument};
    for (auto& overlay : m_lines) if (overlay.geometry->id == before->region.id) {
        overlay.geometry->start = region.line.p1(); overlay.geometry->end = region.line.p2();
    }
    for (auto& overlay : m_rectangles) if (overlay.geometry->id == before->region.id) {
        overlay.geometry->center = region.center; overlay.geometry->width = region.width; overlay.geometry->height = region.height;
        overlay.geometry->angle = normalizedRectangleAngle(region.angle);
    }
    updateItems();
    const auto updated = m_regions.read(before->region.id);
    if (updated && m_regionChangedCallback) m_regionChangedCallback(updated->region);
    return {RoiError::None, updated};
}
RoiResult LineProfileOverlayController::renameRegion(const QString& id, const QString& name, std::optional<quint64> revision)
{
    if (regionEditBusy()) return {RoiError::Busy};
    if (name.size() > 128 || name.contains(QChar::Null) || name.contains('\n') || name.contains('\r') || name.contains('\t'))
        return {RoiError::InvalidArgument};
    const auto before = findRegion(id); if (!before) return {RoiError::NotFound};
    if (revision && before->revision != *revision) return {RoiError::Conflict};
    for (auto& overlay : m_lines) if (overlay.geometry->id == before->region.id) {
        overlay.geometry->name = name;
        initializeOverlayLabel(overlay.label, overlay.labelBackground, name.isEmpty() ? overlayIdLabel(AnalysisRegionShape::Line, before->region.id) : name);
    }
    for (auto& overlay : m_rectangles) if (overlay.geometry->id == before->region.id) {
        overlay.geometry->name = name;
        initializeOverlayLabel(overlay.label, overlay.labelBackground, name.isEmpty() ? overlayIdLabel(AnalysisRegionShape::Rectangle, before->region.id) : name);
    }
    updateItems(); return {RoiError::None, m_regions.read(before->region.id)};
}
RoiResult LineProfileOverlayController::removeRegion(const QString& id, std::optional<quint64> revision)
{
    if (regionEditBusy()) return {RoiError::Busy};
    const auto before = findRegion(id); if (!before) return {RoiError::NotFound};
    if (revision && before->revision != *revision) return {RoiError::Conflict};
    for (int index = 0; index < m_lines.size(); ++index) if (m_lines[index].geometry->id == before->region.id) { removeLine(index); break; }
    for (int index = 0; index < m_rectangles.size(); ++index) if (m_rectangles[index].geometry->id == before->region.id) { removeRectangle(index); break; }
    if (m_regionRemovedCallback) m_regionRemovedCallback(before->region.id);
    m_hoverLineIndex = m_hoverLineEndpoint = m_hoverRectangleIndex = m_hoverRectangleHandle = -1;
    if (m_activeRegionId == before->region.id) m_activeRegionId = 0;
    updateOverlayAppearance(); updateCursor();
    return {};
}

void LineProfileOverlayController::emitLineProfileRequest(const int index)
{
    if (index < 0 || index >= m_lines.size() || !hasImage() || !m_analysisRequestCallback)
    {
        return;
    }

    AnalysisRequest request;
    request.mode = AnalysisMode::LineProfile;
    request.region.id = m_lines[index].geometry->id;
    request.region.shape = AnalysisRegionShape::Line;
    request.region.line = QLine(m_lines[index].geometry->start, m_lines[index].geometry->end);
    m_analysisRequestCallback(std::move(request));
}

void LineProfileOverlayController::emitLineAnalysisRequest(const int index, const AnalysisMode mode)
{
    if (index < 0 || index >= m_lines.size() || !hasImage() || !m_analysisRequestCallback)
    {
        return;
    }

    AnalysisRequest request;
    request.mode = mode;
    request.region.id = m_lines[index].geometry->id;
    request.region.shape = AnalysisRegionShape::Line;
    request.region.line = QLine(m_lines[index].geometry->start, m_lines[index].geometry->end);
    m_analysisRequestCallback(std::move(request));
}

void LineProfileOverlayController::emitRectangleAnalysisRequest(const int index, const AnalysisMode mode)
{
    if (index < 0 || index >= m_rectangles.size() || !hasImage() || !m_analysisRequestCallback)
    {
        return;
    }
    AnalysisRequest request;
    request.mode = mode;
    request.region = *m_rectangles[index].geometry;
    m_analysisRequestCallback(std::move(request));
}

void LineProfileOverlayController::emitFullImageAnalysisRequest(const AnalysisMode mode)
{
    if (!hasImage() || !m_analysisRequestCallback)
    {
        return;
    }

    AnalysisRequest request;
    request.mode = mode;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF((static_cast<double>(m_imageSize.width()) - 1.0) / 2.0,
                                    (static_cast<double>(m_imageSize.height()) - 1.0) / 2.0);
    request.region.width = static_cast<double>(m_imageSize.width());
    request.region.height = static_cast<double>(m_imageSize.height());
    request.region.angle = 0.0;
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
    const QPointF viewPosition = m_view->transform().map(scenePosition);
    for (int index = 0; index < m_lines.size(); ++index)
    {
        const qreal startDistance = QLineF(
            viewPosition,
            m_view->transform().map(pixelCenterInScene(m_lines[index].geometry->start))).length();
        const qreal endDistance = QLineF(
            viewPosition,
            m_view->transform().map(pixelCenterInScene(m_lines[index].geometry->end))).length();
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
    const QPointF viewPosition = m_view->transform().map(scenePosition);
    for (int index = 0; index < m_lines.size(); ++index)
    {
        const QLineF line(
            m_view->transform().map(pixelCenterInScene(m_lines[index].geometry->start)),
            m_view->transform().map(pixelCenterInScene(m_lines[index].geometry->end)));
        if (line.length() <= 0.0) continue;
        const QPointF ab = line.p2() - line.p1();
        const QPointF ap = viewPosition - line.p1();
        const qreal abLengthSquared = ab.x() * ab.x() + ab.y() * ab.y();
        const qreal t = std::clamp((ap.x() * ab.x() + ap.y() * ab.y()) / abLengthSquared, 0.0, 1.0);
        const qreal distance = QLineF(viewPosition, line.p1() + ab * t).length();
        if (distance <= bestDistance) { bestDistance = distance; bestLine = index; }
    }
    return bestLine;
}

int LineProfileOverlayController::rectangleNearHandle(const QPointF& scenePosition, int* handleIndex) const
{
    qreal bestDistance = std::numeric_limits<qreal>::max();
    int bestRectangle = -1;
    for (int index = 0; index < m_rectangles.size(); ++index)
    {
        const AnalysisRegion& region = *m_rectangles[index].geometry;
        for (int handle = 0; handle <= kRectangleRotationHandleLast; ++handle)
        {
            const QPointF viewPosition = m_view->transform().map(scenePosition);
            const QPointF handleViewPosition = m_view->transform().map(
                pixelCenterInScene(rectangleHandlePosition(region, handle)));
            const qreal distance = QLineF(viewPosition, handleViewPosition).length();
            const qreal hitRadius = handle >= kRectangleRotationHandleFirst
                ? kRectangleRotationHitRadius
                : kLineProfileHitRadius;
            if (distance <= hitRadius && distance < bestDistance)
            {
                bestDistance = distance;
                bestRectangle = index;
                if (handleIndex != nullptr) *handleIndex = handle;
            }
        }
    }
    return bestRectangle;
}

QPointF LineProfileOverlayController::rectangleHandlePosition(const AnalysisRegion& region,
                                                              const int handleIndex) const
{
    if (handleIndex >= kRectangleRotationHandleFirst
        && handleIndex <= kRectangleRotationHandleLast)
    {
        const int cornerIndex = handleIndex - kRectangleRotationHandleFirst;
        const QPointF corner = rectangleHandlePosition(region, cornerIndex);
        const QTransform viewTransform = m_view->transform();
        const QPointF viewCenter = viewTransform.map(region.center);
        const QPointF viewCorner = viewTransform.map(corner);
        QPointF outward = viewCorner - viewCenter;
        const qreal outwardLength = std::hypot(outward.x(), outward.y());
        bool invertible = false;
        const QTransform inverse = viewTransform.inverted(&invertible);
        if (outwardLength <= 0.0 || !invertible)
        {
            return corner;
        }
        outward /= outwardLength;
        return inverse.map(viewCorner + outward * kRectangleRotationOffsetPixels);
    }

    const double halfWidth = region.width / 2.0;
    const double halfHeight = region.height / 2.0;
    switch (handleIndex)
    {
    case 0: return rectangleScenePoint(region, QPointF(-halfWidth, -halfHeight));
    case 1: return rectangleScenePoint(region, QPointF(halfWidth, -halfHeight));
    case 2: return rectangleScenePoint(region, QPointF(halfWidth, halfHeight));
    default: return rectangleScenePoint(region, QPointF(-halfWidth, halfHeight));
    }
}

int LineProfileOverlayController::rectangleContaining(const QPointF& scenePosition) const
{
    for (int index = m_rectangles.size() - 1; index >= 0; --index)
    {
        const QPointF local = rectangleLocalPoint(*m_rectangles[index].geometry,
                                                  pixelPositionInScene(scenePosition));
        if (std::abs(local.x()) <= m_rectangles[index].geometry->width / 2.0
            && std::abs(local.y()) <= m_rectangles[index].geometry->height / 2.0)
        {
            return index;
        }
    }
    return -1;
}

double LineProfileOverlayController::normalizedRectangleAngle(const double angle) noexcept
{
    if (!std::isfinite(angle))
    {
        return 0.0;
    }

    double normalized = std::fmod(angle + 180.0, 360.0);
    if (normalized < 0.0)
    {
        normalized += 360.0;
    }
    return normalized - 180.0;
}

QPointF LineProfileOverlayController::rectangleLocalPoint(const AnalysisRegion& region,
                                                          const QPointF& scenePosition) const
{
    constexpr double kPi = 3.14159265358979323846;
    const double angle = normalizedRectangleAngle(region.angle) * kPi / 180.0;
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    const QPointF delta = scenePosition - region.center;
    return QPointF(delta.x() * cosine + delta.y() * sine,
                   -delta.x() * sine + delta.y() * cosine);
}

QPointF LineProfileOverlayController::rectangleScenePoint(const AnalysisRegion& region,
                                                          const QPointF& localPosition) const
{
    constexpr double kPi = 3.14159265358979323846;
    const double angle = normalizedRectangleAngle(region.angle) * kPi / 180.0;
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    return region.center + QPointF(localPosition.x() * cosine - localPosition.y() * sine,
                                   localPosition.x() * sine + localPosition.y() * cosine);
}

QPoint LineProfileOverlayController::snappedLineEndpoint(const QPointF& scenePosition,
                                                         const QPoint& origin,
                                                         const Qt::KeyboardModifiers modifiers) const
{
    const QPoint rawPoint = clampImagePoint(scenePosition);
    if ((modifiers & Qt::ShiftModifier) == Qt::NoModifier)
    {
        return rawPoint;
    }

    constexpr double kPi = 3.14159265358979323846;
    const QPointF delta = QPointF(rawPoint) - QPointF(origin);
    const double length = std::hypot(delta.x(), delta.y());
    if (length <= 0.0)
    {
        return origin;
    }

    const double angle = std::atan2(delta.y(), delta.x());
    const double step = kPi / 4.0;
    const double snappedAngle = std::round(angle / step) * step;
    const QPoint snappedPoint = origin + QPoint(
        qRound(length * std::cos(snappedAngle)),
        qRound(length * std::sin(snappedAngle)));
    return clampImagePoint(snappedPoint);
}

QPoint LineProfileOverlayController::clampImagePoint(const QPointF& scenePosition) const
{
    const QPointF pixelPosition = pixelPositionInScene(scenePosition);
    return QPoint(std::clamp(static_cast<int>(std::round(pixelPosition.x())),
                             0,
                             m_imageSize.width() - 1),
                  std::clamp(static_cast<int>(std::round(pixelPosition.y())),
                             0,
                             m_imageSize.height() - 1));
}
