#pragma once

/**
 * @file ImageViewBackend.h
 * @brief 2D backend adapter for GraphicsEngine.
 *
 * Bridges QImage and RangeFrame input to ImageViewWidget and owns color view,
 * Range2D hover, analysis request forwarding, and zoom/status integration.
 */

#include "engine/GraphicsSceneTypes.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/range/RangeFrameImageConverter.h"

#include <QImage>
#include <QFutureWatcher>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QThreadPool>
#include <QWidget>

#include <memory>
#include <optional>
#include <deque>
#include <functional>

class QAction;
class ImageViewWidget;

class ImageViewBackend final : public QWidget
{
    Q_OBJECT

public:
    explicit ImageViewBackend(QWidget* parent = nullptr);

    /** Static/compatibility import; native layout metadata is unavailable. */
    void setImage(const QImage& image, const QString& sourcePixelText = QString());
    /** Native source path; preserves layout metadata for validation and ROI tiles. */
    void setImage(
        const GraphicsImage& image,
        const QString& sourcePixelText = QString());
    /** Completes after the active image content has been converted and painted. */
    void whenPresented(std::function<void()> completion);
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
    void resetView(const GraphicsDisplayOptions& options);
    void setDisplayOptions(const GraphicsDisplayOptions& options);
    /**
     * @brief Opens the image Save dialog and writes the current full-resolution image.
     * @param dialogParent Optional parent for the file dialog and result message.
     * @note The selected color-layer display view and zoom are not exported.
     */
    void saveCurrentImage(QWidget* dialogParent = nullptr) const;

    [[nodiscard]] QString statusSummary() const;
    [[nodiscard]] ImageColorView colorView() const noexcept;
    [[nodiscard]] QString colorViewText() const;
    [[nodiscard]] ColorLayerModel colorLayerModel() const;
    [[nodiscard]] bool hasColorLayerView() const;
    [[nodiscard]] bool hasDisplayableImage() const;
    /**
     * @brief Reports whether a completed native tile is currently displayed.
     * @return True only after the current source has accepted a native tile.
     * @note Fit mode and unsupported formats return false. A channel subset stays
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
    [[nodiscard]] QImage analysisSourceImage() const;
    /** Returns the current native source so analysis can preserve its payload values. */
    [[nodiscard]] std::optional<GraphicsImage> analysisSourceNativeImage() const;
    /** Returns the displayed RangeFrame field, when the backend shows a RangeFrame. */
    [[nodiscard]] std::optional<RangeFrameChannel> analysisRangeChannel() const noexcept;
    [[nodiscard]] qreal zoomPercent() const noexcept;

    [[nodiscard]] ImageViewWidget* widget() const noexcept;
    [[nodiscard]] QAction* actionZoomIn() const noexcept;
    [[nodiscard]] QAction* actionZoomOut() const noexcept;
    [[nodiscard]] QAction* actionOriginal() const noexcept;
    [[nodiscard]] QAction* actionFit() const noexcept;

signals:
    void analysisRequestCreated(AnalysisRequest request);
    /** @brief Forwards the explicit Clear Results command from the image view. */
    void analysisResultsClearRequested();
    void lineProfileRemoved(std::uint64_t lineProfileId);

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

private:
    struct NativeTileRequest
    {
        GraphicsImage source;
        QRect sourceRect;
        QSize presentationSize;
        ImageColorView colorView;
        quint8 monoSourceBits = 0;
        std::uint64_t generation = 0;
        std::uint64_t sourceSerial = 0;
    };

    struct NativeTileResult
    {
        QImage image;
        QRect sourceRect;
        QSize presentationSize;
        ImageColorView colorView;
        quint8 monoSourceBits = 0;
        std::uint64_t generation = 0;
        std::uint64_t sourceSerial = 0;
    };

    [[nodiscard]] QString imageFormatSummary(const QImage& image) const;
    [[nodiscard]] QString nativeImageFormatText() const;
    [[nodiscard]] QString rangeHoverText(const QPoint& pixel) const;
    [[nodiscard]] QString nativeHoverText(const QPoint& pixel) const;
    [[nodiscard]] std::optional<float> rangeChannelValueAt(const QPoint& pixel) const;
    [[nodiscard]] QString rangeChannelName() const;
    [[nodiscard]] QImage fullResolutionSourceImage() const;
    void normalizeNativeColorView(quint8 monoSourceBits);
    [[nodiscard]] bool canUseNativeTiles() const;
    /** Installs the native per-pixel hover provider once while tiles stay active. */
    void installNativeHoverProvider();
    /** Removes any installed hover provider and forgets its kind. */
    void clearHoverProvider();
    void activateNativeTiles();
    void deactivateNativeTiles();
    void requestNativeTile(
        const QRect& sourceRect,
        const QSize& presentationSize,
        bool forceRender = false);
    void startNativeTile(NativeTileRequest request);
    void handleNativeTileFinished();
    void completePresentationWaiters();
    void cancelPresentationWaiters();
    /** Updates the native-tile display state and emits its change signal once. */
    void setNativeTileDisplayed(bool displayed);
    void refreshImageView();

private:
    ImageViewWidget* m_widget = nullptr;
    ImageDisplayTransform m_viewTransform;
    QImage m_nativeConversionBuffer;
    std::optional<GraphicsImage> m_nativeSourceImage;
    mutable QImage m_nativeFullResolutionBuffer;
    QSize m_displayLogicalSize;
    RangeFrameImageConverter m_rangeImageConverter;
    std::shared_ptr<const RangeFrame> m_rangeHoverFrame;
    RangeFrameChannel m_rangeHoverChannel = RangeFrameChannel::Range;
    RangeImageDisplayOptions m_rangeDisplayOptions;
    QString m_sourcePixelText;
    QThreadPool m_nativeTileThreadPool;
    QFutureWatcher<NativeTileResult> m_nativeTileWatcher;
    std::deque<std::function<void()>> m_presentationCompletions;
    std::optional<NativeTileRequest> m_pendingNativeTile;
    std::uint64_t m_nativeTileGeneration = 0;
    std::uint64_t m_nativeSourceSerial = 0;
    std::uint64_t m_displayedNativeTileSourceSerial = 0;
    std::uint64_t m_displayedNativeTileGeneration = 0;
    QRect m_displayedNativeTileRect;
    QSize m_displayedNativeTilePresentationSize;
    ImageColorView m_displayedNativeTileColorView;
    quint8 m_displayedNativeTileMonoSourceBits = 0;
    bool m_nativeTilesActive = false;
    bool m_nativeTileDisplayed = false;
    bool m_nativeHoverProviderInstalled = false;
    GraphicsLengthDisplayUnit m_lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
    // The backend owns the presentation view.  ImageDisplayTransform and
    // native tiles only consume a copy of this state for rendering.
    ImageColorView m_colorView;
};
