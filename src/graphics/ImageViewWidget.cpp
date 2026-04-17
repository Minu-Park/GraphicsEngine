#include "ImageViewWidget.h"

#include <QAction>
#include <QFrame>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QIcon>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QString>

#include <algorithm>
#include <functional>

namespace
{
constexpr qreal kMinZoomFactor = 0.05;
constexpr qreal kMaxZoomFactor = 64.0;
constexpr qreal kSceneEdgeEpsilon = 0.01;

class ImageGraphicsView final : public QGraphicsView
{
public:
    explicit ImageGraphicsView(QWidget* parent = nullptr)
        : QGraphicsView(parent)
    {
    }

    std::function<void()> onResized;
    std::function<void(const QPointF&)> onMouseMoved;
    std::function<void()> onMouseLeft;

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
    m_view->setScene(m_scene);
    m_view->setRenderHint(QPainter::Antialiasing, false);
    m_view->setRenderHint(QPainter::SmoothPixmapTransform, false);
    m_view->setOptimizationFlag(QGraphicsView::DontAdjustForAntialiasing, true);
    m_view->setAlignment(Qt::AlignLeft | Qt::AlignTop);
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
        updateHoverInfo(scenePosition);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseLeft = [this]()
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
        emit hoverInfoChanged(QString());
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
    // Fit mode and manual zoom both end up as a QGraphicsView transform update.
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
        const qreal scaleX = static_cast<qreal>(viewportSize.width()) / static_cast<qreal>(m_image.width());
        const qreal scaleY = static_cast<qreal>(viewportSize.height()) / static_cast<qreal>(m_image.height());
        const qreal fitScale = std::min(scaleX, scaleY);
        m_view->scale(fitScale, fitScale);
        m_view->centerOn(m_pixmapItem);
        emit zoomChanged(zoomPercent());
    }
    else
    {
        m_view->resetTransform();
        m_view->scale(m_zoomFactor, m_zoomFactor);
        m_view->centerOn(m_pixmapItem);
        emit zoomChanged(zoomPercent());
    }
}

void ImageViewWidget::updateSceneContent()
{
    if (m_image.isNull())
    {
        m_pixmapItem->setPixmap(QPixmap());
        m_scene->setSceneRect(QRectF());
        return;
    }

    m_pixmapItem->setPixmap(QPixmap::fromImage(m_image));
    QRectF sceneRect(m_pixmapItem->pixmap().rect());
    sceneRect.adjust(0.0, 0.0, -kSceneEdgeEpsilon, -kSceneEdgeEpsilon);
    m_scene->setSceneRect(sceneRect);
}

void ImageViewWidget::updateHoverInfo(const QPointF& scenePosition)
{
    // Hover text is derived after view transforms by converting scene-space
    // coordinates back into image pixel coordinates.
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
    if (hoverImage.depth() == 16 && hoverImage.format() == QImage::Format_Grayscale16)
    {
        const auto* line = reinterpret_cast<const quint16*>(hoverImage.constScanLine(y));
        const quint16 value = line[x];
        pixelText = tr("X %1  Y %2  Gray16 %3 (0x%4)")
            .arg(x)
            .arg(y)
            .arg(value)
            .arg(value, 4, 16, QLatin1Char('0')).toUpper();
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
