#include "ImageViewWidget.h"

#include "ImageOverlayScrollBarController.h"
#include "LineProfileOverlayController.h"

#include <QAction>
#include <QColor>
#include <QContextMenuEvent>
#include <QCursor>
#include <QFrame>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QIcon>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QString>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace
{
constexpr qreal kMinZoomFactor = 0.05;
constexpr qreal kMaxZoomFactor = 64.0;
constexpr qreal kSceneEdgeEpsilon = 0.01;
constexpr qint64 kHoverUpdateIntervalMs = 100;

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
    std::function<void(const QPointF&, int)> onCtrlWheel;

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
        const bool startsViewportPan = event->button() == Qt::LeftButton && dragMode() == QGraphicsView::ScrollHandDrag;
        QGraphicsView::mousePressEvent(event);
        if (startsViewportPan)
        {
            viewport()->setCursor(Qt::ClosedHandCursor);
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        QGraphicsView::mouseReleaseEvent(event);
        if (onMouseReleased)
        {
            onMouseReleased(event->button());
        }
        if (event->button() == Qt::LeftButton && dragMode() == QGraphicsView::ScrollHandDrag)
        {
            viewport()->setCursor(Qt::CrossCursor);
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

    void wheelEvent(QWheelEvent* event) override
    {
        if (event->modifiers() & Qt::ControlModifier && onCtrlWheel)
        {
            const QPointF scenePos = mapToScene(event->position().toPoint());
            onCtrlWheel(scenePos, event->angleDelta().y());
            event->accept();
            return;
        }
        QGraphicsView::wheelEvent(event);
    }
};

class ImageGraphicsItem final : public QGraphicsItem
{
public:
    void setImage(const QImage& image, const QSize& logicalImageSize)
    {
        const QRectF nextBounds(QPointF(), logicalImageSize);
        if (nextBounds != m_bounds)
        {
            prepareGeometryChange();
            m_bounds = nextBounds;
        }

        m_image = image;
        update();
    }

    [[nodiscard]] QRectF boundingRect() const override
    {
        return m_bounds;
    }

    void paint(
        QPainter* painter,
        const QStyleOptionGraphicsItem*,
        QWidget*) override
    {
        if (!m_image.isNull())
        {
            painter->drawImage(m_bounds, m_image);
        }
    }

private:
    QImage m_image;
    QRectF m_bounds;
};
}

ImageViewWidget::ImageViewWidget(QWidget* parent)
    : QWidget(parent)
    , m_view(new ImageGraphicsView(this))
    , m_scene(new QGraphicsScene(this))
    , m_imageItem(new ImageGraphicsItem())
    , m_overlayScrollBars(new ImageOverlayScrollBarController(m_view, this))
    , m_lineProfileOverlay(new LineProfileOverlayController(m_scene, m_view, this, this))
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

    m_scene->addItem(m_imageItem);

    m_lineProfileOverlay->setAnalysisRequestCallback([this](AnalysisRequest request)
    {
        emit analysisRequestCreated(std::move(request));
    });
    m_lineProfileOverlay->setClearViewsCallback([this]()
    {
        emit analysisViewsClearRequested();
    });

    m_view->setScene(m_scene);
    m_view->setRenderHint(QPainter::Antialiasing, false);
    m_view->setRenderHint(QPainter::SmoothPixmapTransform, false);
    m_view->setOptimizationFlag(QGraphicsView::DontAdjustForAntialiasing, true);
    m_view->setViewportUpdateMode(QGraphicsView::MinimalViewportUpdate);
    m_view->setAlignment(Qt::AlignCenter);
    m_view->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    m_view->setResizeAnchor(QGraphicsView::AnchorViewCenter);
    m_view->setDragMode(QGraphicsView::ScrollHandDrag);
    m_view->viewport()->setCursor(Qt::CrossCursor);
    m_view->setBackgroundBrush(Qt::white);
    m_view->setFrameShape(QFrame::NoFrame);
    m_view->setMouseTracking(true);
    m_view->viewport()->setMouseTracking(true);

    m_actionFit->setCheckable(true);
    m_actionFit->setChecked(true);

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
        m_overlayScrollBars->sync();
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseMoved = [this](const QPointF& scenePosition)
    {
        m_lastSceneMousePos = scenePosition;
        m_mouseInsideViewport = true;
        m_lineProfileOverlay->updatePreview(scenePosition);
        updateHoverInfo(scenePosition);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMousePressed = [this](const QPointF& scenePosition, const Qt::MouseButton button)
    {
        m_lineProfileOverlay->handleSceneClick(scenePosition, button);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseDoubleClicked = [this](const QPointF& scenePosition, const Qt::MouseButton button)
    {
        m_lineProfileOverlay->handleSceneDoubleClick(scenePosition, button);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseReleased = [this](const Qt::MouseButton button)
    {
        m_lineProfileOverlay->handleSceneRelease(button);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseLeft = [this]()
    {
        m_mouseInsideViewport = false;
        m_lastSceneMousePos = QPointF();
        m_lastHoverX = -1;
        m_lastHoverY = -1;
        emit hoverInfoChanged(QString());
    };
    static_cast<ImageGraphicsView*>(m_view)->onContextMenu = [this](const QPointF& scenePosition, const QPoint& globalPosition)
    {
        m_lineProfileOverlay->showContextMenu(scenePosition, globalPosition);
    };
    static_cast<ImageGraphicsView*>(m_view)->onCtrlWheel = [this](const QPointF& scenePos, const int angleDelta)
    {
        if (m_image.isNull())
        {
            return;
        }

        const qreal scaleFactor = (angleDelta > 0) ? 1.2 : (1.0 / 1.2);
        const qreal newZoom = std::clamp(m_zoomFactor * scaleFactor, kMinZoomFactor, kMaxZoomFactor);
        if (qFuzzyCompare(newZoom, m_zoomFactor))
        {
            return;
        }

        m_zoomFactor = newZoom;
        m_fitMode = false;
        m_actionFit->blockSignals(true);
        m_actionFit->setChecked(false);
        m_actionFit->blockSignals(false);

        const QPoint viewportPos = m_view->mapFromScene(scenePos);
        m_view->resetTransform();
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        const QPointF newScenePos = m_view->mapToScene(viewportPos);
        m_view->translate((newScenePos.x() - scenePos.x()), (newScenePos.y() - scenePos.y()));

        m_lastManualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
    };
}

void ImageViewWidget::setImage(const QImage& image, QSize logicalImageSize)
{
    if (!logicalImageSize.isValid())
    {
        logicalImageSize = image.size();
    }

    const bool geometryChanged = m_logicalImageSize != logicalImageSize;

    m_image = image;
    m_logicalImageSize = logicalImageSize;
    if (geometryChanged)
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
    }
    updateSceneContent();

    // In manual mode, reapplying center/transform for every stream frame causes
    // cumulative drift. If geometry is unchanged, keep the current viewport as-is.
    if (!m_fitMode && !geometryChanged)
    {
        updateHoverInfoAtCursor();
        return;
    }

    applyViewTransform();
    updateHoverInfoAtCursor();
}

void ImageViewWidget::setHoverSourceImage(const QImage& image)
{
    m_hoverSourceImage = image;
    m_lastHoverX = -1;
    m_lastHoverY = -1;
}

void ImageViewWidget::setHoverTextProvider(std::function<QString(const QPoint&)> provider)
{
    if (!provider && !m_hoverTextProvider)
    {
        return;
    }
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

    m_lineProfileOverlay->setLineFromExternal(line);
}

void ImageViewWidget::setPixelAspectRatio(const qreal ratio)
{
    if (qFuzzyCompare(m_pixelAspectRatio, ratio) || ratio <= 0.0)
    {
        return;
    }

    m_pixelAspectRatio = ratio;
    m_lineProfileOverlay->setPixelAspectRatio(ratio);
    applyViewTransform();
}

const QImage& ImageViewWidget::image() const noexcept
{
    return m_image;
}

void ImageViewWidget::setFitMode(const bool enabled)
{
    if (m_fitMode && !enabled && !m_image.isNull())
    {
        m_fitMode = false;
        m_actionFit->blockSignals(true);
        m_actionFit->setChecked(false);
        m_actionFit->blockSignals(false);

        m_view->resetTransform();
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        if (!m_lastManualCenter.isNull())
        {
            m_view->centerOn(m_lastManualCenter);
        }
        else
        {
            m_view->centerOn(m_imageItem);
        }
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
        return;
    }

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

QSize ImageViewWidget::fitPresentationSize(const QSize& logicalImageSize) const
{
    if (!m_fitMode || !logicalImageSize.isValid())
    {
        return logicalImageSize;
    }

    const QSize viewportSize = m_view->viewport()->size();
    if (viewportSize.width() <= 0 || viewportSize.height() <= 0)
    {
        return logicalImageSize;
    }

    if (logicalImageSize.width() <= viewportSize.width()
        && logicalImageSize.height() <= viewportSize.height())
    {
        return logicalImageSize;
    }

    return logicalImageSize.scaled(viewportSize, Qt::KeepAspectRatio);
}

void ImageViewWidget::resetZoom()
{
    m_zoomFactor = 1.0;
    m_lastManualCenter = QPointF();
    setFitMode(false);
}

void ImageViewWidget::setZoomFactor(const qreal factor)
{
    const QPointF sceneCenter = m_view->mapToScene(m_view->viewport()->rect().center());

    m_zoomFactor = std::clamp(factor, kMinZoomFactor, kMaxZoomFactor);
    m_fitMode = false;
    m_actionFit->blockSignals(true);
    m_actionFit->setChecked(false);
    m_actionFit->blockSignals(false);

    if (m_image.isNull())
    {
        m_view->resetTransform();
        m_overlayScrollBars->sync();
        emit zoomChanged(0.0);
        return;
    }

    m_view->resetTransform();
    m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
    m_view->centerOn(sceneCenter);
    m_lastManualCenter = sceneCenter;
    m_overlayScrollBars->sync();
    emit zoomChanged(zoomPercent());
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
        m_overlayScrollBars->sync();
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
        const qreal displayWidth = static_cast<qreal>(m_logicalImageSize.width());
        const qreal displayHeight = static_cast<qreal>(m_logicalImageSize.height()) * m_pixelAspectRatio;

        const qreal scaleX = static_cast<qreal>(viewportSize.width()) / displayWidth;
        const qreal scaleY = static_cast<qreal>(viewportSize.height()) / displayHeight;
        const qreal fitScale = std::min(scaleX, scaleY);

        m_view->scale(fitScale, fitScale * m_pixelAspectRatio);
        m_view->centerOn(m_imageItem);
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
    }
    else
    {
        m_view->resetTransform();
        // Manual zoom factor is applied to horizontal axis, and vertical axis is adjusted by aspect ratio
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        m_view->centerOn(m_imageItem);
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
    }
}

void ImageViewWidget::updateSceneContent()
{
    if (m_image.isNull())
    {
        static_cast<ImageGraphicsItem*>(m_imageItem)->setImage(QImage(), QSize());
        m_lineProfileOverlay->setImageSize(QSize());
        m_scene->setSceneRect(QRectF());
        return;
    }

    auto* const imageItem = static_cast<ImageGraphicsItem*>(m_imageItem);
    imageItem->setImage(m_image, m_logicalImageSize);
    QRectF sceneRect = imageItem->boundingRect();
    sceneRect.adjust(0.0, 0.0, -kSceneEdgeEpsilon, -kSceneEdgeEpsilon);
    m_scene->setSceneRect(sceneRect);
    m_lineProfileOverlay->setImageSize(m_logicalImageSize);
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

    if (m_hoverRefreshTimer.isValid()
        && m_hoverRefreshTimer.elapsed() < kHoverUpdateIntervalMs)
    {
        return;
    }

    m_lastHoverX = x;
    m_lastHoverY = y;

    if (x < 0 || y < 0 || x >= m_logicalImageSize.width() || y >= m_logicalImageSize.height())
    {
        emit hoverInfoChanged(QString());
        m_hoverRefreshTimer.restart();
        return;
    }

    const int sampleX = std::min(
        hoverImage.width() - 1,
        static_cast<int>(static_cast<qint64>(x) * hoverImage.width() / m_logicalImageSize.width()));
    const int sampleY = std::min(
        hoverImage.height() - 1,
        static_cast<int>(static_cast<qint64>(y) * hoverImage.height() / m_logicalImageSize.height()));

    QString pixelText;
    if (m_hoverTextProvider)
    {
        pixelText = m_hoverTextProvider(QPoint(x, y));
    }
    else if (hoverImage.depth() == 16 && hoverImage.format() == QImage::Format_Grayscale16)
    {
        const auto* line = reinterpret_cast<const quint16*>(hoverImage.constScanLine(sampleY));
        const quint16 value = line[sampleX];
        pixelText = tr("X%1 Y%2 | Mono %3 (%4)")
            .arg(x)
            .arg(y)
            .arg(value)
            .arg(QString::number(value, 16).rightJustified(4, QLatin1Char('0')).toUpper());
    }
    else
    {
        const QColor color = hoverImage.pixelColor(sampleX, sampleY);
        if (hoverImage.isGrayscale())
        {
            pixelText = tr("X%1 Y%2 | Mono %3")
                .arg(x)
                .arg(y)
                .arg(color.value());
        }
        else
        {
            pixelText = tr("X%1 Y%2 | RGB %3 %4 %5")
                .arg(x)
                .arg(y)
                .arg(color.red())
                .arg(color.green())
                .arg(color.blue());
        }
    }

    emit hoverInfoChanged(pixelText);
    m_hoverRefreshTimer.restart();
}

void ImageViewWidget::updateHoverInfoAtCursor()
{
    if (m_hoverRefreshTimer.isValid()
        && m_hoverRefreshTimer.elapsed() < kHoverUpdateIntervalMs)
    {
        return;
    }

    if (m_view == nullptr || m_image.isNull())
    {
        updateHoverInfo(QPointF());
        return;
    }

    if (!m_mouseInsideViewport)
    {
        return;
    }

    updateHoverInfo(m_lastSceneMousePos);
}
