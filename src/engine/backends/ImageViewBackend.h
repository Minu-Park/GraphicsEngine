#pragma once

#include "GraphicsEngineExport.h"

/**
 * @file ImageViewBackend.h
 * @brief 2D backend adapter for GraphicsViewer.
 *
 * Bridges QImage and RangeFrame input to ImageViewWidget and owns color view,
 * Range2D hover, analysis request forwarding, and zoom/status integration.
 */

#include "graphics/data/GraphicsLengthDisplayUnit.h"
#include "graphics/PresentationPaintCounters.h"
#include "engine/GraphicsDiagnostics.h"
#include "engine/GraphicsSceneTypes.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/backends/ImageRenderingPolicy.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/range/RangeFrameImageConverter.h"
#include "engine/backends/NativeTileScheduler.h"
#include "engine/io/GraphicsSaveSnapshot.h"

#include <QImage>
#include <QFutureWatcher>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QThreadPool>
#include <QWidget>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <deque>
#include <functional>

class QAction;
class QTimer;
class ImageViewWidget;

class GRAPHICSENGINE_EXPORT ImageViewBackend final : public QWidget
{
    Q_OBJECT

public:
    explicit ImageViewBackend(QWidget* parent = nullptr);

    /** Static/compatibility import; native layout metadata is unavailable. */
    void setImage(const QImage& image, const QString& sourcePixelText = QString());
    /** Native source path; preserves layout metadata for validation and ROI tiles.
     * Optional explicitly resolved coverage shares only the immutable metadata
     * snapshot for this source revision, alongside the existing sample view.
     */
    void setImage(
        const GraphicsImage& image,
        const QString& sourcePixelText = QString(),
        ImageHoverSampler::RasterCoverageSnapshotPtr rasterCoverage = {},
        GraphicsContentKind content = GraphicsContentKind::Unspecified);
    /** Completes after the active image content has been converted and painted. */
    void whenPresented(std::function<void()> completion);
    /**
     * @brief Extracts all pending presentation waiters without invoking them (#864 phase A).
     * @details Collects backend-queued, deferred, and view-queued waiters so hiding or
     *          reparenting a departing page fires zero external callbacks before phase B.
     */
    [[nodiscard]] std::deque<std::function<void()>> takePendingPresentationCompletions();
    [[nodiscard]] std::uint64_t targetSerial() const noexcept { return m_targetSerial; }
    void reserveTarget();
    void observeTarget(std::uint64_t serial, graphics::SourceContributionTracker::TargetObserver observer);
    void cancelTargetObservations();
    void setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters);
    void setSourceSlotIndex(std::size_t slotIndex) noexcept { m_sourceSlotIndex = slotIndex; }
    void reserveContributionSlots(std::size_t slotCount);
    /** GUI-thread query used to finish the selected display revision before replacing it. */
    [[nodiscard]] bool conversionBusy() const;
    /** Finish the running job, then select the waiting source before more viewport work. */
    void prioritizePendingSource();
    /**
     * @brief Displays a copy of a RangeFrame field.
     * @param frame Frame copied into backend-owned storage.
     * @param channel Displayed RangeFrame field.
     */
    void setRangeFrame(const RangeFrame& frame, RangeFrameChannel channel);
    /**
     * @brief Displays a shared immutable RangeFrame field without copying it.
     * @param frame Frame retained until the next payload or clear; null clears the view.
     * @param channel Displayed RangeFrame field.
     * @note Hover, redisplay, and analysis read this retained frame, so the
     *       caller may release or replace its own reference at any time.
     */
    void setRangeFrame(std::shared_ptr<const RangeFrame> frame, RangeFrameChannel channel);
    void setRangeDisplayOptions(const RangeImageDisplayOptions& options);
    void resetRangeDisplayState();
    void setColorView(ImageColorView view);
    /**
     * @brief Supplies the current result-panel state to the image context menu.
     * @param callback Returns true when an analysis result can be cleared.
     */
    void setAnalysisAvailabilityCallback(std::function<bool()> callback);
    void setLineProfileLine(std::uint64_t lineProfileId, const QLine& line);
    void setActiveAnalysisRegion(std::uint64_t regionId);
    void clearData();
    /**
     * @brief Releases converted display rasters and tile work while keeping logical state.
     * @details Color view, range channel/options (including the resolved
     *          FirstFrame pin), source payload aliases, viewport fit/zoom/center,
     *          and ROIs survive; only heavy display buffers are dropped.
     */
    void releaseDisplayBuffers();
    void resetView(const GraphicsDisplayOptions& options);
    void setDisplayOptions(const GraphicsDisplayOptions& options);

    [[nodiscard]] QString statusSummary() const;
    [[nodiscard]] ImageColorView colorView() const noexcept;
    [[nodiscard]] QString colorViewText() const;
    [[nodiscard]] ColorLayerModel colorLayerModel() const;
    [[nodiscard]] bool hasColorLayerView() const;
    [[nodiscard]] bool hasDisplayableImage() const;
    /**
     * @brief Reports whether a completed native tile is currently displayed.
     * @return True only after the current source has accepted a native tile.
     * @note Range2D also uses tiles in Fit mode. Unsupported image formats return false. A channel subset stays
     *       on this path; the tile conversion applies that color view.
     */
    [[nodiscard]] bool nativeTileDisplayed() const noexcept;
    /**
     * @brief Reports whether Fit is showing a downsampled native-tile source.
     * @return True only when the source format converts through the native-tile
     *         path and the Fit presentation is smaller than that source.
     * @note Direct full-frame formats such as Mono8 stay false. Fit only scales
     *       their view; it does not resample the converted image.
     */
    [[nodiscard]] bool fitSamplingDisplayed() const noexcept;
    /**
     * @brief Returns the source rectangle of the currently displayed native tile.
     * @return A valid crop in source pixels after a native tile is accepted; empty otherwise.
     */
    [[nodiscard]] QRect displayedNativeTileRect() const noexcept;
    /** Full-resolution rendered export with current display mapping. */
    [[nodiscard]] QImage renderedSourceImage() const;
    /** Captures the full-resolution export source and display mapping without converting pixels. */
    [[nodiscard]] GraphicsSaveImageSource saveImageSource() const;
    /** Returns the current native source so analysis can preserve its payload values. */
    [[nodiscard]] std::optional<GraphicsImage> analysisSourceNativeImage() const;
    /** Returns the displayed RangeFrame field, when the backend shows a RangeFrame. */
    [[nodiscard]] std::optional<RangeFrameChannel> analysisRangeChannel() const noexcept;
    [[nodiscard]] qreal zoomPercent() const noexcept;
    /** Enables bounded conversion and paint timing for the Debug diagnostic path. */
    void setDiagnosticsEnabled(bool enabled);
    [[nodiscard]] GraphicsDiagnosticTiming diagnosticConversionTiming() const;
    [[nodiscard]] GraphicsDiagnosticTiming diagnosticPaintTiming() const;
    [[nodiscard]] GraphicsDiagnosticTiming diagnosticTileConversionTiming() const;

    [[nodiscard]] ImageViewWidget* widget() const noexcept;
    /** @brief Returns a copy of this source view's committed analysis geometry. */
    [[nodiscard]] QVector<AnalysisRegion> analysisRegions() const;
    [[nodiscard]] QAction* actionZoomIn() const noexcept;
    [[nodiscard]] QAction* actionZoomOut() const noexcept;
    [[nodiscard]] QAction* actionOriginal() const noexcept;
    [[nodiscard]] QAction* actionFit() const noexcept;

signals:
    /** The bounded tile worker has no active or pending conversion. */
    void conversionIdle();
    void analysisRequestCreated(AnalysisRequest request);
    /** @brief Forwards the explicit Clear Results command from the image view. */
    void analysisResultsClearRequested();
    void lineProfileRemoved(std::uint64_t lineProfileId);
    void analysisRegionChanged(AnalysisRegion region);
    void analysisRegionRemoved(std::uint64_t regionId);

    /**
     * @brief Reports the current 2D hover readout to the engine.
     *
     * @param text Summary of the pointer coordinates and pixel value; empty
     *        when the pointer is outside the image.
     */
    void hoverInfoChanged(const QString& text);

    /**
     * @brief Reports a change of the 2D zoom factor.
     *
     * @param zoomPercent Horizontal view scale in percent (100 shows one image
     *        pixel per view pixel); 0 when no image is shown.
     */
    void zoomChanged(qreal zoomPercent);

    /**
     * @brief Notifies observers when the displayed native-tile state changes.
     * @param displayed True after a current native tile has been accepted by the view.
     */
    void nativeTileDisplayedChanged(bool displayed);
    void fitSamplingDisplayedChanged();

private:
    friend class ImageViewBackendRoiTests;
    /** Defers backend presentation waiters until the outermost source mutation completes. */
    class PresentationMutation;
    [[nodiscard]] QString imageFormatSummary(const QImage& image) const;
    [[nodiscard]] QString nativeImageFormatText() const;
    /** Whether the retained original can describe the installed raster at this pixel. */
    [[nodiscard]] bool canReadDisplayedSourceAt(const QPoint& pixel) const;
    [[nodiscard]] QString rangeHoverText(const QPoint& pixel) const;
    [[nodiscard]] QString nativeHoverText(const QPoint& pixel) const;
    [[nodiscard]] QString rangeChannelName() const;
    [[nodiscard]] QImage fullResolutionSourceImage() const;
    [[nodiscard]] ImageRenderingPolicy::Path selectNativeRenderingPath();
    void updateNativeRenderingPath(bool viewportSettled);
    /** Installs the native per-pixel hover provider once for the current source. */
    void installNativeHoverProvider();
    /** Removes any installed hover provider and forgets its kind. */
    void clearHoverProvider();
    void activateNativeTiles();
    void deactivateNativeTiles();
    /** Rebuilds full-image presentation using the retained source and current color settings. */
    void refreshNativePreview();
    [[nodiscard]] bool fitPreviewNeedsRefresh() const;
    void requestNativeTile(
        const QRect& sourceRect,
        const QSize& presentationSize,
        bool forceRender = false);
    void completePresentationWaiters();
    /** Starts a source mutation; the outermost call takes the pending waiter batch. */
    void beginPresentationMutation();
    /**
     * Ends a source mutation; the outermost call drains the taken waiter batch.
     * @param unwinding The mutation body is exiting by exception; keep the batch queued.
     */
    void endPresentationMutation(bool unwinding);
    /** Stops the refresh timer and takes pending waiters into the active mutation batch. */
    void takePresentationWaiters();
    /** Cancels pending waits, clears the tile display, and invalidates queued tiles. */
    void cancelPresentationWork(
        NativeTileScheduler::DropReason reason = NativeTileScheduler::DropReason::Cancelled);
    /** Updates the native-tile display state and emits its change signal once. */
    void setNativeTileDisplayed(bool displayed);
    void refreshImageView();
    void installDisplayedWidgetImage(const QImage& displayImage, QSize logicalSize);

private:
    ImageViewWidget* m_widget = nullptr;
    QTimer* m_viewportRefreshTimer = nullptr;
    ImageDisplayTransform m_viewTransform;
    QImage m_nativeConversionBuffer;
    std::optional<GraphicsImage> m_nativeSourceImage;
    ImageHoverSampler::RasterCoverageSnapshotPtr m_nativeRasterCoverage;
    GraphicsContentKind m_nativeImageContent = GraphicsContentKind::Unspecified;
    ImageDisplayPlan::Plan m_sourcePlan;
    mutable QImage m_nativeFullResolutionBuffer;
    QSize m_displayLogicalSize;
    std::optional<RangeImageDisplayOptions> m_resolvedRangeOptions;
    std::uint64_t m_rangeConversionEpoch = 0;
    std::shared_ptr<const RangeFrame> m_rangeHoverFrame;
    RangeFrameChannel m_rangeHoverChannel = RangeFrameChannel::Range;
    RangeImageDisplayOptions m_rangeDisplayOptions;
    QString m_sourcePixelText;
    struct DiagnosticState
    {
        mutable std::mutex mutex;
        GraphicsDiagnosticTiming conversion;
        std::atomic<bool> enabled{false};
    };
    std::shared_ptr<DiagnosticState> m_diagnostics = std::make_shared<DiagnosticState>();
    NativeTileScheduler m_tileScheduler;
    std::size_t m_sourceSlotIndex = graphics::PresentationPaintCounters::kInvalidSlotIndex;
    std::deque<std::function<void()>> m_presentationCompletions;
    std::deque<std::function<void()>> m_deferredPresentationCompletions;
    std::uint32_t m_presentationMutationDepth = 0;
    std::uint64_t m_nativeSourceSerial = 0;
    std::uint64_t m_targetSerial = 0;
    std::uint64_t m_reservedTarget = 0;
    std::uint64_t takeTarget();
    bool m_sourceReplacementPending = false;
    bool m_installingImageGeometry = false;
    bool m_nativeTilesActive = false;
    bool m_nativeTileDisplayed = false;
    bool m_adaptiveFullFrame = false;
    bool m_nativeHoverProviderInstalled = false;
    GraphicsLengthDisplayUnit m_lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
    // The backend owns the presentation view.  ImageDisplayTransform and
    // native tiles only consume a copy of this state for rendering.
    ImageColorView m_colorView;
    ImageColorView m_scalarWindow;
};
