#pragma once

#include "GraphicsEnginePresentationExport.h"
#include "data/GraphicsImageReader.h"

/**
 * @file ImageViewWidget.h
 * @brief QGraphicsView-based widget for the 2D fast path.
 *
 * Handles image display, zoom/fit/original, source-based hover, Range2D pixel
 * aspect, LineProfile overlay interaction, and analysis request context menus.
 */

#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/RoiRepository.h"
#include "engine/GraphicsDiagnostics.h"

#include "graphics/PresentationPaintCounters.h"
#include <GraphicsEngine/frame/GraphicsRasterCoverage.h>

#include <QImage>
#include <QElapsedTimer>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QTimer>
#include <QWidget>

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include "graphics/data/GraphicsViewportState.h"

class QAction;
class QGraphicsItem;
class QGraphicsScene;
class QGraphicsView;
class ImageOverlayScrollBarController;
class LineProfileOverlayController;

/**
 * @brief Lightweight 2D image view with ROI overlays and zoom interaction.
 *
 * @details The widget neither loads files nor computes analysis data; it
 *          handles view interaction and emits analysis requests.
 */
class GRAPHICSENGINEPRESENTATION_EXPORT ImageViewWidget final : public QWidget
{
    Q_OBJECT

public:
    /** Minimum logical Qt cell size shared by raw-label capture and painting. */
    static constexpr qreal kPixelLabelMinimumCellPixels = 40.0;

    /**
     * @brief Creates the image scene and view and the shared zoom actions.
     *
     * @param parent Qt parent widget; a null parent creates a top-level widget.
     */
    explicit ImageViewWidget(QWidget* parent = nullptr);
    ~ImageViewWidget() override;

    /**
     * @brief Replaces the displayed image.
     *
     * @param image Image to show; a null image clears the scene.
     * @param logicalImageSize Source size in image pixels when @p image is a
     *        downsampled presentation; an invalid size uses the image size.
     */
    void setImage(const QImage& image,
                  QSize logicalImageSize = QSize(),
                  std::uint64_t conversionRevision = 0);
    /** Internal interactive install: report belongs to the exact displayed raster, not its source storage. */
    void setImageWithRasterCoverage(const QImage& image, QSize logicalImageSize,
                                    std::uint64_t conversionRevision,
                                    std::shared_ptr<const GraphicsRasterCoverageReport> coverage);
    /**
     * @brief Drops displayed pixmap/tile backing images without losing logical view state.
     * @details Fit mode, manual zoom, viewport center, scrollbars, logical scene
     *          rect, and ROI overlays are preserved, so applying the next image
     *          of the same logical size restores the exact saved viewport.
     */
    void releaseDisplayBuffers();
    /** Completes after the current image viewport has painted once. */
    void whenPresented(std::function<void()> completion);
    /**
     * @brief Extracts pending paint waiters without invoking them (#864 phase A).
     * @details Moves queued `whenPresented` callbacks out so hiding or detaching
     *          the widget never triggers external callbacks mid-transfer; callers
     *          drain the returned deque during guarded phase-B settlement.
     */
    [[nodiscard]] std::deque<std::function<void()>> takePendingPresentationCompletions();
    /** Observation only: counts view paints; see PresentationPaintCounters. */
    void setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters);
    /** Cold path: ensures contribution buffers fit at least @p slotCount source slots. */
    void reserveContributionSlots(std::size_t slotCount);
    using TargetState = graphics::SourceContributionTracker::TargetState;
    void observeTarget(std::uint64_t revision, graphics::SourceContributionTracker::TargetObserver observer);
    void cancelTargetObservations();
    void flushTargetObservations();
    [[nodiscard]] std::uint64_t allocateConversionRevision() noexcept;
    void submitConversion(std::uint64_t revision, std::size_t slotIndex);
    void submitConversion(std::uint64_t revision, const std::size_t* slotIndices, std::size_t count);
    void discardConversion(
        std::uint64_t revision,
        graphics::PresentationPaintCounters::ContributionOutcome outcome =
            graphics::PresentationPaintCounters::ContributionOutcome::Superseded);
    void beginTiledContent(QSize logicalImageSize);
    [[nodiscard]] bool setTileImage(const QImage& image,
                                    const QRect& logicalTileRect,
                                    std::uint64_t conversionRevision = 0);
    /** Internal interactive tile install: carry report with the same accepted tile value. */
    [[nodiscard]] bool setTileImageWithRasterCoverage(const QImage& image,
        const QRect& logicalTileRect, std::uint64_t conversionRevision,
        std::shared_ptr<const GraphicsRasterCoverageReport> coverage);
    void setHoverSourceImage(const QImage& image);
    void setHoverTextProvider(std::function<QString(const QPoint&)> provider);
    /** Supplies compact raw pixel labels; empty labels suppress unsupported source formats. */
    using NativePixelValue = std::function<QString(const QPoint&, std::optional<GraphicsImageReader>&)>;
    void setNativePixelValueProvider(NativePixelValue provider);
    void setPixelValueProvider(std::function<QString(const QPoint&)> provider);
    /** Republishes the coordinate readout when the pointer is still inside this view. */
    void republishHover();
    /**
     * @brief Supplies the current result-panel state for context-menu Clear availability.
     * @param callback Returns true when an analysis result can be cleared.
     */
    void setAnalysisAvailabilityCallback(std::function<bool()> callback);
    void setLineProfileLineFromExternal(std::uint64_t lineProfileId, const QLine& line);
    void setActiveAnalysisRegion(std::uint64_t regionId);
    /** @brief Copies the view's stable ROI identities and source-coordinate geometry. */
    QVector<RoiRecord> analysisRegions();
    /** @brief Copies the analysis-panel-highlighted ROI, independently of pointer hover. */
    std::optional<RoiRecord> activeAnalysisRegion();
    /** @brief Creates validated ROI geometry independently of pointer interaction. */
    RoiResult createAnalysisRegion(const AnalysisRegion& geometry);
    /** @brief Changes geometry for an exact ROI identity and optional observed revision. */
    RoiResult updateAnalysisRegion(const QString& id, const AnalysisRegion& geometry, std::optional<quint64> revision = {});
    /** @brief Applies an optional visible name override to an exact ROI. */
    RoiResult renameAnalysisRegion(const QString& id, const QString& name, std::optional<quint64> revision = {});
    /** @brief Removes an exact ROI without reusing its identity. */
    RoiResult removeAnalysisRegion(const QString& id, std::optional<quint64> revision = {});
    /** @brief Returns source-local copies of the persistent ROI geometry. */
    [[nodiscard]] QVector<AnalysisRegion> analysisRegionGeometry() const;

    /**
     * @brief Sets the displayed pixel aspect ratio.
     *
     * @details Used when X and Y sample spacing differ, as in Range2D, so the
     *          view keeps physical proportions. A ratio above 1 stretches the
     *          image vertically; below 1 it stretches horizontally.
     *
     * @param ratio `yScale / xScale`; non-positive values are ignored.
     */
    void setPixelAspectRatio(qreal ratio);

    /**
     * @brief Returns the image last passed to setImage().
     */
    [[nodiscard]] const QImage& image() const noexcept;

    /**
     * @brief Turns fit-to-view on or off.
     *
     * @details Turning fit off restores the manual zoom and view center.
     */
    void setFitMode(bool enabled);

    /**
     * @brief Reports whether fit-to-view is active.
     *
     * @return True while the view refits the image on every resize.
     */
    [[nodiscard]] bool isFitMode() const noexcept;
    [[nodiscard]] QSize fitPresentationSize(const QSize& logicalImageSize) const;
    [[nodiscard]] QRect visibleLogicalRect() const;
    struct ManualViewport
    {
        QRect sourceRect;
        QSize presentationSize;
        QSize viewportSize;
        qreal zoom = 0.0;
        qreal devicePixelRatio = 0.0;
    };
    /** Estimates the tile request before installing a manual-mode source. */
    [[nodiscard]] ManualViewport prospectiveManualViewport(QSize sourceSize) const;
    [[nodiscard]] QPointF viewportCenter() const;
    /** @brief Copies the actual Qt viewport transform and inverse in logical pixels, independently of displayed image storage. */
    [[nodiscard]] Graphics2DViewportState viewportState() const;
    /** @brief Centers a populated manual viewport within source bounds; fit must already be disabled. */
    bool setViewportCenter(QPointF center);
    [[nodiscard]] QSize presentationSizeFor(const QRect& logicalRect) const;

    /**
     * @brief Returns to a manual 100% zoom and turns fit off.
     */
    void resetZoom();

    /**
     * @brief Sets a manual zoom factor and turns fit off.
     *
     * @param factor 1.0 is 100%; the value is clamped to the supported zoom range.
     */
    void setZoomFactor(qreal factor);

    /**
     * @brief Returns the current horizontal view scale in percent.
     *
     * @return The scale applied by fit or manual zoom; 100 shows one image
     *         pixel per view pixel.
     */
    [[nodiscard]] qreal zoomPercent() const noexcept;
    /** Enables bounded paint timing for the Debug diagnostic path. */
    void setDiagnosticsEnabled(bool enabled);
    [[nodiscard]] GraphicsDiagnosticTiming diagnosticPaintTiming() const;

    /** @brief Returns the zoom-in action shared with the toolbar. */
    [[nodiscard]] QAction* actionZoomIn() const noexcept;

    /** @brief Returns the zoom-out action shared with the toolbar. */
    [[nodiscard]] QAction* actionZoomOut() const noexcept;

    /** @brief Returns the 100% (1:1) action shared with the toolbar. */
    [[nodiscard]] QAction* actionOriginal() const noexcept;

    /** @brief Returns the fit-to-view action shared with the toolbar. */
    [[nodiscard]] QAction* actionFit() const noexcept;

signals:
    /** @brief Reports a committed ROI creation or edit without requesting analysis. */
    void analysisRegionChanged(AnalysisRegion region);
    /** @brief Reports removal of one source-local ROI without deleting retained results. */
    void analysisRegionRemoved(std::uint64_t regionId);
    void analysisRequestCreated(AnalysisRequest request);
    /** @brief Requests explicit removal of all retained analysis results. */
    void analysisResultsClearRequested();
    void lineProfileRemoved(std::uint64_t lineProfileId);

    /**
     * @brief Reports the pixel under the pointer.
     *
     * @param text Human-readable coordinates and color or intensity; empty
     *        when the pointer leaves the image.
     */
    void hoverInfoChanged(const QString& text);

    /**
     * @brief Reports a change of the view scale.
     *
     * @param zoomPercent Horizontal view scale in percent; 0 when no image is shown.
     */
    void zoomChanged(qreal zoomPercent);
    void viewportGeometryChanged();

    /**
     * @brief Tiled native-image consumers receive the latest logical viewport.
     *
     * The signal is emitted only for tiled content. Consumers must coalesce
     * requests because a live stream can update the source independently of
     * viewport movement.
     */
    void tileViewportChanged(
        const QRect& logicalRect,
        const QSize& presentationSize,
        bool forceRender);

protected:
    void hideEvent(QHideEvent* event) override;

private:
    /**
     * @brief Returns the manual zoom one step in or out from the scale shown now, in Fit as well.
     * @return Empty when the supported range has no further zoom in that direction.
     */
    [[nodiscard]] std::optional<qreal> steppedZoomFactor(bool zoomIn) const;
    /** @brief Reapplies the fit or manual view transform. */
    void applyViewTransform();
    void notifyTileViewportChanged(bool forceRender = false);
    [[nodiscard]] QRect logicalViewportRectAtCenter(const QPointF& center) const;
    void requestDeferredPan(
        const QPointF& center,
        std::optional<QPoint> scrollBarValues = std::nullopt);
    void requestDeferredPanDelta(const QPointF& delta);
    void requestDeferredScrollBarValue(Qt::Orientation orientation, int value);
    void centerManualViewport(const QPointF& center);
    [[nodiscard]] bool tileCoversViewport(const QRect& tileRect, const QRect& viewportRect) const;

    /** @brief Updates the scene rect and alignment after an image change or resize. */
    void updateSceneContent();

    /**
     * @brief Resolves a scene position to an image pixel and updates the hover readout.
     *
     * @param scenePosition Position from `QGraphicsView::mapToScene()`.
     */
    void updateHoverInfo(const QPointF& scenePosition);
    void updateHoverInfoAtCursor();

    GraphicsDiagnosticTiming m_paintTiming;
    bool m_paintTimingEnabled = false;
    QGraphicsView* m_view = nullptr;
    QGraphicsScene* m_scene = nullptr;
    QGraphicsItem* m_imageItem = nullptr;
    ImageOverlayScrollBarController* m_overlayScrollBars = nullptr;
    LineProfileOverlayController* m_lineProfileOverlay = nullptr;

    QAction* m_actionZoomIn = nullptr;
    QAction* m_actionZoomOut = nullptr;
    QAction* m_actionOriginal = nullptr;
    QAction* m_actionFit = nullptr;

    QImage m_image;
    QImage m_previousTileImage;
    std::shared_ptr<const GraphicsRasterCoverageReport> m_rasterCoverage;
    std::shared_ptr<const GraphicsRasterCoverageReport> m_previousRasterCoverage;
    QImage m_hoverSourceImage;
    QSize m_logicalImageSize;
    /** Geometry waiting for its first converted tile; the current presentation stays intact. */
    std::optional<QSize> m_pendingTiledImageSize;
    QRect m_logicalTileRect;
    QRect m_previousLogicalTileRect;
    std::function<QString(const QPoint&)> m_hoverTextProvider;
    std::function<QString(const QPoint&)> m_pixelValueProvider;
    NativePixelValue m_nativePixelValue;
    qreal m_zoomFactor = 1.0;
    qreal m_pixelAspectRatio = 1.0;
    bool m_fitMode = true;
    QSize m_fitViewportSize;
    bool m_hasContent = false;
    bool m_tiledContent = false;
    std::optional<QPointF> m_lastManualCenter;
    std::optional<QPointF> m_pendingTileCenter;
    std::optional<QPoint> m_pendingScrollBarValues;
    bool m_applyingCommittedScrollBarValues = false;

    QPointF m_lastSceneMousePos;
    bool m_mouseInsideViewport = false;
    int m_lastHoverX = -1;
    int m_lastHoverY = -1;
    bool m_hoverSourceIsGrayscale = false;
    QElapsedTimer m_hoverRefreshTimer;
    QTimer m_hoverUpdateTimer;
};
