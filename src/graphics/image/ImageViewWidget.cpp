#include "ImageViewWidget.h"

#include <QAction>
#include <QContextMenuEvent>
#include <QFrame>
#include <QGraphicsEllipseItem>
#include <QGraphicsLineItem>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QIcon>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QResizeEvent>
#include <QString>

#include <algorithm>
#include <functional>
#include <utility>

namespace
{
constexpr qreal kMinZoomFactor = 0.05;
constexpr qreal kMaxZoomFactor = 64.0;
constexpr qreal kSceneEdgeEpsilon = 0.01;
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

class ImageGraphicsView final : public QGraphicsView
{
public:
    explicit ImageGraphicsView(QWidget* parent = nullptr)
        : QGraphicsView(parent)
    {
    }

    std::function<void()> onResized;
    std::function<void(const QPointF&)> onMouseMoved;
    std::function<void(const QPointF&, Qt::MouseButton)> onMousePressed;
    std::function<void(const QPointF&, Qt::MouseButton)> onMouseDoubleClicked;
    std::function<void(Qt::MouseButton)> onMouseReleased;
    std::function<void()> onMouseLeft;
    std::function<void(const QPointF&, const QPoint&)> onContextMenu;

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QGraphicsView::resizeEvent(event);
        if (onResized)
        {
            onResized();
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        QGraphicsView::mouseMoveEvent(event);
        if (onMouseMoved)
        {
            onMouseMoved(mapToScene(event->position().toPoint()));
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (onMousePressed)
        {
            onMousePressed(mapToScene(event->position().toPoint()), event->button());
        }
        QGraphicsView::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        QGraphicsView::mouseReleaseEvent(event);
        if (onMouseReleased)
        {
            onMouseReleased(event->button());
        }
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (onMouseDoubleClicked)
        {
            onMouseDoubleClicked(mapToScene(event->position().toPoint()), event->button());
        }
        QGraphicsView::mouseDoubleClickEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        if (onContextMenu)
        {
            onContextMenu(mapToScene(event->pos()), event->globalPos());
            return;
        }
        QGraphicsView::contextMenuEvent(event);
    }

    void leaveEvent(QEvent* event) override
    {
        QGraphicsView::leaveEvent(event);
        if (onMouseLeft)
        {
            onMouseLeft();
        }
    }
};
}

ImageViewWidget::ImageViewWidget(QWidget* parent)
    : QWidget(parent)
    , m_view(new ImageGraphicsView(this))
    , m_scene(new QGraphicsScene(this))
    , m_pixmapItem(new QGraphicsPixmapItem())
    , m_lineProfileOutlineItem(new QGraphicsLineItem())
    , m_lineProfileInnerItem(new QGraphicsLineItem())
    , m_lineProfilePreviewOutlineItem(new QGraphicsLineItem())
    , m_lineProfilePreviewItem(new QGraphicsLineItem())
    , m_lineProfileStartHandle(new QGraphicsEllipseItem())
    , m_lineProfileEndHandle(new QGraphicsEllipseItem())
    , m_actionZoomIn(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-zoom-in-48.png")),
                                 tr("Zoom In"),
                                 this))
    , m_actionZoomOut(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-zoom-out-48.png")),
                                  tr("Zoom Out"),
                                  this))
    , m_actionOriginal(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-one-to-one-48.png")),
                                   tr("Original"),
                                   this))
    , m_actionFit(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-expand-48.png")),
                              tr("Fit"),
                              this))
{
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_view);

    m_scene->addItem(m_pixmapItem);
    m_scene->addItem(m_lineProfileOutlineItem);
    m_scene->addItem(m_lineProfileInnerItem);
    m_scene->addItem(m_lineProfilePreviewOutlineItem);
    m_scene->addItem(m_lineProfilePreviewItem);
    m_scene->addItem(m_lineProfileStartHandle);
    m_scene->addItem(m_lineProfileEndHandle);

    m_lineProfileOutlineItem->setPen(cosmeticPen(Qt::white, 5.0, Qt::RoundCap, Qt::RoundJoin));
    m_lineProfileInnerItem->setPen(cosmeticPen(kBaslerBlue, 2.0, Qt::RoundCap, Qt::RoundJoin));
    m_lineProfilePreviewOutlineItem->setPen(cosmeticPen(Qt::white, 5.0, Qt::RoundCap, Qt::RoundJoin));
    m_lineProfilePreviewItem->setPen(cosmeticPen(kBaslerBlue, 2.0, Qt::RoundCap, Qt::RoundJoin));
    updateLineProfileHandleRects();
    for (QGraphicsEllipseItem* handle : {m_lineProfileStartHandle, m_lineProfileEndHandle})
    {
        handle->setPen(cosmeticPen(Qt::white, 2.0));
        handle->setBrush(kBaslerBlue);
        handle->setZValue(12.0);
        handle->setVisible(false);
    }
    m_lineProfileOutlineItem->setZValue(10.0);
    m_lineProfileInnerItem->setZValue(11.0);
    m_lineProfilePreviewOutlineItem->setZValue(10.0);
    m_lineProfilePreviewItem->setZValue(11.0);
    m_lineProfileOutlineItem->setVisible(false);
    m_lineProfileInnerItem->setVisible(false);
    m_lineProfilePreviewOutlineItem->setVisible(false);
    m_lineProfilePreviewItem->setVisible(false);
    m_view->setScene(m_scene);
    m_view->setRenderHint(QPainter::Antialiasing, false);
    m_view->setRenderHint(QPainter::SmoothPixmapTransform, true); // Aspect ratio scaling benefits from smoothing
    m_view->setOptimizationFlag(QGraphicsView::DontAdjustForAntialiasing, true);
    m_view->setAlignment(Qt::AlignCenter);
    m_view->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    m_view->setResizeAnchor(QGraphicsView::AnchorViewCenter);
    m_view->setDragMode(QGraphicsView::ScrollHandDrag);
    m_view->setBackgroundBrush(Qt::white);
    m_view->setFrameShape(QFrame::NoFrame);
    m_view->setMouseTracking(true);
    m_view->viewport()->setMouseTracking(true);

    m_actionFit->setCheckable(true);
    m_actionFit->setChecked(false);

    connect(m_actionZoomIn, &QAction::triggered, this, [this]()
    {
        setZoomFactor(m_zoomFactor * 1.2);
    });
    connect(m_actionZoomOut, &QAction::triggered, this, [this]()
    {
        setZoomFactor(m_zoomFactor / 1.2);
    });
    connect(m_actionOriginal, &QAction::triggered, this, [this]()
    {
        resetZoom();
    });
    connect(m_actionFit, &QAction::toggled, this, [this](const bool enabled)
    {
        setFitMode(enabled);
    });

    static_cast<ImageGraphicsView*>(m_view)->onResized = [this]()
    {
        if (m_fitMode)
        {
            applyViewTransform();
        }
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseMoved = [this](const QPointF& scenePosition)
    {
        updateLineProfilePreview(scenePosition);
        updateHoverInfo(scenePosition);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMousePressed = [this](const QPointF& scenePosition, const Qt::MouseButton button)
    {
        handleSceneClick(scenePosition, button);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseDoubleClicked = [this](const QPointF& scenePosition, const Qt::MouseButton button)
    {
        handleSceneDoubleClick(scenePosition, button);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseReleased = [this](const Qt::MouseButton button)
    {
        handleSceneRelease(button);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseLeft = [this]()
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
        emit hoverInfoChanged(QString());
    };
    static_cast<ImageGraphicsView*>(m_view)->onContextMenu = [this](const QPointF& scenePosition, const QPoint& globalPosition)
    {
        showContextMenu(scenePosition, globalPosition);
    };
}

void ImageViewWidget::setImage(const QImage& image)
{
    const QSize previousSize = m_image.size();
    const bool geometryChanged = (previousSize != image.size());

    m_image = image;
    m_lastHoverX = -1;
    m_lastHoverY = -1;
    updateSceneContent();

    // In manual mode, reapplying center/transform for every stream frame causes
    // cumulative drift. If geometry is unchanged, keep the current viewport as-is.
    if (!m_fitMode && !geometryChanged)
    {
        emit zoomChanged(zoomPercent());
        return;
    }

    applyViewTransform();
}

void ImageViewWidget::setHoverSourceImage(const QImage& image)
{
    m_hoverSourceImage = image;
    m_lastHoverX = -1;
    m_lastHoverY = -1;
}

void ImageViewWidget::setHoverTextProvider(std::function<QString(const QPoint&)> provider)
{
    m_hoverTextProvider = std::move(provider);
    m_lastHoverX = -1;
    m_lastHoverY = -1;
}

void ImageViewWidget::setLineProfileLineFromExternal(const QLine& line)
{
    if (m_image.isNull())
    {
        return;
    }

    setLineProfileLine(clampImagePoint(line.p1()), clampImagePoint(line.p2()));
}

void ImageViewWidget::setPixelAspectRatio(const qreal ratio)
{
    if (qFuzzyCompare(m_pixelAspectRatio, ratio) || ratio <= 0.0)
    {
        return;
    }

    m_pixelAspectRatio = ratio;
    updateLineProfileHandleRects();
    applyViewTransform();
}

const QImage& ImageViewWidget::image() const noexcept
{
    return m_image;
}

void ImageViewWidget::setFitMode(const bool enabled)
{
    m_fitMode = enabled;
    m_actionFit->blockSignals(true);
    m_actionFit->setChecked(enabled);
    m_actionFit->blockSignals(false);
    applyViewTransform();
}

bool ImageViewWidget::isFitMode() const noexcept
{
    return m_fitMode;
}

void ImageViewWidget::resetZoom()
{
    m_zoomFactor = 1.0;
    setFitMode(false);
    applyViewTransform();
}

void ImageViewWidget::setZoomFactor(const qreal factor)
{
    m_zoomFactor = std::clamp(factor, kMinZoomFactor, kMaxZoomFactor);
    setFitMode(false);
    applyViewTransform();
}

qreal ImageViewWidget::zoomPercent() const noexcept
{
    // Return horizontal zoom as the representative value
    return m_view->transform().m11() * 100.0;
}

QAction* ImageViewWidget::actionZoomIn() const noexcept
{
    return m_actionZoomIn;
}

QAction* ImageViewWidget::actionZoomOut() const noexcept
{
    return m_actionZoomOut;
}

QAction* ImageViewWidget::actionOriginal() const noexcept
{
    return m_actionOriginal;
}

QAction* ImageViewWidget::actionFit() const noexcept
{
    return m_actionFit;
}

void ImageViewWidget::applyViewTransform()
{
    if (m_image.isNull())
    {
        m_view->resetTransform();
        emit zoomChanged(0.0);
        return;
    }

    if (m_fitMode)
    {
        const QSize viewportSize = m_view->viewport()->size();
        if (viewportSize.width() <= 0 || viewportSize.height() <= 0)
        {
            return;
        }

        m_view->resetTransform();
        // Calculate fit scale considering physical aspect ratio
        const qreal displayWidth = static_cast<qreal>(m_image.width());
        const qreal displayHeight = static_cast<qreal>(m_image.height()) * m_pixelAspectRatio;

        const qreal scaleX = static_cast<qreal>(viewportSize.width()) / displayWidth;
        const qreal scaleY = static_cast<qreal>(viewportSize.height()) / displayHeight;
        const qreal fitScale = std::min(scaleX, scaleY);

        m_view->scale(fitScale, fitScale * m_pixelAspectRatio);
        m_view->centerOn(m_pixmapItem);
        emit zoomChanged(zoomPercent());
    }
    else
    {
        m_view->resetTransform();
        // Manual zoom factor is applied to horizontal axis, and vertical axis is adjusted by aspect ratio
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        m_view->centerOn(m_pixmapItem);
        emit zoomChanged(zoomPercent());
    }
}

void ImageViewWidget::updateSceneContent()
{
    if (m_image.isNull())
    {
        m_pixmapItem->setPixmap(QPixmap());
        m_lineProfileOutlineItem->setVisible(false);
        m_lineProfileInnerItem->setVisible(false);
        m_lineProfilePreviewOutlineItem->setVisible(false);
        m_lineProfilePreviewItem->setVisible(false);
        m_lineProfileStartHandle->setVisible(false);
        m_lineProfileEndHandle->setVisible(false);
        m_scene->setSceneRect(QRectF());
        return;
    }

    m_pixmapItem->setPixmap(QPixmap::fromImage(m_image));
    QRectF sceneRect(m_pixmapItem->pixmap().rect());
    sceneRect.adjust(0.0, 0.0, -kSceneEdgeEpsilon, -kSceneEdgeEpsilon);
    m_scene->setSceneRect(sceneRect);
    updateLineProfileItems();
}

void ImageViewWidget::showContextMenu(const QPoint& globalPosition)
{
    showContextMenu(QPointF(), globalPosition);
}

void ImageViewWidget::showContextMenu(const QPointF& scenePosition, const QPoint& globalPosition)
{
    if (m_image.isNull())
    {
        return;
    }

    QMenu menu(this);
    QAction* openLineProfileAction = nullptr;
    QAction* deleteLineProfileAction = nullptr;
    QAction* clearLineProfileAction = nullptr;
    if (m_hasLineProfileLine
        && (isNearLineProfileEndpoint(scenePosition) || isNearLineProfileLine(scenePosition)))
    {
        openLineProfileAction = menu.addAction(tr("Open Line Profile"));
        deleteLineProfileAction = menu.addAction(tr("Delete Line Profile"));
        menu.addSeparator();
    }
    else if (m_hasLineProfileLine)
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
        clearLineProfileLine();
        emit analysisViewsClearRequested();
        return;
    }
    if (selected == clearLineProfileAction)
    {
        clearLineProfileLine();
        emit analysisViewsClearRequested();
        return;
    }

    if (selected == lineProfileAction)
    {
        setLineProfileDrawMode(true);
        return;
    }

    AnalysisRequest request;
    request.roi = QRect(QPoint(0, 0), m_image.size());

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

    emit analysisRequestCreated(request);
}

void ImageViewWidget::handleSceneClick(const QPointF& scenePosition, const Qt::MouseButton button)
{
    if (button == Qt::LeftButton && !m_lineProfileDrawMode && m_hasLineProfileLine)
    {
        int endpointIndex = -1;
        if (isNearLineProfileEndpoint(scenePosition, &endpointIndex))
        {
            m_dragLineProfileEndpoint = endpointIndex;
            m_view->setDragMode(QGraphicsView::NoDrag);
            m_view->viewport()->setCursor(Qt::SizeAllCursor);
            return;
        }
    }

    if (!m_lineProfileDrawMode || button != Qt::LeftButton || m_image.isNull())
    {
        return;
    }

    const int x = static_cast<int>(std::floor(scenePosition.x()));
    const int y = static_cast<int>(std::floor(scenePosition.y()));
    if (x < 0 || y < 0 || x >= m_image.width() || y >= m_image.height())
    {
        return;
    }

    if (!m_hasLineProfileStart)
    {
        m_lineProfileStart = QPoint(x, y);
        m_hasLineProfileStart = true;
        const QLineF line(m_lineProfileStart, m_lineProfileStart);
        m_lineProfilePreviewOutlineItem->setLine(line);
        m_lineProfilePreviewItem->setLine(line);
        m_lineProfilePreviewOutlineItem->setVisible(true);
        m_lineProfilePreviewItem->setVisible(true);
        return;
    }

    setLineProfileLine(m_lineProfileStart, QPoint(x, y));

    emitLineProfileRequest();

    setLineProfileDrawMode(false);
}

void ImageViewWidget::handleSceneDoubleClick(const QPointF& scenePosition, const Qt::MouseButton button)
{
    if (button == Qt::LeftButton
        && m_hasLineProfileLine
        && (isNearLineProfileEndpoint(scenePosition) || isNearLineProfileLine(scenePosition)))
    {
        emitLineProfileRequest();
    }
}

void ImageViewWidget::handleSceneRelease(const Qt::MouseButton button)
{
    if (button != Qt::LeftButton || m_dragLineProfileEndpoint < 0)
    {
        return;
    }

    m_dragLineProfileEndpoint = -1;
    m_view->setDragMode(QGraphicsView::ScrollHandDrag);
    m_view->viewport()->setCursor(Qt::ArrowCursor);
    emitLineProfileRequest();
}

void ImageViewWidget::updateLineProfilePreview(const QPointF& scenePosition)
{
    if (m_dragLineProfileEndpoint >= 0 && m_hasLineProfileLine)
    {
        const QPoint point = clampImagePoint(scenePosition);
        if (m_dragLineProfileEndpoint == 0)
        {
            m_lineProfileStart = point;
        }
        else
        {
            m_lineProfileEnd = point;
        }
        updateLineProfileItems();
        return;
    }

    if (!m_lineProfileDrawMode || !m_hasLineProfileStart)
    {
        return;
    }

    const int x = std::clamp(static_cast<int>(std::floor(scenePosition.x())), 0, m_image.width() - 1);
    const int y = std::clamp(static_cast<int>(std::floor(scenePosition.y())), 0, m_image.height() - 1);
    const QLineF line(m_lineProfileStart, QPoint(x, y));
    m_lineProfilePreviewOutlineItem->setLine(line);
    m_lineProfilePreviewItem->setLine(line);
    m_lineProfilePreviewOutlineItem->setVisible(true);
    m_lineProfilePreviewItem->setVisible(true);
}

void ImageViewWidget::setLineProfileDrawMode(const bool enabled)
{
    m_lineProfileDrawMode = enabled;
    m_hasLineProfileStart = false;
    m_lineProfilePreviewOutlineItem->setVisible(false);
    m_lineProfilePreviewItem->setVisible(false);
    m_view->setDragMode(enabled ? QGraphicsView::NoDrag : QGraphicsView::ScrollHandDrag);
    m_view->viewport()->setCursor(enabled ? Qt::CrossCursor : Qt::ArrowCursor);
}

void ImageViewWidget::setLineProfileLine(const QPoint& start, const QPoint& end)
{
    m_lineProfileStart = start;
    m_lineProfileEnd = end;
    m_hasLineProfileLine = true;
    updateLineProfileItems();
}

void ImageViewWidget::updateLineProfileHandleRects()
{
    const qreal aspect = m_pixelAspectRatio > 0.0 ? m_pixelAspectRatio : 1.0;
    const QRectF rect(-4.5, -4.5 / aspect, 9.0, 9.0 / aspect);
    m_lineProfileStartHandle->setRect(rect);
    m_lineProfileEndHandle->setRect(rect);
}

void ImageViewWidget::updateLineProfileItems()
{
    const bool visible = m_hasLineProfileLine && !m_image.isNull();
    m_lineProfileOutlineItem->setVisible(visible);
    m_lineProfileInnerItem->setVisible(visible);
    m_lineProfileStartHandle->setVisible(visible);
    m_lineProfileEndHandle->setVisible(visible);
    if (!visible)
    {
        return;
    }

    m_lineProfileStart = clampImagePoint(m_lineProfileStart);
    m_lineProfileEnd = clampImagePoint(m_lineProfileEnd);
    const QLineF line(m_lineProfileStart, m_lineProfileEnd);
    m_lineProfileOutlineItem->setLine(line);
    m_lineProfileInnerItem->setLine(line);
    m_lineProfileStartHandle->setPos(m_lineProfileStart);
    m_lineProfileEndHandle->setPos(m_lineProfileEnd);
}

void ImageViewWidget::clearLineProfileLine()
{
    m_hasLineProfileLine = false;
    m_dragLineProfileEndpoint = -1;
    m_lineProfileOutlineItem->setVisible(false);
    m_lineProfileInnerItem->setVisible(false);
    m_lineProfilePreviewItem->setVisible(false);
    m_lineProfilePreviewOutlineItem->setVisible(false);
    m_lineProfileStartHandle->setVisible(false);
    m_lineProfileEndHandle->setVisible(false);
}

void ImageViewWidget::emitLineProfileRequest()
{
    if (!m_hasLineProfileLine || m_image.isNull())
    {
        return;
    }

    AnalysisRequest request;
    request.mode = AnalysisMode::LineProfile;
    request.roi = QRect(QPoint(0, 0), m_image.size());
    request.line = QLine(m_lineProfileStart, m_lineProfileEnd);
    emit analysisRequestCreated(request);
}

bool ImageViewWidget::isNearLineProfileEndpoint(const QPointF& scenePosition, int* endpointIndex) const
{
    if (!m_hasLineProfileLine)
    {
        return false;
    }

    const qreal startDistance = QLineF(scenePosition, m_lineProfileStart).length();
    const qreal endDistance = QLineF(scenePosition, m_lineProfileEnd).length();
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

bool ImageViewWidget::isNearLineProfileLine(const QPointF& scenePosition) const
{
    if (!m_hasLineProfileLine)
    {
        return false;
    }

    const QLineF line(m_lineProfileStart, m_lineProfileEnd);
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

QPoint ImageViewWidget::clampImagePoint(const QPointF& scenePosition) const
{
    return QPoint(std::clamp(static_cast<int>(std::round(scenePosition.x())), 0, m_image.width() - 1),
                  std::clamp(static_cast<int>(std::round(scenePosition.y())), 0, m_image.height() - 1));
}

void ImageViewWidget::updateHoverInfo(const QPointF& scenePosition)
{
    const QImage& hoverImage = !m_hoverSourceImage.isNull() ? m_hoverSourceImage : m_image;
    if (m_image.isNull() || hoverImage.isNull())
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
        emit hoverInfoChanged(QString());
        return;
    }

    const int x = static_cast<int>(std::floor(scenePosition.x()));
    const int y = static_cast<int>(std::floor(scenePosition.y()));

    if (x == m_lastHoverX && y == m_lastHoverY)
    {
        return;
    }

    m_lastHoverX = x;
    m_lastHoverY = y;

    if (x < 0 || y < 0 || x >= hoverImage.width() || y >= hoverImage.height())
    {
        emit hoverInfoChanged(QString());
        return;
    }

    QString pixelText;
    if (m_hoverTextProvider)
    {
        pixelText = m_hoverTextProvider(QPoint(x, y));
    }
    else if (hoverImage.depth() == 16 && hoverImage.format() == QImage::Format_Grayscale16)
    {
        const auto* line = reinterpret_cast<const quint16*>(hoverImage.constScanLine(y));
        const quint16 value = line[x];
        pixelText = tr("X %1  Y %2  %3 (0x%4)")
            .arg(x)
            .arg(y)
            .arg(value)
            .arg(value, 4, 16, QLatin1Char('0')).toUpper();
        pixelText.replace("0X", "0x");
    }
    else
    {
        const QColor color = hoverImage.pixelColor(x, y);
        if (hoverImage.isGrayscale())
        {
            pixelText = tr("X %1  Y %2  Gray %3")
                .arg(x)
                .arg(y)
                .arg(color.value());
        }
        else
        {
            pixelText = tr("X %1  Y %2  RGB [%3, %4, %5]")
                .arg(x)
                .arg(y)
                .arg(color.red())
                .arg(color.green())
                .arg(color.blue());
        }
    }

    emit hoverInfoChanged(pixelText);
}
