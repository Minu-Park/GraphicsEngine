#include "graphics/PresentationCompletion.h"
#include "ImageViewWidget.h"

#include "ImageOverlayScrollBarController.h"
#include "LineProfileOverlayController.h"

#include <QAction>
#include <QApplication>
#include <QColor>
#include <QContextMenuEvent>
#include <QCursor>
#include <QFrame>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPointer>
#include <QScopeGuard>
#include <QPainter>
#include <QPainterPath>
#include <QFontMetricsF>
#include <QStyleOptionGraphicsItem>
#include <QHideEvent>
#include <QResizeEvent>
#include <QScrollBar>
#include <QString>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <utility>

namespace
{
constexpr qreal kMinZoomFactor = Graphics2DViewportState::kMinimumZoomPercent / 100.0;
constexpr qreal kMaxZoomFactor = Graphics2DViewportState::kMaximumZoomPercent / 100.0;
constexpr qreal kZoomStep = 1.2;
constexpr qreal kSceneEdgeEpsilon = 0.01;
constexpr qint64 kHoverUpdateIntervalMs = 100;

[[nodiscard]] bool isDeclaredGrayscale(const QImage& image)
{
    if (image.isNull())
    {
        return false;
    }
    if (image.pixelFormat().colorModel() == QPixelFormat::Grayscale
        || image.format() == QImage::Format_Mono
        || image.format() == QImage::Format_MonoLSB)
    {
        return true;
    }
    if (image.format() != QImage::Format_Indexed8)
    {
        return false;
    }
    const QVector<QRgb> table = image.colorTable();
    return std::all_of(table.begin(), table.end(), [](const QRgb color)
    {
        return qRed(color) == qGreen(color) && qGreen(color) == qBlue(color);
    });
}

class ImageGraphicsView final : public QGraphicsView
{
public:
    explicit ImageGraphicsView(QWidget* parent = nullptr)
        : QGraphicsView(parent)
    {
    }

    std::function<void()> onResized;
    std::function<void(quint64)> onPainted;
    std::shared_ptr<graphics::PresentationPaintCounters> paintCounters;
    graphics::PaintRevision paintRevision;
    graphics::SourceContributionTracker contributionTracker;
    std::function<void(const QPointF&)> onMouseMoved;
    std::function<void(const QPointF&, Qt::MouseButton)> onMousePressed;
    std::function<void(const QPointF&, Qt::MouseButton)> onMouseDoubleClicked;
    std::function<void(Qt::MouseButton)> onMouseReleased;
    std::function<void()> onMouseLeft;
    std::function<void(const QPointF&, const QPoint&)> onContextMenu;
    std::function<bool(QKeyEvent*)> onKeyPressed;
    std::function<void(const QPointF&, int)> onCtrlWheel;
    std::function<bool()> usesDeferredPan;
    std::function<void(const QPointF&)> onDeferredPanRequested;
    std::function<void(const QPointF&)> onDeferredScrollRequested;

    void whenPainted(std::function<void()> completion)
    {
        if (completion)
        {
            m_presentationCompletions.push_back(std::move(completion));
            viewport()->update();
        }
    }

    std::deque<std::function<void()>> takePendingPresentationCompletions()
    {
        std::deque<std::function<void()>> pending = std::move(m_presentationCompletions);
        m_presentationCompletions.clear();
        return pending;
    }

protected:
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    bool event(QEvent* event) override
    {
        const bool handled = QGraphicsView::event(event);
        if (event->type() == QEvent::DevicePixelRatioChange && onResized)
            onResized();
        return handled;
    }
#endif

    void paintEvent(QPaintEvent* event) override
    {
        QElapsedTimer timer;
        if (onPainted) timer.start();
        contributionTracker.beginPaintOrRender();
        QGraphicsView::paintEvent(event);
        if (onPainted && timer.isValid()) onPainted(static_cast<quint64>(timer.nsecsElapsed() / 1000));
        const bool drewNewContent = paintRevision.consumePendingPaint();
        contributionTracker.completePaint(paintCounters.get(), drewNewContent);
        if (paintCounters)
        {
            paintCounters->notePaintCall();
            if (drewNewContent) paintCounters->notePaintedFrame();
        }
        auto completed = contributionTracker.takeCompleted();
        if (!completed.empty()) PresentationTargetDispatcher::instance().enqueue(std::move(completed));
        drainPresentationCompletions(m_presentationCompletions);
    }

    void hideEvent(QHideEvent* event) override
    {
        QGraphicsView::hideEvent(event);
        // A hidden view does not paint: complete pending waiters now, exactly as a waiter that
        // arrives while hidden completes at once (ImageViewWidget::whenPresented()).
        drainPresentationCompletions(m_presentationCompletions);
    }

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
        m_lastViewportPointerPosition = event->position().toPoint();
        if (m_deferredPanActive)
        {
            const QPointF viewDelta = event->position() - m_panStartPosition;
            const QTransform inverseTransform = transform().inverted();
            const QPointF sceneDelta = inverseTransform.map(viewDelta)
                - inverseTransform.map(QPointF());
            if (onDeferredPanRequested)
            {
                onDeferredPanRequested(m_panStartCenter - sceneDelta);
            }
            if (onMouseMoved)
            {
                onMouseMoved(mapToScene(event->position().toPoint()));
            }
            event->accept();
            return;
        }
        QGraphicsView::mouseMoveEvent(event);
        if (onMouseMoved)
        {
            onMouseMoved(mapToScene(event->position().toPoint()));
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        setFocus(Qt::MouseFocusReason);
        if (onMousePressed)
        {
            onMousePressed(mapToScene(event->position().toPoint()), event->button());
        }
        const bool startsViewportPan = event->button() == Qt::LeftButton && dragMode() == QGraphicsView::ScrollHandDrag;
        if (startsViewportPan && usesDeferredPan && usesDeferredPan())
        {
            m_deferredPanActive = true;
            m_panStartPosition = event->position();
            m_panStartCenter = mapToScene(viewport()->rect().center());
            viewport()->setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
        QGraphicsView::mousePressEvent(event);
        if (startsViewportPan)
        {
            viewport()->setCursor(Qt::ClosedHandCursor);
        }
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (onKeyPressed && onKeyPressed(event))
        {
            return;
        }
        QGraphicsView::keyPressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (m_deferredPanActive && event->button() == Qt::LeftButton)
        {
            m_deferredPanActive = false;
            if (onMouseReleased)
            {
                onMouseReleased(event->button());
            }
            event->accept();
            return;
        }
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
        if (!onMouseLeft || pointerRemainsInsideViewport())
        {
            return;
        }
        onMouseLeft();
    }

    /**
     * A live frame can make Qt deliver Leave while the pointer is still inside
     * the viewport: fit transforms and overlay children move under a stationary
     * cursor. That Leave must not clear the readout.
     */
    [[nodiscard]] bool pointerRemainsInsideViewport() const
    {
        if (viewport()->underMouse() || pointerOverViewportChild())
        {
            return true;
        }
        const QPoint local = viewport()->mapFromGlobal(QCursor::pos());
        return viewport()->rect().contains(local);
    }

    /** Reports whether a visible viewport child covers the last pointer position. */
    [[nodiscard]] bool pointerOverViewportChild() const
    {
        if (m_lastViewportPointerPosition.isNull())
        {
            return false;
        }
        const QPoint local = m_lastViewportPointerPosition;
        if (!viewport()->rect().contains(local))
        {
            return false;
        }
        const QList<QWidget*> children = viewport()->findChildren<QWidget*>(
            QString(), Qt::FindDirectChildrenOnly);
        return std::any_of(children.begin(), children.end(), [&local](const QWidget* child)
        {
            return child->isVisible() && child->geometry().contains(local);
        });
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
        if (usesDeferredPan && usesDeferredPan() && onDeferredScrollRequested)
        {
            QPointF viewDelta;
            if (!event->pixelDelta().isNull())
            {
                viewDelta = QPointF(-event->pixelDelta().x(), -event->pixelDelta().y());
            }
            else
            {
                const int scrollLines = QApplication::wheelScrollLines();
                const QPoint angleDelta = event->angleDelta();
                viewDelta = QPointF(
                    -static_cast<qreal>(angleDelta.x()) / 120.0
                        * scrollLines * horizontalScrollBar()->singleStep(),
                    -static_cast<qreal>(angleDelta.y()) / 120.0
                        * scrollLines * verticalScrollBar()->singleStep());
                if ((event->modifiers() & Qt::ShiftModifier)
                    && qFuzzyIsNull(viewDelta.x()))
                {
                    viewDelta.setX(viewDelta.y());
                    viewDelta.setY(0.0);
                }
            }

            const QTransform inverseTransform = transform().inverted();
            const QPointF sceneDelta = inverseTransform.map(viewDelta)
                - inverseTransform.map(QPointF());
            onDeferredScrollRequested(sceneDelta);
            event->accept();
            return;
        }
        QGraphicsView::wheelEvent(event);
    }

private:
    bool m_deferredPanActive = false;
    QPointF m_panStartPosition;
    QPointF m_panStartCenter;
    QPoint m_lastViewportPointerPosition;
    std::deque<std::function<void()>> m_presentationCompletions;
};

class ImageGraphicsItem final : public QGraphicsItem
{
public:
    ImageGraphicsItem() { setFlag(ItemUsesExtendedStyleOption); }
    ImageViewWidget::NativePixelValue pixelValue;
    void setImage(
        const QImage& image,
        const QSize& logicalImageSize,
        const QRect& logicalTileRect = QRect(),
        const QImage& previousTileImage = QImage(),
        const QRect& previousTileRect = QRect(),
        std::shared_ptr<const GraphicsRasterCoverageReport> coverage = {},
        std::shared_ptr<const GraphicsRasterCoverageReport> previousCoverage = {})
    {
        const QRectF nextBounds(QPointF(), logicalImageSize);
        if (nextBounds != m_bounds)
        {
            prepareGeometryChange();
            m_bounds = nextBounds;
        }

        m_image = image;
        m_previousImage = previousTileImage;
        m_coverage = std::move(coverage);
        m_previousCoverage = std::move(previousCoverage);
        m_previousTileRect = previousTileRect.isValid()
            ? QRectF(previousTileRect)
            : QRectF();
        m_tileRect = logicalTileRect.isValid()
            ? QRectF(logicalTileRect)
            : m_bounds;
        update();
    }

    [[nodiscard]] QRectF boundingRect() const override
    {
        return m_bounds;
    }

    void paint(
        QPainter* painter,
        const QStyleOptionGraphicsItem* option,
        QWidget*) override
    {
        if (!m_previousImage.isNull() && m_previousTileRect.isValid())
        {
            painter->save();
            QPainterPath previousArea;
            previousArea.addRect(m_previousTileRect);
            QPainterPath currentArea;
            currentArea.addRect(m_tileRect);
            painter->setClipPath(previousArea.subtracted(currentArea), Qt::IntersectClip);
            painter->drawImage(m_previousTileRect, m_previousImage);
            paintRasterCoverage(painter, option->exposedRect.intersected(m_previousTileRect),
                                m_previousCoverage);
            painter->restore();
        }
        if (!m_image.isNull() && m_tileRect.isValid())
        {
            painter->drawImage(m_tileRect, m_image);
            paintRasterCoverage(painter, option->exposedRect.intersected(m_tileRect), m_coverage);
            paintPixelOverlay(painter, option->exposedRect);
        }
    }

private:
    /** Coverage is a view-only source-coordinate overlay. A missing report or
     * an explicit complete report draws nothing. Unreported cells of a region
     * report are Unknown. Rectangular paths scale with the source grid without
     * constructing a source-sized mask or changing either displayed QImage.
     */
    static void paintRasterCoverage(QPainter* painter, const QRectF& visible,
        const std::shared_ptr<const GraphicsRasterCoverageReport>& coverage)
    {
        if (!coverage || visible.isEmpty()) return;
        const auto* regions = std::get_if<std::vector<GraphicsRasterCoverageRegion>>(&coverage->coverage);
        if (!regions) return;

        QPainterPath classified;
        QPainterPath unavailable;
        for (const auto& region : *regions)
        {
            const QRectF area = QRectF(qreal(region.column), qreal(region.row),
                qreal(region.width), qreal(region.height)).intersected(visible);
            if (area.isEmpty()) continue;
            if (region.state == GraphicsRasterSampleCoverage::Measured)
                classified.addRect(area);
            else if (region.state == GraphicsRasterSampleCoverage::Unavailable)
            {
                classified.addRect(area);
                unavailable.addRect(area);
            }
        }
        QPainterPath whole;
        whole.addRect(visible);
        const QPainterPath unknown = classified.isEmpty() ? whole : whole.subtracted(classified);

        painter->save();
        painter->setClipRect(visible, Qt::IntersectClip);
        painter->setRenderHint(QPainter::Antialiasing, false);
        if (!unknown.isEmpty())
        {
            painter->fillPath(unknown, QColor(0, 0, 0, 40));
            painter->fillPath(unknown, QBrush(QColor(235, 235, 235, 185), Qt::Dense6Pattern));
        }
        if (!unavailable.isEmpty())
        {
            painter->fillPath(unavailable, QColor(0, 0, 0, 40));
            painter->fillPath(unavailable, QBrush(QColor(240, 150, 64, 205), Qt::BDiagPattern));
        }
        painter->restore();
    }

    /** Paints only exposed source cells, below scene-owned measurement overlays. */
    void paintPixelOverlay(QPainter* painter, const QRectF& exposed)
    {
        const QTransform transform = painter->worldTransform();
        const qreal cellWidth = QLineF(transform.map(QPointF()), transform.map(QPointF(1, 0))).length();
        const qreal cellHeight = QLineF(transform.map(QPointF()), transform.map(QPointF(0, 1))).length();
        if (std::min(cellWidth, cellHeight) < 8.0) return;
        const QRectF visible = exposed.intersected(m_bounds).intersected(m_tileRect);
        if (visible.isEmpty()) return;
        const int left = std::max(0, static_cast<int>(std::floor(visible.left())));
        const int top = std::max(0, static_cast<int>(std::floor(visible.top())));
        const int right = std::min(static_cast<int>(m_bounds.width()), static_cast<int>(std::ceil(visible.right())));
        const int bottom = std::min(static_cast<int>(m_bounds.height()), static_cast<int>(std::ceil(visible.bottom())));
        painter->save();
        painter->setClipRect(visible, Qt::IntersectClip);
        painter->setRenderHint(QPainter::Antialiasing, false);
        QPen grid(QColor(128, 128, 128, 160));
        grid.setWidth(0);
        painter->setPen(grid);
        for (int x = left; x <= right; ++x) painter->drawLine(QPointF(x, top), QPointF(x, bottom));
        for (int y = top; y <= bottom; ++y) painter->drawLine(QPointF(left, y), QPointF(right, y));
        if (std::min(cellWidth, cellHeight) >= ImageViewWidget::kPixelLabelMinimumCellPixels && pixelValue) {
            painter->resetTransform();
            const QFontMetricsF metrics(painter->font());
            std::optional<GraphicsImageReader> reader;
            for (int y = top; y < bottom; ++y) for (int x = left; x < right; ++x) {
                const QString text = pixelValue(QPoint(x, y), reader);
                if (text.isEmpty()) continue;
                const auto lines = text.split(QLatin1Char('\n'));
                qreal width = 0;
                for (const auto& line : lines) width = std::max(width, metrics.horizontalAdvance(line));
                const QRectF cell = transform.mapRect(QRectF(x, y, 1, 1));
                if (width + 6 > cell.width() || metrics.height() * lines.size() + 4 > cell.height()) continue;
                const int sampleX = std::clamp(static_cast<int>((x + 0.5 - m_tileRect.left()) * m_image.width() / m_tileRect.width()), 0, m_image.width() - 1);
                const int sampleY = std::clamp(static_cast<int>((y + 0.5 - m_tileRect.top()) * m_image.height() / m_tileRect.height()), 0, m_image.height() - 1);
                const QColor color = m_image.pixelColor(sampleX, sampleY);
                // The image view paints on white; contrast uses the displayed alpha composite.
                const int sourceLuminance = 299 * color.red() + 587 * color.green() + 114 * color.blue();
                const int luminance = (sourceLuminance * color.alpha() + 255000 * (255 - color.alpha())) / 255;
                painter->setPen(luminance >= 128000 ? Qt::black : Qt::white);
                painter->drawText(cell, Qt::AlignCenter, text);
            }
        }
        painter->restore();
    }
    QImage m_image;
    QImage m_previousImage;
    std::shared_ptr<const GraphicsRasterCoverageReport> m_coverage;
    std::shared_ptr<const GraphicsRasterCoverageReport> m_previousCoverage;
    QRectF m_bounds;
    QRectF m_tileRect;
    QRectF m_previousTileRect;
};
}

ImageViewWidget::ImageViewWidget(QWidget* parent)
    : QWidget(parent)
    , m_view(new ImageGraphicsView(this))
    , m_scene(new QGraphicsScene(this))
    , m_imageItem(new ImageGraphicsItem())
    , m_overlayScrollBars(new ImageOverlayScrollBarController(m_view, this))
    , m_lineProfileOverlay(new LineProfileOverlayController(m_scene, m_view, this, this))
    , m_actionZoomIn(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/zoomIn-48.png")),
                                 tr("Zoom In"),
                                 this))
    , m_actionZoomOut(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/zoomOut-48.png")),
                                  tr("Zoom Out"),
                                  this))
    , m_actionOriginal(new QAction(QIcon(QStringLiteral(":/DesignSystem/icon/original-size-48.png")),
                                   tr("Original"),
                                   this))
    , m_actionFit(new QAction(tr("Fit"), this))
{
    auto* layout = new QHBoxLayout(this);
    // Transparent single-view wrapper, not a themed composition: the viewport
    // must span the widget so zoom, labels and hit tests are theme-independent.
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_view);

    m_scene->addItem(m_imageItem);
    static_cast<ImageGraphicsItem*>(m_imageItem)->pixelValue = [this](const QPoint& pixel, std::optional<GraphicsImageReader>& reader) {
        if (m_nativePixelValue) return m_nativePixelValue(pixel, reader);
        if (m_pixelValueProvider) return m_pixelValueProvider(pixel);
        if (m_hoverTextProvider) return QString();
        const QImage& source = m_hoverSourceImage.isNull() ? m_image : m_hoverSourceImage;
        if (!source.rect().contains(pixel) || source.size() != m_logicalImageSize) return QString();
        if (source.format() == QImage::Format_Grayscale16) {
            const auto* row = reinterpret_cast<const quint16*>(source.constScanLine(pixel.y()));
            return QString::number(row[pixel.x()]);
        }
        const QColor color = source.pixelColor(pixel);
        if (m_hoverSourceIsGrayscale) return QString::number(color.value());
        return QStringLiteral("R %1\nG %2\nB %3").arg(color.red()).arg(color.green()).arg(color.blue());
    };

    m_lineProfileOverlay->setAnalysisRequestCallback([this](AnalysisRequest request)
    {
        emit analysisRequestCreated(std::move(request));
    });
    m_lineProfileOverlay->setClearResultsCallback([this]()
    {
        emit analysisResultsClearRequested();
    });
    m_lineProfileOverlay->setRegionRemovedCallback([this](const std::uint64_t regionId)
    {
        emit lineProfileRemoved(regionId);
        emit analysisRegionRemoved(regionId);
    });
    m_lineProfileOverlay->setRegionChangedCallback([this](AnalysisRegion region)
    {
        emit analysisRegionChanged(std::move(region));
    });

    m_view->setScene(m_scene);
    m_view->setRenderHint(QPainter::Antialiasing, false);
    m_view->setRenderHint(QPainter::SmoothPixmapTransform, false);
    // Cosmetic overlay strokes need Qt's default dirty-region padding while moving.
    m_view->setOptimizationFlag(QGraphicsView::DontAdjustForAntialiasing, false);
    m_view->setViewportUpdateMode(QGraphicsView::MinimalViewportUpdate);
    m_view->setAlignment(Qt::AlignCenter);
    m_view->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    m_view->setResizeAnchor(QGraphicsView::AnchorViewCenter);
    m_view->setDragMode(QGraphicsView::ScrollHandDrag);
    m_view->setFocusPolicy(Qt::StrongFocus);
    m_view->viewport()->setCursor(Qt::CrossCursor);
    m_view->setBackgroundBrush(Qt::white);
    m_view->setFrameShape(QFrame::NoFrame);
    m_view->setMouseTracking(true);
    m_view->viewport()->setMouseTracking(true);

    // Manual zoom uses outward corners; active Fit uses inward corners.
    QIcon fitIcon;
    fitIcon.addFile(QStringLiteral(":/DesignSystem/icon/fit-on-48.png"), QSize(), QIcon::Normal, QIcon::Off);
    fitIcon.addFile(QStringLiteral(":/DesignSystem/icon/fit-off-48.png"), QSize(), QIcon::Normal, QIcon::On);
    m_actionFit->setIcon(fitIcon);
    m_actionFit->setCheckable(true);
    m_actionFit->setChecked(true);

    connect(m_actionZoomIn, &QAction::triggered, this, [this]()
    {
        if (const auto factor = steppedZoomFactor(true)) setZoomFactor(*factor);
    });
    connect(m_actionZoomOut, &QAction::triggered, this, [this]()
    {
        if (const auto factor = steppedZoomFactor(false)) setZoomFactor(*factor);
    });
    connect(m_actionOriginal, &QAction::triggered, this, [this]()
    {
        resetZoom();
    });
    connect(m_actionFit, &QAction::toggled, this, [this](const bool enabled)
    {
        setFitMode(enabled);
    });
    m_hoverUpdateTimer.setSingleShot(true);
    connect(&m_hoverUpdateTimer, &QTimer::timeout, this, [this]()
    {
        if (m_mouseInsideViewport)
        {
            updateHoverInfo(m_lastSceneMousePos);
        }
    });

    static_cast<ImageGraphicsView*>(m_view)->onPainted = [this](const quint64 us)
    {
        if (m_paintTimingEnabled) m_paintTiming.add(us);
    };
    static_cast<ImageGraphicsView*>(m_view)->onResized = [this]()
    {
        if (m_fitMode)
        {
            applyViewTransform();
        }
        m_overlayScrollBars->sync();
        emit viewportGeometryChanged();
        notifyTileViewportChanged();
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseMoved = [this](const QPointF& scenePosition)
    {
        if (!m_mouseInsideViewport)
        {
            m_overlayScrollBars->notifyViewportEntered();
        }
        m_lastSceneMousePos = scenePosition;
        m_mouseInsideViewport = true;
        const Qt::KeyboardModifiers modifiers = QApplication::keyboardModifiers();
        m_lineProfileOverlay->updatePreview(scenePosition, modifiers);
        updateHoverInfo(scenePosition);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMousePressed = [this](const QPointF& scenePosition, const Qt::MouseButton button)
    {
        m_lineProfileOverlay->handleSceneClick(scenePosition,
                                                button,
                                                QApplication::keyboardModifiers());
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
        m_lineProfileOverlay->clearHover();
        m_overlayScrollBars->notifyViewportLeft();
        m_mouseInsideViewport = false;
        m_hoverUpdateTimer.stop();
        m_lastSceneMousePos = QPointF();
        m_lastHoverX = -1;
        m_lastHoverY = -1;
        emit hoverInfoChanged(QString());
    };
    static_cast<ImageGraphicsView*>(m_view)->onContextMenu = [this](const QPointF& scenePosition, const QPoint& globalPosition)
    {
        m_lineProfileOverlay->showContextMenu(scenePosition, globalPosition);
    };
    static_cast<ImageGraphicsView*>(m_view)->onKeyPressed = [this](QKeyEvent* event)
    {
        return m_lineProfileOverlay->handleKeyPress(event);
    };
    static_cast<ImageGraphicsView*>(m_view)->onCtrlWheel = [this](const QPointF& scenePos, const int angleDelta)
    {
        if (!m_hasContent)
        {
            return;
        }

        const auto newZoom = steppedZoomFactor(angleDelta > 0);
        if (!newZoom)
        {
            return;
        }

        m_zoomFactor = *newZoom;
        m_fitMode = false;
        m_actionFit->blockSignals(true);
        m_actionFit->setChecked(false);
        m_actionFit->blockSignals(false);

        const QPoint viewportPos = m_view->mapFromScene(scenePos);
        m_view->resetTransform();
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        const QPointF newScenePos = m_view->mapToScene(viewportPos);
        m_view->translate((newScenePos.x() - scenePos.x()), (newScenePos.y() - scenePos.y()));

        m_lineProfileOverlay->syncViewportTransform();
        m_lastManualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
        notifyTileViewportChanged();
    };
    static_cast<ImageGraphicsView*>(m_view)->usesDeferredPan = [this]()
    {
        return m_tiledContent && !m_fitMode && m_hasContent;
    };
    static_cast<ImageGraphicsView*>(m_view)->onDeferredPanRequested = [this](const QPointF& center)
    {
        requestDeferredPan(center);
    };
    static_cast<ImageGraphicsView*>(m_view)->onDeferredScrollRequested = [this](const QPointF& delta)
    {
        requestDeferredPanDelta(delta);
    };
    m_overlayScrollBars->setScrollRequestHandler(
        [this](const Qt::Orientation orientation, const int value)
        {
            if (!m_tiledContent || m_fitMode || !m_hasContent)
            {
                return false;
            }
            requestDeferredScrollBarValue(orientation, value);
            return true;
        });

    connect(m_view->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this](int)
    {
        if (m_applyingCommittedScrollBarValues)
        {
            return;
        }
        if (!m_fitMode && m_hasContent)
        {
            m_lastManualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
        }
        notifyTileViewportChanged();
    });
    connect(m_view->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int)
    {
        if (m_applyingCommittedScrollBarValues)
        {
            return;
        }
        if (!m_fitMode && m_hasContent)
        {
            m_lastManualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
        }
        notifyTileViewportChanged();
    });
}

void ImageViewWidget::setImage(
    const QImage& image, QSize logicalImageSize, const std::uint64_t conversionRevision)
{
    setImageWithRasterCoverage(image, logicalImageSize, conversionRevision, {});
}

void ImageViewWidget::setImageWithRasterCoverage(
    const QImage& image, QSize logicalImageSize, const std::uint64_t conversionRevision,
    std::shared_ptr<const GraphicsRasterCoverageReport> coverage)
{
    const QPointer<ImageViewWidget> self(this);
    const auto flush = qScopeGuard([self] { if (self) self->flushTargetObservations(); });
    if (!logicalImageSize.isValid())
    {
        logicalImageSize = image.size();
    }

    const bool geometryChanged = m_logicalImageSize != logicalImageSize;
    const bool fitUnchanged = m_fitMode
        && !geometryChanged
        && m_fitViewportSize.isValid()
        && m_view != nullptr
        && m_fitViewportSize == m_view->viewport()->size();

    m_image = image;
    m_previousTileImage = QImage();
    m_rasterCoverage = image.isNull() ? nullptr : std::move(coverage);
    m_previousRasterCoverage.reset();
    m_logicalTileRect = image.isNull() ? QRect() : QRect(QPoint(), logicalImageSize);
    m_previousLogicalTileRect = QRect();
    m_logicalImageSize = logicalImageSize;
    m_hasContent = !image.isNull();
    m_tiledContent = false;
    m_pendingTiledImageSize.reset();
    const auto pendingCenter = std::exchange(m_pendingTileCenter, std::nullopt);
    m_pendingScrollBarValues.reset();
    if (geometryChanged)
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
    }
    updateSceneContent();
    auto* view = static_cast<ImageGraphicsView*>(m_view);
    if (!image.isNull())
    {
        view->contributionTracker.installRevision(conversionRevision, view->paintCounters.get());
        view->paintRevision.noteContentChanged();
    }
    else
    {
        view->contributionTracker.clearPending(
            view->paintCounters.get(),
            graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
    }

    // Reapplying the view transform for every identical live frame makes Qt
    // deliver Leave under a stationary pointer and clears the readout. Manual
    // zoom also drifts if center/transform are rebuilt each frame.
    if (fitUnchanged || (!m_fitMode && !geometryChanged))
    {
        if (!m_fitMode && m_hasContent && pendingCenter)
            centerManualViewport(*pendingCenter);
        updateHoverInfoAtCursor();
        return;
    }

    applyViewTransform();
    updateHoverInfoAtCursor();
}

void ImageViewWidget::hideEvent(QHideEvent* event)
{
    m_lineProfileOverlay->dismissContextMenu();
    QWidget::hideEvent(event);
}

void ImageViewWidget::releaseDisplayBuffers()
{
    if (m_fitMode == false && m_hasContent && m_view != nullptr)
    {
        m_lastManualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
    }
    m_image = QImage();
    m_previousTileImage = QImage();
    m_rasterCoverage.reset();
    m_previousRasterCoverage.reset();
    m_hoverSourceImage = QImage();
    m_logicalTileRect = QRect();
    m_previousLogicalTileRect = QRect();
    m_lastHoverX = -1;
    m_lastHoverY = -1;
    if (m_imageItem != nullptr)
    {
        static_cast<ImageGraphicsItem*>(m_imageItem)->setImage(QImage(), m_logicalImageSize, QRect());
    }
    if (m_view != nullptr && m_view->viewport() != nullptr)
    {
        m_view->viewport()->update();
    }
}

void ImageViewWidget::setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters)
{
    auto* view = static_cast<ImageGraphicsView*>(m_view);
    if (counters != nullptr)
    {
        view->contributionTracker.reserveSlots(counters->slotCount());
    }
    view->paintCounters = std::move(counters);
}

ImageViewWidget::~ImageViewWidget()
{
    cancelTargetObservations();
}

void ImageViewWidget::flushTargetObservations()
{
    auto* view = static_cast<ImageGraphicsView*>(m_view);
    auto completed = view->contributionTracker.takeCompleted();
    if (!completed.empty()) PresentationTargetDispatcher::instance().enqueue(std::move(completed));
}

void ImageViewWidget::observeTarget(std::uint64_t revision, graphics::SourceContributionTracker::TargetObserver observer)
{
    if (!observer) return;
    auto* view = static_cast<ImageGraphicsView*>(m_view);
    auto node = PresentationTargetDispatcher::instance().makeObserver(revision, std::move(observer));
    view->contributionTracker.observe(std::move(node), !isVisible() || !view->isVisible());
    flushTargetObservations();
}

void ImageViewWidget::cancelTargetObservations()
{
    auto* view = static_cast<ImageGraphicsView*>(m_view);
    view->contributionTracker.cancelObservations();
    flushTargetObservations();
}

void ImageViewWidget::reserveContributionSlots(const std::size_t slotCount)
{
    static_cast<ImageGraphicsView*>(m_view)->contributionTracker.reserveSlots(slotCount);
}

std::uint64_t ImageViewWidget::allocateConversionRevision() noexcept
{
    return static_cast<ImageGraphicsView*>(m_view)->contributionTracker.allocateRevision();
}

void ImageViewWidget::submitConversion(const std::uint64_t revision, const std::size_t slotIndex)
{
    auto* view = static_cast<ImageGraphicsView*>(m_view);
    view->contributionTracker.submitConversion(revision, slotIndex, view->paintCounters.get());
}

void ImageViewWidget::submitConversion(
    const std::uint64_t revision, const std::size_t* slotIndices, const std::size_t count)
{
    auto* view = static_cast<ImageGraphicsView*>(m_view);
    view->contributionTracker.submitConversion(revision, slotIndices, count, view->paintCounters.get());
}

void ImageViewWidget::discardConversion(
    const std::uint64_t revision,
    const graphics::PresentationPaintCounters::ContributionOutcome outcome)
{
    auto* view = static_cast<ImageGraphicsView*>(m_view);
    view->contributionTracker.discardSubmitted(revision, view->paintCounters.get(), outcome);
    flushTargetObservations();
}

void ImageViewWidget::whenPresented(std::function<void()> completion)
{
    if (!completion)
    {
        return;
    }
    if (!m_hasContent || m_view == nullptr || !isVisible() || !m_view->isVisible())
    {
        completion();
        return;
    }

    static_cast<ImageGraphicsView*>(m_view)->whenPainted(std::move(completion));
}

std::deque<std::function<void()>> ImageViewWidget::takePendingPresentationCompletions()
{
    if (m_view == nullptr)
    {
        return {};
    }
    return static_cast<ImageGraphicsView*>(m_view)->takePendingPresentationCompletions();
}

void ImageViewWidget::beginTiledContent(const QSize logicalImageSize)
{
    const bool geometryChanged = m_logicalImageSize != logicalImageSize;
    if (geometryChanged && m_hasContent && !m_image.isNull())
    {
        m_pendingTiledImageSize = logicalImageSize;
        m_pendingTileCenter.reset();
        m_pendingScrollBarValues.reset();
        m_tiledContent = true;
        notifyTileViewportChanged();
        return;
    }
    m_pendingTiledImageSize.reset();
    m_previousTileImage = QImage();
    m_previousRasterCoverage.reset();
    if (m_image.isNull()) m_logicalTileRect = QRect();
    m_previousLogicalTileRect = QRect();
    m_pendingScrollBarValues.reset();
    m_logicalImageSize = logicalImageSize;
    m_hasContent = logicalImageSize.isValid();
    m_tiledContent = m_hasContent;
    if (geometryChanged)
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
    }
    updateSceneContent();
    if (geometryChanged || m_fitMode)
    {
        applyViewTransform();
    }
    notifyTileViewportChanged();
}

bool ImageViewWidget::setTileImage(
    const QImage& image, const QRect& logicalTileRect, const std::uint64_t conversionRevision)
{
    return setTileImageWithRasterCoverage(image, logicalTileRect, conversionRevision, {});
}

bool ImageViewWidget::setTileImageWithRasterCoverage(
    const QImage& image, const QRect& logicalTileRect, const std::uint64_t conversionRevision,
    std::shared_ptr<const GraphicsRasterCoverageReport> coverage)
{
    const QPointer<ImageViewWidget> self(this);
    const auto flush = qScopeGuard([self] { if (self) self->flushTargetObservations(); });
    if (!m_tiledContent || !m_hasContent)
    {
        return false;
    }

    const QRect acceptedRect = logicalTileRect.intersected(
        QRect(QPoint(), m_pendingTiledImageSize.value_or(m_logicalImageSize)));
    if (!tileCoversViewport(acceptedRect, visibleLogicalRect()))
    {
        return false;
    }

    // Changing the tile before moving the scene center can expose the new
    // tile's uncovered area for one paint. Suppress viewport paints until both
    // states describe the same presentation.
    m_view->viewport()->setUpdatesEnabled(false);
    const bool geometryChanged = m_pendingTiledImageSize.has_value();
    if (geometryChanged)
    {
        m_logicalImageSize = *m_pendingTiledImageSize;
        m_pendingTiledImageSize.reset();
        m_previousTileImage = QImage();
        m_previousRasterCoverage.reset();
        m_previousLogicalTileRect = QRect();
        m_lastHoverX = -1;
        m_lastHoverY = -1;
    }
    else if (!m_image.isNull() && m_logicalTileRect != acceptedRect)
    {
        m_previousTileImage = m_image;
        m_previousRasterCoverage = m_rasterCoverage;
        m_previousLogicalTileRect = m_logicalTileRect;
    }
    m_image = image;
    m_rasterCoverage = image.isNull() ? nullptr : std::move(coverage);
    m_logicalTileRect = acceptedRect;
    updateSceneContent();
    // A viewport tile is installed for each new revision and also after a pan or zoom, so an
    // interactive viewport change counts as new content; benchmark runs do not interact.
    if (!image.isNull())
    {
        auto* view = static_cast<ImageGraphicsView*>(m_view);
        view->contributionTracker.installRevision(conversionRevision, view->paintCounters.get());
        view->paintRevision.noteContentChanged();
    }
    if (geometryChanged) applyViewTransform();
    if (m_pendingTileCenter.has_value())
    {
        const QPointF center = *m_pendingTileCenter;
        const std::optional<QPoint> scrollBarValues = m_pendingScrollBarValues;
        m_pendingTileCenter.reset();
        m_pendingScrollBarValues.reset();
        if (scrollBarValues.has_value())
        {
            m_applyingCommittedScrollBarValues = true;
            m_view->centerOn(center);
            m_view->horizontalScrollBar()->setValue(scrollBarValues->x());
            m_view->verticalScrollBar()->setValue(scrollBarValues->y());
            m_applyingCommittedScrollBarValues = false;
            m_lastManualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
            m_overlayScrollBars->sync();
            notifyTileViewportChanged();
        }
        else
        {
            centerManualViewport(center);
        }
    }
    m_view->viewport()->setUpdatesEnabled(true);
    m_view->viewport()->update();
    updateHoverInfoAtCursor();
    return true;
}

void ImageViewWidget::setHoverSourceImage(const QImage& image)
{
    m_hoverSourceImage = image;
    m_hoverSourceIsGrayscale = isDeclaredGrayscale(image);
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

void ImageViewWidget::setPixelValueProvider(std::function<QString(const QPoint&)> provider)
{
    m_nativePixelValue = {};
    m_pixelValueProvider = std::move(provider);
    m_imageItem->update();
}

void ImageViewWidget::setNativePixelValueProvider(NativePixelValue provider)
{
    m_pixelValueProvider = {};
    m_nativePixelValue = std::move(provider);
    m_imageItem->update();
}

void ImageViewWidget::setAnalysisAvailabilityCallback(std::function<bool()> callback)
{
    m_lineProfileOverlay->setAnalysisAvailabilityCallback(std::move(callback));
}

void ImageViewWidget::setLineProfileLineFromExternal(const std::uint64_t lineProfileId, const QLine& line)
{
    if (!m_hasContent)
    {
        return;
    }

    m_lineProfileOverlay->setLineFromExternal(lineProfileId, line);
}

void ImageViewWidget::setActiveAnalysisRegion(const std::uint64_t regionId)
{
    m_lineProfileOverlay->setActiveRegion(regionId);
}
QVector<RoiRecord> ImageViewWidget::analysisRegions()
{
    return m_lineProfileOverlay->regions();
}
std::optional<RoiRecord> ImageViewWidget::activeAnalysisRegion()
{
    return m_lineProfileOverlay->activeRegion();
}
RoiResult ImageViewWidget::createAnalysisRegion(const AnalysisRegion& geometry)
{
    return m_lineProfileOverlay->createRegion(geometry);
}
RoiResult ImageViewWidget::updateAnalysisRegion(const QString& id, const AnalysisRegion& geometry, std::optional<quint64> revision)
{
    return m_lineProfileOverlay->updateRegion(id, geometry, revision);
}
RoiResult ImageViewWidget::renameAnalysisRegion(const QString& id, const QString& name, std::optional<quint64> revision)
{
    return m_lineProfileOverlay->renameRegion(id, name, revision);
}
RoiResult ImageViewWidget::removeAnalysisRegion(const QString& id, std::optional<quint64> revision)
{
    return m_lineProfileOverlay->removeRegion(id, revision);
}

QVector<AnalysisRegion> ImageViewWidget::analysisRegionGeometry() const
{
    return m_lineProfileOverlay->regionGeometry();
}

void ImageViewWidget::setPixelAspectRatio(const qreal ratio)
{
    if (!std::isfinite(ratio) || qFuzzyCompare(m_pixelAspectRatio, ratio) || ratio <= 0.0)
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
    if (m_fitMode && !enabled && m_hasContent)
    {
        // resetTransform() updates scroll bars. Preserve the manual center before
        // those updates can overwrite it through the scrollbar callbacks.
        const std::optional<QPointF> restoreCenter = m_lastManualCenter;
        m_fitMode = false;
        m_actionFit->blockSignals(true);
        m_actionFit->setChecked(false);
        m_actionFit->blockSignals(false);

        m_view->resetTransform();
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        if (restoreCenter.has_value())
        {
            m_view->centerOn(*restoreCenter);
        }
        else
        {
            m_view->centerOn(m_imageItem);
        }
        m_lineProfileOverlay->syncViewportTransform();
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
        notifyTileViewportChanged();
        return;
    }

    if (!m_fitMode && enabled && m_hasContent)
    {
        m_lastManualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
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

QRect ImageViewWidget::visibleLogicalRect() const
{
    if (!m_hasContent || m_logicalImageSize.isEmpty())
    {
        return {};
    }

    if (m_pendingTiledImageSize)
    {
        const QSize size = *m_pendingTiledImageSize;
        const QRectF viewport = m_view->viewportTransform().inverted()
            .mapRect(QRectF(m_view->viewport()->rect()));
        QRectF target(QPointF(), viewport.size());
        target.moveCenter(QPointF(size.width() / 2.0, size.height() / 2.0));
        return target.toAlignedRect().intersected(QRect(QPoint(), size));
    }

    if (m_pendingTileCenter.has_value())
    {
        return logicalViewportRectAtCenter(*m_pendingTileCenter);
    }

    return logicalViewportRectAtCenter(
        m_view->mapToScene(m_view->viewport()->rect().center()));
}

ImageViewWidget::ManualViewport ImageViewWidget::prospectiveManualViewport(const QSize sourceSize) const
{
    ManualViewport result;
    if (m_fitMode || sourceSize.isEmpty())
        return result;

    result.viewportSize = m_view->viewport()->size();
    result.zoom = m_zoomFactor;
    result.devicePixelRatio = m_view->viewport()->devicePixelRatioF();
    const qreal scaleY = m_zoomFactor * m_pixelAspectRatio;
    if (m_hasContent && sourceSize == m_logicalImageSize)
    {
        result.sourceRect = logicalViewportRectAtCenter(
            m_pendingTileCenter.value_or(viewportCenter()));
    }
    else
    {
        QRectF visible(0.0, 0.0, result.viewportSize.width() / m_zoomFactor,
                       result.viewportSize.height() / scaleY);
        visible.moveCenter(QPointF(sourceSize.width() / 2.0, sourceSize.height() / 2.0));
        result.sourceRect = visible.toAlignedRect().intersected(QRect(QPoint(), sourceSize));
    }
    if (result.sourceRect.isValid())
    {
        result.presentationSize = QSize(
            qRound(std::min(qreal(sourceSize.width()),
                result.sourceRect.width() * m_zoomFactor * result.devicePixelRatio)),
            qRound(std::min(qreal(sourceSize.height()),
                result.sourceRect.height() * scaleY * result.devicePixelRatio)));
    }
    return result;
}

QRect ImageViewWidget::logicalViewportRectAtCenter(const QPointF& center) const
{
    if (!m_hasContent || m_logicalImageSize.isEmpty())
    {
        return {};
    }

    // Map the full viewport extent before rounding outward. Rebuilding a rect
    // from an integer center loses partially exposed cells, and mapping QRect's
    // inclusive corner coordinates omits the last viewport pixel's extent.
    const QRectF viewportRect(m_view->viewport()->rect());
    QRectF visible = m_view->viewportTransform().inverted().mapRect(viewportRect);
    const QPointF currentCenter = m_view->mapToScene(m_view->viewport()->rect().center());
    visible.translate(center - currentCenter);
    if (center != currentCenter)
    {
        // Deferred pans can overshoot an image edge. Request the edge viewport
        // that centerOn() will reach, rather than an empty off-image tile.
        visible.moveLeft(std::clamp(visible.left(), 0.0,
            std::max(0.0, m_logicalImageSize.width() - visible.width())));
        visible.moveTop(std::clamp(visible.top(), 0.0,
            std::max(0.0, m_logicalImageSize.height() - visible.height())));
    }
    return visible.toAlignedRect().intersected(QRect(QPoint(), m_logicalImageSize));
}

void ImageViewWidget::requestDeferredPan(
    const QPointF& center,
    std::optional<QPoint> scrollBarValues)
{
    if (!m_tiledContent || m_fitMode || !m_hasContent)
    {
        return;
    }

    const QRect targetRect = logicalViewportRectAtCenter(center);
    if (!targetRect.isValid())
    {
        return;
    }

    // Keep the requested center in scene coordinates. Replacing it with the
    // integer tile-rectangle center subtly shifts the untouched axis on every
    // one-axis scrollbar request (for example, horizontal scrolling drifting
    // the vertical position).
    m_pendingTileCenter = center;
    m_pendingScrollBarValues = std::move(scrollBarValues);
    notifyTileViewportChanged(true);
}

void ImageViewWidget::requestDeferredPanDelta(const QPointF& delta)
{
    const QPointF baseCenter = m_pendingTileCenter.value_or(
        m_view->mapToScene(m_view->viewport()->rect().center()));
    requestDeferredPan(baseCenter + delta);
}

void ImageViewWidget::requestDeferredScrollBarValue(
    const Qt::Orientation orientation,
    const int value)
{
    QScrollBar* const scrollBar = orientation == Qt::Horizontal
        ? m_view->horizontalScrollBar()
        : m_view->verticalScrollBar();
    const int valueDelta = value - scrollBar->value();
    const QPointF viewDelta = orientation == Qt::Horizontal
        ? QPointF(valueDelta, 0.0)
        : QPointF(0.0, valueDelta);
    const QTransform inverseTransform = m_view->transform().inverted();
    const QPointF sceneDelta = inverseTransform.map(viewDelta)
        - inverseTransform.map(QPointF());
    const QPointF actualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
    QPointF targetCenter = m_pendingTileCenter.value_or(actualCenter);
    const QPointF absoluteAxisCenter = actualCenter + sceneDelta;
    if (orientation == Qt::Horizontal)
    {
        targetCenter.setX(absoluteAxisCenter.x());
    }
    else
    {
        targetCenter.setY(absoluteAxisCenter.y());
    }
    const QPoint targetScrollBarValues(
        orientation == Qt::Horizontal ? value : m_view->horizontalScrollBar()->value(),
        orientation == Qt::Vertical ? value : m_view->verticalScrollBar()->value());
    requestDeferredPan(targetCenter, targetScrollBarValues);
}

Graphics2DViewportState ImageViewWidget::viewportState() const
{
    Graphics2DViewportState state;
    const auto rect = visibleLogicalRect(); const auto center = viewportCenter();
    state.fit = isFitMode(); state.zoomPercent = zoomPercent();
    state.x = rect.x(); state.y = rect.y(); state.width = rect.width(); state.height = rect.height();
    state.sourceWidth = m_logicalImageSize.width(); state.sourceHeight = m_logicalImageSize.height();
    state.centerX = center.x(); state.centerY = center.y();
    state.viewportWidth = m_view->viewport()->width(); state.viewportHeight = m_view->viewport()->height();
    state.devicePixelRatio = m_view->viewport()->devicePixelRatioF();
    const auto matrix = [](const QTransform& transform) { return std::array<double, 9>{transform.m11(), transform.m21(), transform.m31(),
        transform.m12(), transform.m22(), transform.m32(), transform.m13(), transform.m23(), transform.m33()}; };
    const auto transform = m_view->viewportTransform();
    bool invertible = false;
    state.sourceToViewport = matrix(transform); state.viewportToSource = matrix(transform.inverted(&invertible));
    const auto finite = [](const auto& values) { return std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); }); };
    state.transformValid = invertible && finite(state.sourceToViewport) && finite(state.viewportToSource);
    return state;
}

QPointF ImageViewWidget::viewportCenter() const
{
    return m_view->mapToScene(m_view->viewport()->rect().center());
}

bool ImageViewWidget::setViewportCenter(QPointF center)
{
    if (!m_hasContent || m_fitMode || !std::isfinite(center.x()) || !std::isfinite(center.y())
        || center.x() < 0 || center.y() < 0 || center.x() > m_logicalImageSize.width() || center.y() > m_logicalImageSize.height()) return false;
    centerManualViewport(center);
    return true;
}

void ImageViewWidget::centerManualViewport(const QPointF& center)
{
    m_view->centerOn(center);
    m_lastManualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
    m_overlayScrollBars->sync();
    notifyTileViewportChanged();
}

bool ImageViewWidget::tileCoversViewport(const QRect& tileRect, const QRect& viewportRect) const
{
    const QRect imageBounds(QPoint(), m_pendingTiledImageSize.value_or(m_logicalImageSize));
    return tileRect.contains(viewportRect.intersected(imageBounds));
}

QSize ImageViewWidget::presentationSizeFor(const QRect& logicalRect) const
{
    if (!logicalRect.isValid())
    {
        return {};
    }

    const QTransform transform = m_view->transform();
    const qreal deviceScale = m_view->viewport()->devicePixelRatioF();
    return QSize(
        std::max(1, qRound(logicalRect.width() * std::abs(transform.m11()) * deviceScale)),
        std::max(1, qRound(logicalRect.height() * std::abs(transform.m22()) * deviceScale)));
}

void ImageViewWidget::resetZoom()
{
    m_zoomFactor = 1.0;
    setFitMode(false);
}

std::optional<qreal> ImageViewWidget::steppedZoomFactor(const bool zoomIn) const
{
    // Fit scales the view without writing m_zoomFactor, which keeps the last manual zoom.
    const qreal current = m_fitMode && m_hasContent ? m_view->transform().m11() : m_zoomFactor;
    const qreal next = std::clamp(zoomIn ? current * kZoomStep : current / kZoomStep, kMinZoomFactor, kMaxZoomFactor);
    // A Fit below the manual minimum has no smaller manual zoom: clamping up would enlarge the image.
    if (zoomIn ? next <= current : next >= current)
    {
        return std::nullopt;
    }
    return next;
}

void ImageViewWidget::setZoomFactor(const qreal factor)
{
    const QPointF sceneCenter = m_view->mapToScene(m_view->viewport()->rect().center());

    m_zoomFactor = std::clamp(factor, kMinZoomFactor, kMaxZoomFactor);
    m_fitMode = false;
    m_actionFit->blockSignals(true);
    m_actionFit->setChecked(false);
    m_actionFit->blockSignals(false);

    if (!m_hasContent)
    {
        m_view->resetTransform();
        m_overlayScrollBars->sync();
        emit zoomChanged(0.0);
        return;
    }

    m_view->resetTransform();
    m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
    m_view->centerOn(sceneCenter);
    m_lineProfileOverlay->syncViewportTransform();
    m_lastManualCenter = sceneCenter;
    m_overlayScrollBars->sync();
    emit zoomChanged(zoomPercent());
    notifyTileViewportChanged();
}

qreal ImageViewWidget::zoomPercent() const noexcept
{
    // Return horizontal zoom as the representative value
    return m_view->transform().m11() * 100.0;
}

void ImageViewWidget::setDiagnosticsEnabled(const bool enabled)
{
    if (m_paintTimingEnabled == enabled) return;
    m_paintTimingEnabled = enabled;
    if (enabled) m_paintTiming = {};
}

GraphicsDiagnosticTiming ImageViewWidget::diagnosticPaintTiming() const
{
    return m_paintTiming;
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
    if (!m_hasContent)
    {
        m_view->resetTransform();
        m_fitViewportSize = QSize();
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
        m_fitViewportSize = viewportSize;
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
    }
    else
    {
        m_view->resetTransform();
        m_fitViewportSize = QSize();
        // Manual zoom factor is applied to horizontal axis, and vertical axis is adjusted by aspect ratio
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        m_view->centerOn(m_imageItem);
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
    }

    m_lineProfileOverlay->syncViewportTransform();
    notifyTileViewportChanged();
}

void ImageViewWidget::updateSceneContent()
{
    if (!m_hasContent)
    {
        static_cast<ImageGraphicsItem*>(m_imageItem)->setImage(QImage(), QSize());
        m_lineProfileOverlay->setImageSize(QSize());
        m_scene->setSceneRect(QRectF());
        return;
    }

    auto* const imageItem = static_cast<ImageGraphicsItem*>(m_imageItem);
    imageItem->setImage(
        m_image,
        m_logicalImageSize,
        m_logicalTileRect,
        m_tiledContent ? m_previousTileImage : QImage(),
        m_tiledContent ? m_previousLogicalTileRect : QRect(),
        m_rasterCoverage,
        m_tiledContent ? m_previousRasterCoverage : nullptr);
    QRectF sceneRect = imageItem->boundingRect();
    sceneRect.adjust(0.0, 0.0, -kSceneEdgeEpsilon, -kSceneEdgeEpsilon);
    m_scene->setSceneRect(sceneRect);
    m_lineProfileOverlay->setImageSize(m_logicalImageSize);
}

void ImageViewWidget::updateHoverInfo(const QPointF& scenePosition)
{
    const QImage& hoverImage = !m_hoverSourceImage.isNull() ? m_hoverSourceImage : m_image;
    if (!m_hasContent || (hoverImage.isNull() && !m_hoverTextProvider))
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
        // A contentless source page must not publish an empty readout unless
        // the pointer is actually inside that page.
        if (m_mouseInsideViewport)
        {
            emit hoverInfoChanged(QString());
        }
        return;
    }

    const int x = static_cast<int>(std::floor(scenePosition.x()));
    const int y = static_cast<int>(std::floor(scenePosition.y()));

    if (m_hoverRefreshTimer.isValid()
        && m_hoverRefreshTimer.elapsed() < kHoverUpdateIntervalMs)
    {
        if (!m_hoverUpdateTimer.isActive())
        {
            const qint64 remaining = kHoverUpdateIntervalMs - m_hoverRefreshTimer.elapsed();
            m_hoverUpdateTimer.start(static_cast<int>(std::max<qint64>(1, remaining)));
        }
        return;
    }
    m_hoverUpdateTimer.stop();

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
        if (m_hoverSourceIsGrayscale)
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

void ImageViewWidget::republishHover()
{
    updateHoverInfoAtCursor();
}

void ImageViewWidget::updateHoverInfoAtCursor()
{
    if (m_view == nullptr || !m_hasContent)
    {
        updateHoverInfo(QPointF());
        return;
    }

    const QPoint local = m_view->viewport()->mapFromGlobal(QCursor::pos());
    if (m_view->viewport()->rect().contains(local))
    {
        m_mouseInsideViewport = true;
        m_lastSceneMousePos = m_view->mapToScene(local);
    }
    if (!m_mouseInsideViewport)
    {
        return;
    }

    updateHoverInfo(m_lastSceneMousePos);
}

void ImageViewWidget::notifyTileViewportChanged(const bool forceRender)
{
    if (!m_tiledContent)
    {
        return;
    }

    const QRect logicalRect = visibleLogicalRect();
    emit tileViewportChanged(logicalRect, presentationSizeFor(logicalRect), forceRender);
}
