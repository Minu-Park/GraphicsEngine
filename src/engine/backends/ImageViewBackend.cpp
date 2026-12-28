#include "ImageViewBackend.h"

#include "engine/backends/ImageHoverSampler.h"
#include "engine/backends/NativeImageConversion.h"

#include "engine/color/ColorLayerCatalog.h"
#include "engine/chrome/GraphicsEngineFrame.h"
#include "graphics/image/ImageViewWidget.h"
#include "engine/io/GraphicsSaveProfiler.h"

#include <QPointer>
#include <QScopedValueRollback>
#include <QSize>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <chrono>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

using namespace NativeImageConversion;
using ImageDisplayPlan::Decoder;
using ImageDisplayPlan::Hover;
using ImageDisplayPlan::Stage;
using ImageDisplayPlan::Plan;

namespace {
using DiagnosticClock = std::chrono::steady_clock;

// Share only the already-owned immutable report metadata with the widget.
// The pointer aliases that small metadata snapshot, never the source pixels.
[[nodiscard]] std::shared_ptr<const GraphicsRasterCoverageReport> presentationCoverage(
    const ImageHoverSampler::RasterCoverageSnapshotPtr& snapshot)
{
    if (!snapshot) return {};
    return {snapshot, &snapshot->report};
}
// Keep the measured/source plan unchanged for save and analysis. Only the
// interactive viewer asks for a distinct indication of unavailable samples.
[[nodiscard]] Plan interactivePresentationPlan(Plan plan)
{
    plan.markUnavailableSamples = plan.floatingScalar;
    return plan;
}

[[nodiscard]] quint64 elapsedUs(const DiagnosticClock::time_point from, const DiagnosticClock::time_point to)
{
    return static_cast<quint64>((std::max)(std::int64_t{0},
        std::chrono::duration_cast<std::chrono::microseconds>(to - from).count()));
}

/**
 * Scales the presentation size requested for @p visible to the aligned tile
 * rect, so the alignment margin keeps the visible sample density. Bounding to
 * the aligned size keeps a 1:1 tile pixel-exact instead of dropping samples.
 */
[[nodiscard]] QSize alignedTilePresentationSize(
    const QSize& requested, const QRect& visible, const QRect& aligned)
{
    if (!visible.isValid() || !aligned.isValid())
        return requested.boundedTo(aligned.size());
    const auto scaled = [](const int size, const int alignedExtent, const int visibleExtent) {
        return std::max(1, static_cast<int>(std::lround(
            static_cast<double>(size) * alignedExtent / visibleExtent)));
    };
    return QSize(scaled(requested.width(), aligned.width(), visible.width()),
                 scaled(requested.height(), aligned.height(), visible.height()))
        .boundedTo(aligned.size());
}
}

/**
 * Keeps waiters from observing or being overwritten by a mutation that is still running.
 * Nested entry points, such as an invalid setImage() delegating to clearData(), only unwind the
 * depth; the outermost mutation takes the pending batch on entry and drains it on exit. If the
 * body exits by exception, the batch stays queued ahead of later registrations and drains after
 * the next settled mutation, since a waiter must not run over a partially mutated backend.
 */
class ImageViewBackend::PresentationMutation final
{
public:
    explicit PresentationMutation(ImageViewBackend& backend)
        : m_backend(&backend)
        , m_uncaughtExceptions(std::uncaught_exceptions())
    {
        backend.beginPresentationMutation();
    }

    // Waiter exceptions propagate to the mutating caller; the remaining batch stays queued.
    ~PresentationMutation() noexcept(false)
    {
        if (m_backend)
        {
            m_backend->endPresentationMutation(
                std::uncaught_exceptions() > m_uncaughtExceptions);
        }
    }

    PresentationMutation(const PresentationMutation&) = delete;
    PresentationMutation& operator=(const PresentationMutation&) = delete;

private:
    QPointer<ImageViewBackend> m_backend;
    int m_uncaughtExceptions;
};

ImageViewBackend::ImageViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(new ImageViewWidget(this))
    , m_tileScheduler(
          this,
          [this](const QImage& image, const QRect& sourceRect, NativeTileScheduler::PixelValues pixelValues)
          {
              if (!m_nativeTilesActive
                  || !m_widget->setTileImageWithRasterCoverage(
                      image, sourceRect, m_tileScheduler.acceptingConversionRevision(),
                      presentationCoverage(m_tileScheduler.acceptingRasterCoverage())))
              {
                  return false;
              }
              m_widget->setPixelValueProvider(std::move(pixelValues));
              if (m_rangeHoverFrame) {
                  m_viewTransform.setSourceImage(image, m_sourcePlan);
              }
              return true;
          },
          [this]() {
              setNativeTileDisplayed(true);
              // The scheduler has committed the tile's source serial and rect.
              // Republish even if the pointer has not moved since the new source arrived.
              m_widget->republishHover();
          },
          [this]() {
              emit conversionIdle();
              completePresentationWaiters();
          },
          [this](const RangeImageDisplayOptions& options) {
              if (m_rangeHoverFrame) m_resolvedRangeOptions = options;
          },
          [this]() { return m_nativeSourceSerial; })
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);
    m_tileScheduler.setDropRevisionCallback(
        [this](const std::uint64_t revision, const NativeTileScheduler::DropReason reason)
        {
            m_widget->discardConversion(revision, reason);
        });

    m_viewportRefreshTimer = new QTimer(this);
    m_viewportRefreshTimer->setSingleShot(true);
    m_viewportRefreshTimer->setInterval(50);
    connect(m_viewportRefreshTimer, &QTimer::timeout, this, [this] { updateNativeRenderingPath(true); });
    connect(m_widget, &ImageViewWidget::viewportGeometryChanged, this, [this] {
        if (m_nativeSourceImage && !m_widget->isFitMode())
            m_viewportRefreshTimer->start();
    });

    connect(m_widget, &ImageViewWidget::hoverInfoChanged, this, &ImageViewBackend::hoverInfoChanged);
    connect(m_widget,
            &ImageViewWidget::analysisRequestCreated,
            this,
            [this](AnalysisRequest request)
            {
                // Capture the channel/model that was visible when the region action was invoked.
                request.colorView = colorView();
                request.rangeChannel = analysisRangeChannel();
                emit analysisRequestCreated(std::move(request));
            });
    connect(m_widget,
            &ImageViewWidget::analysisResultsClearRequested,
            this,
            &ImageViewBackend::analysisResultsClearRequested);
    connect(m_widget, &ImageViewWidget::lineProfileRemoved, this, &ImageViewBackend::lineProfileRemoved);
    connect(m_widget, &ImageViewWidget::analysisRegionChanged, this, &ImageViewBackend::analysisRegionChanged);
    connect(m_widget, &ImageViewWidget::analysisRegionRemoved, this, &ImageViewBackend::analysisRegionRemoved);
    connect(m_widget,
            &ImageViewWidget::tileViewportChanged,
            this,
            [this](
                const QRect& logicalRect,
                const QSize& presentationSize,
                const bool forceRender)
            {
                requestNativeTile(logicalRect, presentationSize, forceRender);
            });
    connect(m_widget, &ImageViewWidget::zoomChanged, this, [this](qreal)
    {
        if (m_rangeHoverFrame) {
            requestNativeTile(m_widget->visibleLogicalRect(),
                              m_widget->presentationSizeFor(m_widget->visibleLogicalRect()));
            return;
        }
        updateNativeRenderingPath(false);
    });
    connect(m_widget, &ImageViewWidget::zoomChanged, this, &ImageViewBackend::zoomChanged);
}

void ImageViewBackend::setImage(const QImage& image, const QString& sourcePixelText)
{
    const PresentationMutation mutation(*this);
    cancelPresentationWork(NativeTileScheduler::DropReason::Superseded);
    m_sourcePixelText = sourcePixelText;
    m_rangeHoverFrame = nullptr;
    clearHoverProvider();
    m_nativeSourceImage.reset();
    m_nativeRasterCoverage.reset();
    m_nativeImageContent = GraphicsContentKind::Unspecified;
    m_sourcePlan = {};
    m_widget->setPixelValueProvider({});
    m_viewTransform.setSourceImage(image);
    m_colorView = m_viewTransform.view();
    m_displayLogicalSize = image.size();
    m_widget->setPixelAspectRatio(1.0); // Normal images use 1:1 pixel aspect
    refreshImageView();
}

void ImageViewBackend::setImage(
    const GraphicsImage& image,
    const QString& sourcePixelText,
    ImageHoverSampler::RasterCoverageSnapshotPtr rasterCoverage,
    const GraphicsContentKind content)
{
    const PresentationMutation mutation(*this);
    m_sourceReplacementPending = false;
    if (!image.isValid())
    {
        clearData();
        return;
    }

    m_sourcePixelText = sourcePixelText;
    m_rangeHoverFrame = nullptr;
    const QSize previousDisplayLogicalSize = m_displayLogicalSize;
    const bool nativeTilesWereActive = m_nativeTilesActive;
    if (!m_nativeSourceImage || m_nativeSourceImage->pixelFormat != image.pixelFormat
        || previousDisplayLogicalSize != QSize(image.width, image.height))
        m_adaptiveFullFrame = false;
    m_nativeSourceImage = image;
    m_nativeRasterCoverage = std::move(rasterCoverage);
    m_nativeImageContent = content;
    m_sourcePlan = ImageDisplayPlan::resolveNewSource(image, m_colorView, m_scalarWindow);
    ++m_nativeSourceSerial;
    m_tileScheduler.dropPending(NativeTileScheduler::DropReason::Superseded);
    const QSize declaredSize(image.width, image.height);
    const bool geometryChanged = previousDisplayLogicalSize != declaredSize;
    m_displayLogicalSize = declaredSize;
    {
        // Changing aspect can synchronously emit zoom and tile viewport signals.
        const QScopedValueRollback geometryUpdate(m_installingImageGeometry, true);
        m_widget->setPixelAspectRatio(1.0);
    }

    const auto path = selectNativeRenderingPath();
    if (path == ImageRenderingPolicy::Path::NativeTile)
    {
        if (!m_nativeTilesActive)
        {
            activateNativeTiles();
        }
        else
        {
            // A live source must not drop its hover provider on every frame;
            // otherwise the pointer readout is cleared until the next mouse
            // move and then samples the tile instead of the source pixel.
            installNativeHoverProvider();
            if (geometryChanged)
            {
                // Stage new geometry without clearing the displayed revision;
                // the widget commits it with its first covering tile.
                m_tileScheduler.invalidate(NativeTileScheduler::DropReason::Superseded);
                m_widget->beginTiledContent(declaredSize);
            }
            requestNativeTile(
                m_widget->visibleLogicalRect(),
                m_widget->presentationSizeFor(m_widget->visibleLogicalRect()));
        }
        m_widget->republishHover();
        return;
    }

    if (nativeTilesWereActive)
    {
        m_tileScheduler.invalidate(NativeTileScheduler::DropReason::Superseded);
    }
    m_nativeTilesActive = false;
    setNativeTileDisplayed(false);
    m_tileScheduler.forgetDisplayed();
    const auto conversionStarted = DiagnosticClock::now();
    const QSize previewSize = path == ImageRenderingPolicy::Path::FitSampling
        ? m_widget->fitPresentationSize(declaredSize) : QSize();
    m_viewTransform.setNativeSourceImage(image, interactivePresentationPlan(m_sourcePlan), m_nativeConversionBuffer,
                                         previewSize, 0, m_scalarWindow);
    if (m_diagnostics->enabled.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(m_diagnostics->mutex);
        m_diagnostics->conversion.add(elapsedUs(conversionStarted, DiagnosticClock::now()));
    }
    m_displayLogicalSize = m_sourcePlan.decoder == Decoder::Jpeg
        ? m_viewTransform.sourceImage().size()
        : declaredSize;
    const ImageColorView normalizedView = m_viewTransform.view();
    if (!ColorLayerCatalog::sameView(m_colorView, normalizedView))
        m_sourcePlan = ImageDisplayPlan::resolve(image, normalizedView);
    m_colorView = normalizedView;
    refreshImageView();
}

bool ImageViewBackend::conversionBusy() const
{
    return m_tileScheduler.busy();
}

void ImageViewBackend::prioritizePendingSource()
{
    m_sourceReplacementPending = true;
    m_tileScheduler.dropPending();
}

void ImageViewBackend::setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters)
{
    m_widget->setPaintCounters(std::move(counters));
}

void ImageViewBackend::reserveContributionSlots(const std::size_t slotCount)
{
    m_widget->reserveContributionSlots(slotCount);
}

void ImageViewBackend::reserveTarget()
{
    if (m_reservedTarget) m_widget->discardConversion(m_reservedTarget);
    m_reservedTarget = m_widget->allocateConversionRevision();
    m_targetSerial = m_reservedTarget;
    m_widget->submitConversion(m_reservedTarget, m_sourceSlotIndex);
    m_widget->flushTargetObservations();
}

std::uint64_t ImageViewBackend::takeTarget()
{
    if (m_reservedTarget) return std::exchange(m_reservedTarget, 0U);
    const auto revision = m_widget->allocateConversionRevision();
    m_targetSerial = revision;
    m_widget->submitConversion(revision, m_sourceSlotIndex);
    return revision;
}

void ImageViewBackend::observeTarget(std::uint64_t serial, graphics::SourceContributionTracker::TargetObserver observer)
{
    m_widget->observeTarget(serial, std::move(observer));
}

void ImageViewBackend::cancelTargetObservations()
{
    m_reservedTarget = 0;
    m_widget->cancelTargetObservations();
}

void ImageViewBackend::whenPresented(std::function<void()> completion)
{
    if (!completion)
    {
        return;
    }
    if (m_tileScheduler.busy())
    {
        m_presentationCompletions.push_back(std::move(completion));
        return;
    }
    m_widget->whenPresented(std::move(completion));
}

std::deque<std::function<void()>> ImageViewBackend::takePendingPresentationCompletions()
{
    std::deque<std::function<void()>> pending = std::move(m_presentationCompletions);
    m_presentationCompletions.clear();
    for (auto& completion : m_deferredPresentationCompletions)
    {
        pending.push_back(std::move(completion));
    }
    m_deferredPresentationCompletions.clear();
    if (m_widget != nullptr)
    {
        auto widgetPending = m_widget->takePendingPresentationCompletions();
        for (auto& completion : widgetPending)
        {
            pending.push_back(std::move(completion));
        }
    }
    return pending;
}
ImageRenderingPolicy::Path ImageViewBackend::selectNativeRenderingPath()
{
    using namespace ImageRenderingPolicy;
    const auto& source = *m_nativeSourceImage;
    Work work;
    work.sourceSize = m_displayLogicalSize;
    work.fit = m_widget->isFitMode();
    work.tileSupported = m_sourcePlan.tile.componentBits > 0;
    work.fitDownsamples = work.fit && work.tileSupported
        && m_widget->fitPresentationSize(work.sourceSize) != work.sourceSize;
    work.directView = m_sourcePlan.directView;
    work.retainingFullFrame = m_adaptiveFullFrame;

    if (!work.fit)
        work.profile = m_sourcePlan.profile;
    if (work.profile && fullFrameFits(work.sourceSize, *work.profile))
    {
        const auto viewport = m_widget->prospectiveManualViewport(work.sourceSize);
        if (!viewport.viewportSize.isEmpty() && viewport.sourceRect.isValid())
        {
            const QRect aligned = normalizedNativeTileRect(source, m_sourcePlan, viewport.sourceRect);
            work.tileSize = alignedTilePresentationSize(
                viewport.presentationSize, viewport.sourceRect, aligned);
        }
    }
    const Path path = choose(work);
    m_adaptiveFullFrame = work.profile && path == Path::FullFrame;
    return path;
}

void ImageViewBackend::updateNativeRenderingPath(const bool viewportSettled)
{
    if (m_installingImageGeometry || m_sourceReplacementPending || !m_nativeSourceImage)
        return;

    const bool wasAdaptiveFullFrame = m_adaptiveFullFrame;
    const auto path = selectNativeRenderingPath();
    if (path == ImageRenderingPolicy::Path::NativeTile)
        activateNativeTiles();
    else if (m_nativeTilesActive)
        deactivateNativeTiles();
    else if (wasAdaptiveFullFrame && path == ImageRenderingPolicy::Path::FitSampling)
        refreshNativePreview();
    else if (!m_widget->isFitMode() && m_viewTransform.sourceImage().size() != m_displayLogicalSize)
        refreshNativePreview();
    else if (m_widget->isFitMode() && fitPreviewNeedsRefresh())
    {
        if (viewportSettled)
            refreshNativePreview();
        else
            m_viewportRefreshTimer->start();
    }
}

void ImageViewBackend::installNativeHoverProvider()
{
    if (m_nativeHoverProviderInstalled)
    {
        return;
    }
    m_nativeHoverProviderInstalled = true;
    m_widget->setHoverSourceImage({});
    m_widget->setHoverTextProvider([this](const QPoint& pixel)
    {
        return nativeHoverText(pixel);
    });
}

void ImageViewBackend::clearHoverProvider()
{
    m_nativeHoverProviderInstalled = false;
    m_widget->setHoverTextProvider({});
}

void ImageViewBackend::activateNativeTiles()
{
    if (m_nativeTilesActive)
    {
        return;
    }

    m_nativeTilesActive = true;
    m_tileScheduler.invalidate(NativeTileScheduler::DropReason::Superseded);
    setNativeTileDisplayed(false);
    m_tileScheduler.forgetDisplayed();
    m_viewTransform.clear();
    m_widget->setHoverSourceImage(QImage());
    if (!m_rangeHoverFrame) installNativeHoverProvider();
    m_widget->beginTiledContent(m_displayLogicalSize);
}

void ImageViewBackend::deactivateNativeTiles()
{
    if (!m_nativeTilesActive)
    {
        return;
    }

    m_nativeTilesActive = false;
    m_tileScheduler.invalidate(NativeTileScheduler::DropReason::Cancelled);
    setNativeTileDisplayed(false);
    m_tileScheduler.forgetDisplayed();
    if (!m_nativeSourceImage.has_value() || !m_nativeSourceImage->isValid())
    {
        m_widget->setImage(QImage());
        return;
    }

    refreshNativePreview();
}

bool ImageViewBackend::fitPreviewNeedsRefresh() const
{
    const QSize needed = m_widget->fitPresentationSize(m_displayLogicalSize);
    const QSize available = m_viewTransform.sourceImage().size();
    return available.width() < needed.width() || available.height() < needed.height()
        || (m_sourcePlan.rgba32
            && available == m_displayLogicalSize && needed != available);
}

void ImageViewBackend::refreshNativePreview()
{
    m_viewportRefreshTimer->stop();
    if (!m_nativeSourceImage || !m_nativeSourceImage->isValid())
        return;
    const auto conversionStarted = DiagnosticClock::now();
    const QSize previewSize = m_widget->fitPresentationSize(m_displayLogicalSize);
    // Keep the source and color window while the preview raster size changes.
    m_viewTransform.setNativeSourceImage(*m_nativeSourceImage, interactivePresentationPlan(m_sourcePlan), m_nativeConversionBuffer,
                                         previewSize, 0, m_scalarWindow);
    if (m_diagnostics->enabled.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(m_diagnostics->mutex);
        m_diagnostics->conversion.add(elapsedUs(conversionStarted, DiagnosticClock::now()));
    }
    refreshImageView();
}

void ImageViewBackend::requestNativeTile(
    const QRect& sourceRect,
    const QSize& presentationSize,
    const bool forceRender)
{
    if (m_installingImageGeometry || m_sourceReplacementPending || !m_nativeTilesActive
        || ((!m_nativeSourceImage || !m_nativeSourceImage->isValid()) && !m_rangeHoverFrame)
        || !sourceRect.isValid()
        || !presentationSize.isValid())
    {
        return;
    }

    NativeTileScheduler::Request request;
    request.plan = interactivePresentationPlan(m_sourcePlan);
    if (m_sourcePlan.decoder == Decoder::Range) {
        request.rangeSource = m_rangeHoverFrame;
        request.rangeChannel = m_rangeHoverChannel;
        request.rangeOptions = m_rangeDisplayOptions;
        request.rangeEpoch = m_rangeConversionEpoch;
        request.lengthUnit = m_lengthDisplayUnit;
        request.sourceRect = sourceRect.intersected(QRect(QPoint(), m_displayLogicalSize));
    } else {
        request.source = *m_nativeSourceImage;
        request.sourceRect = normalizedNativeTileRect(request.source, request.plan, sourceRect);
    }
    // Convert at most one output sample per aligned source pixel. Qt enlarges
    // the raster with nearest sampling; viewport zoom/DPR must not multiply tile storage.
    request.presentationSize = alignedTilePresentationSize(
        presentationSize, sourceRect, request.sourceRect);
    request.colorView = m_colorView;
    request.colorView.scalarAutoRange=m_scalarWindow.scalarAutoRange;
    request.colorView.scalarMinimum=m_scalarWindow.scalarMinimum;
    request.colorView.scalarMaximum=m_scalarWindow.scalarMaximum;
    request.sourceSerial = m_nativeSourceSerial;
    const auto viewport = m_widget->viewportState();
    request.capturePixelValues = std::min(std::abs(viewport.sourceToViewport[0]),
        std::abs(viewport.sourceToViewport[4])) >= ImageViewWidget::kPixelLabelMinimumCellPixels;
    if (m_sourcePlan.decoder != Decoder::Range)
        request.rasterCoverage = m_nativeRasterCoverage;
    if (!request.sourceRect.isValid())
    {
        return;
    }
    const std::uint64_t revision = takeTarget();
    request.conversionRevision = revision;
    if (!m_tileScheduler.request(std::move(request), sourceRect, forceRender))
    {
        m_widget->discardConversion(revision);
        return;
    }
}

void ImageViewBackend::setRangeFrame(const RangeFrame& frame, const RangeFrameChannel channel)
{
    setRangeFrame(
        frame.isValid() ? std::make_shared<const RangeFrame>(frame) : nullptr,
        channel);
}

void ImageViewBackend::setRangeFrame(
    std::shared_ptr<const RangeFrame> sharedFrame,
    const RangeFrameChannel channel)
{
    const PresentationMutation mutation(*this);
    m_sourceReplacementPending = false;
    static const RangeFrame kEmptyFrame;
    const RangeFrame& frame = sharedFrame != nullptr ? *sharedFrame : kEmptyFrame;
    const bool wasRange = bool(m_rangeHoverFrame);
    const QSize previousSize = m_displayLogicalSize;
    m_nativeSourceImage.reset();
    m_nativeRasterCoverage.reset();
    m_nativeImageContent = GraphicsContentKind::Unspecified;
    m_sourcePixelText.clear();
    m_displayLogicalSize = frame.isValid() ? QSize(frame.width, frame.height) : QSize();
    if (!frame.isValid()) { clearData(); return; }
    ++m_nativeSourceSerial;
    m_tileScheduler.dropPending(NativeTileScheduler::DropReason::Superseded);
    if (!wasRange) {
        cancelPresentationWork(NativeTileScheduler::DropReason::Superseded);
        m_viewTransform.clear();
        m_tileScheduler.forgetDisplayed();
        m_colorView = ColorLayerCatalog::defaultViewForModel(ColorLayerModel::RGB);
    }
    m_rangeHoverFrame = std::move(sharedFrame);
    m_sourcePlan = ImageDisplayPlan::resolveRange(m_colorView);
    // Keep the displayed tile's captured labels until its replacement commits.
    if (!m_nativeTileDisplayed)
        m_widget->setPixelValueProvider({});
    if (channel != m_rangeHoverChannel)
    {
        m_tileScheduler.invalidate(NativeTileScheduler::DropReason::StaleDiscarded);
        m_resolvedRangeOptions.reset();
    }
    m_rangeHoverChannel = channel;
    m_nativeHoverProviderInstalled = false;
    m_widget->setHoverTextProvider([this](const QPoint& pixel)
    {
        return m_sourcePlan.hover == Hover::Range ? rangeHoverText(pixel) : QString();
    });

    // Apply physical aspect ratio (yScale / xScale)
    const qreal aspect = frame.hasAffinePhysicalXY()
        ? std::hypot(frame.xRowStep, frame.yScale) / std::hypot(frame.xScale, frame.yColumnStep)
        : (frame.hasUniformPhysicalXY() ? (frame.yScale / frame.xScale) : 1.0);
    m_widget->setPixelAspectRatio(aspect);

    if (!m_nativeTilesActive) activateNativeTiles();
    else {
        if (previousSize != m_displayLogicalSize) {
            m_tileScheduler.invalidate(NativeTileScheduler::DropReason::Superseded);
            m_widget->beginTiledContent(m_displayLogicalSize);
        }
        requestNativeTile(m_widget->visibleLogicalRect(),
                          m_widget->presentationSizeFor(m_widget->visibleLogicalRect()));
    }
    m_widget->republishHover();
}

void ImageViewBackend::setColorView(const ImageColorView view)
{
    const ImageColorView previousView = m_colorView;
    m_colorView = view;
    m_colorView.scalarAutoRange=m_scalarWindow.scalarAutoRange;
    m_colorView.scalarMinimum=m_scalarWindow.scalarMinimum;
    m_colorView.scalarMaximum=m_scalarWindow.scalarMaximum;

    if (m_nativeSourceImage)
        m_sourcePlan = ImageDisplayPlan::resolve(*m_nativeSourceImage, m_colorView);
    else if (m_rangeHoverFrame)
        m_sourcePlan = ImageDisplayPlan::resolveRange(m_colorView);

    const bool useTiles = m_rangeHoverFrame || (m_nativeSourceImage
        && selectNativeRenderingPath() == ImageRenderingPolicy::Path::NativeTile);
    if (useTiles != m_nativeTilesActive)
    {
        if (useTiles)
            activateNativeTiles();
        else
            deactivateNativeTiles();
        return;
    }

    if (m_nativeTilesActive)
    {
        // The crop conversion applies the selected channels. A subset must not
        // fall back to a full-frame convert.
        m_tileScheduler.invalidate(NativeTileScheduler::DropReason::StaleDiscarded);
        requestNativeTile(
            m_widget->visibleLogicalRect(),
            m_widget->presentationSizeFor(m_widget->visibleLogicalRect()),
            true);
        return;
    }

    const bool nativeMonoWindow = m_nativeSourceImage && m_sourcePlan.stage == Stage::MonoWindow;
    if (m_nativeSourceImage && !nativeMonoWindow)
        m_viewTransform.setSourceImage(m_viewTransform.sourceImage(), m_sourcePlan);
    else if (!m_nativeSourceImage)
        m_viewTransform.setView(m_colorView);
    const ImageColorView nextView = nativeMonoWindow ? m_sourcePlan.view : m_viewTransform.view();
    if (m_nativeSourceImage && !ColorLayerCatalog::sameView(m_colorView, nextView))
        m_sourcePlan = ImageDisplayPlan::resolve(*m_nativeSourceImage, nextView);
    m_colorView = nextView;
    if (previousView.model == nextView.model
        && previousView.mask == nextView.mask
        && previousView.monoShift == nextView.monoShift
        && previousView.monoWindowBits == nextView.monoWindowBits)
    {
        return;
    }

    if (nativeMonoWindow)
        m_viewTransform.setNativeSourceImage(*m_nativeSourceImage, interactivePresentationPlan(m_sourcePlan), m_nativeConversionBuffer,
                                             m_viewTransform.sourceImage().size(), 0, m_scalarWindow);

    if (m_rangeHoverFrame != nullptr)
    {
        m_widget->setHoverSourceImage(m_viewTransform.sourceImage());
        installDisplayedWidgetImage(m_viewTransform.displayImage(), QSize());
        return;
    }

    refreshImageView();
}

void ImageViewBackend::setRangeDisplayOptions(const RangeImageDisplayOptions& options)
{
    if (m_rangeDisplayOptions == options) return;
    m_rangeDisplayOptions = options;
    ++m_rangeConversionEpoch;
    m_resolvedRangeOptions.reset();
    m_tileScheduler.invalidate(NativeTileScheduler::DropReason::StaleDiscarded);
    if (m_rangeHoverFrame != nullptr)
    {
        std::shared_ptr<const RangeFrame> frame = m_rangeHoverFrame;
        setRangeFrame(std::move(frame), m_rangeHoverChannel);
    }
}

void ImageViewBackend::resetRangeDisplayState()
{
    m_tileScheduler.invalidate(NativeTileScheduler::DropReason::StaleDiscarded);
    ++m_rangeConversionEpoch;
    m_resolvedRangeOptions.reset();
}

void ImageViewBackend::setAnalysisAvailabilityCallback(std::function<bool()> callback)
{
    m_widget->setAnalysisAvailabilityCallback(std::move(callback));
}

void ImageViewBackend::setLineProfileLine(const std::uint64_t lineProfileId, const QLine& line)
{
    m_widget->setLineProfileLineFromExternal(lineProfileId, line);
}

void ImageViewBackend::setActiveAnalysisRegion(const std::uint64_t regionId)
{
    m_widget->setActiveAnalysisRegion(regionId);
}

void ImageViewBackend::clearData()
{
    const PresentationMutation mutation(*this);
    cancelTargetObservations();
    cancelPresentationWork(NativeTileScheduler::DropReason::Cancelled);
    m_tileScheduler.forgetDisplayed();
    m_sourcePixelText.clear();
    m_rangeHoverFrame = nullptr;
    resetRangeDisplayState();
    m_viewTransform.clear();
    m_sourcePlan = {};
    m_colorView = {};
    m_nativeSourceImage.reset();
    m_nativeRasterCoverage.reset();
    m_nativeImageContent = GraphicsContentKind::Unspecified;
    m_nativeFullResolutionBuffer = QImage();
    m_displayLogicalSize = QSize();
    clearHoverProvider();
    m_widget->setHoverSourceImage(QImage());
    m_widget->setImage(QImage());
    m_widget->setPixelAspectRatio(1.0);
}

void ImageViewBackend::releaseDisplayBuffers()
{
    const PresentationMutation mutation(*this);
    cancelPresentationWork(NativeTileScheduler::DropReason::Cancelled);
    m_tileScheduler.forgetDisplayed();
    m_viewTransform.clear();
    m_nativeConversionBuffer = QImage();
    m_nativeFullResolutionBuffer = QImage();
    m_widget->setHoverSourceImage(QImage());
    m_widget->releaseDisplayBuffers();
}

void ImageViewBackend::resetView(const GraphicsDisplayOptions& options)
{
    if (options.fitOnUpdate)
    {
        m_widget->setFitMode(true);
    }
    else
    {
        m_widget->resetZoom();
    }
}

void ImageViewBackend::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    const bool unitChanged = m_lengthDisplayUnit != options.lengthDisplayUnit;
    m_lengthDisplayUnit = options.lengthDisplayUnit;
    if (unitChanged && m_rangeHoverFrame)
        requestNativeTile(m_widget->visibleLogicalRect(),
                          m_widget->presentationSizeFor(m_widget->visibleLogicalRect()), true);
    const bool scalarChanged=m_scalarWindow.scalarAutoRange!=options.imageScalarAutoRange
        || m_scalarWindow.scalarMinimum!=options.imageScalarMinimum || m_scalarWindow.scalarMaximum!=options.imageScalarMaximum;
    m_scalarWindow.scalarAutoRange=options.imageScalarAutoRange;
    m_scalarWindow.scalarMinimum=options.imageScalarMinimum; m_scalarWindow.scalarMaximum=options.imageScalarMaximum;
    m_colorView.scalarAutoRange=options.imageScalarAutoRange;
    m_colorView.scalarMinimum=options.imageScalarMinimum; m_colorView.scalarMaximum=options.imageScalarMaximum;
    if(scalarChanged && m_nativeSourceImage && m_sourcePlan.decoder == Decoder::WideScalar) {
        if(m_nativeTilesActive) requestNativeTile(m_widget->visibleLogicalRect(),m_widget->presentationSizeFor(m_widget->visibleLogicalRect()),true);
        else {
            refreshNativePreview();
        }
    }
    if (options.fitOnUpdate && hasDisplayableImage())
    {
        m_widget->setFitMode(true);
    }
}

QString ImageViewBackend::statusSummary() const
{
    const QImage& image = !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
    if (image.isNull())
    {
        return tr("No 2D frame");
    }

    const QSize logicalSize = m_displayLogicalSize.isValid() ? m_displayLogicalSize : image.size();
    return graphicsEngineImageSizeSummary(logicalSize);
}

ImageColorView ImageViewBackend::colorView() const noexcept
{
    return m_colorView;
}

QString ImageViewBackend::colorViewText() const
{
    const QImage& image = !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
    if (image.isNull())
    {
        return m_viewTransform.viewText();
    }

    if (m_nativeSourceImage.has_value() && m_nativeSourceImage->isValid())
    {
        if (m_sourcePlan.declaredMonoStatusBits != 0U)
            return tr("Mono %1").arg(m_sourcePlan.declaredMonoStatusBits);
        return nativeImageFormatText();
    }

    if (!m_viewTransform.hasViewControls())
    {
        return imageFormatSummary(image);
    }

    if (m_viewTransform.view().model == ColorLayerModel::Mono)
    {
        return tr("Mono %1").arg(image.depth());
    }

    return tr("%1 %2")
        .arg(m_viewTransform.viewText())
        .arg(image.depth());
}

QString ImageViewBackend::nativeImageFormatText() const
{
    return m_nativeSourceImage.has_value()
        ? graphicsImageFormatName(*m_nativeSourceImage)
        : QString();
}

bool ImageViewBackend::canReadDisplayedSourceAt(const QPoint& pixel) const
{
    if (m_widget->image().isNull()) return false;
    if (!m_nativeTilesActive) return true;

    // The result retains only its raster and bounded text labels, not its source.
    // Read the current original only when the scheduler has accepted that very
    // source at the queried pixel. During installation, or outside the accepted
    // rectangle (where an older fallback tile may be painted), it is unconfirmed.
    return m_nativeTileDisplayed
        && m_tileScheduler.acceptingConversionRevision() == 0U
        && m_tileScheduler.displayedSourceSerial() == m_nativeSourceSerial
        && m_tileScheduler.displayedRect().contains(pixel);
}

QString ImageViewBackend::nativeHoverText(const QPoint& pixel) const
{
    if (!m_nativeSourceImage.has_value()) return {};
    if (!canReadDisplayedSourceAt(pixel))
        return tr("X%1 Y%2 | Unavailable").arg(pixel.x()).arg(pixel.y());
    return ImageHoverSampler::nativeHoverText(*m_nativeSourceImage, m_sourcePlan, pixel,
        m_viewTransform.sourceImage(), ImageHoverSampler::rasterCoverageView(m_nativeRasterCoverage),
        m_nativeImageContent);
}

ColorLayerModel ImageViewBackend::colorLayerModel() const
{
    return m_colorView.model;
}

bool ImageViewBackend::hasColorLayerView() const
{
    return m_colorView.model == ColorLayerModel::Mono
        ? m_colorView.monoSourceBits > 8U
        : m_colorView.model != ColorLayerModel::Source;
}

QString ImageViewBackend::imageFormatSummary(const QImage& image) const
{
    if (!m_sourcePixelText.isEmpty())
    {
        return m_sourcePixelText;
    }

    if (m_rangeHoverFrame != nullptr && m_rangeHoverFrame->isValid())
    {
        return tr("Range2D %1").arg(rangeChannelName());
    }

    QString colorFormat;
    switch (image.pixelFormat().colorModel())
    {
    case QPixelFormat::RGB:
        colorFormat = QStringLiteral("RGB");
        break;
    case QPixelFormat::BGR:
        colorFormat = QStringLiteral("BGR");
        break;
    case QPixelFormat::Indexed:
        colorFormat = QStringLiteral("Indexed");
        break;
    case QPixelFormat::Grayscale:
        colorFormat = QStringLiteral("Grayscale");
        break;
    case QPixelFormat::CMYK:
        colorFormat = QStringLiteral("CMYK");
        break;
    case QPixelFormat::HSL:
        colorFormat = QStringLiteral("HSL");
        break;
    case QPixelFormat::HSV:
        colorFormat = QStringLiteral("HSV");
        break;
    case QPixelFormat::YUV:
        colorFormat = QStringLiteral("YUV");
        break;
    case QPixelFormat::Alpha:
        colorFormat = QStringLiteral("Alpha");
        break;
    default:
        colorFormat = QStringLiteral("Unknown");
        break;
    }

    if (image.pixelFormat().colorModel() == QPixelFormat::Grayscale)
    {
        return tr("Mono %1").arg(image.depth());
    }

    if (image.format() == QImage::Format_Indexed8)
    {
        return tr("Mono %1").arg(image.depth());
    }

    const int channelCount = image.pixelFormat().channelCount();
    if (channelCount > 0)
    {
        return tr("%1 %2").arg(colorFormat).arg(image.depth());
    }

    return tr("%1").arg(colorFormat);
}

QString ImageViewBackend::rangeHoverText(const QPoint& pixel) const
{
    if (!canReadDisplayedSourceAt(pixel))
        return tr("X%1 Y%2 | Unavailable").arg(pixel.x()).arg(pixel.y());
    return ImageHoverSampler::rangeHoverText(
        m_rangeHoverFrame.get(), m_rangeHoverChannel, m_lengthDisplayUnit, pixel);
}

QString ImageViewBackend::rangeChannelName() const
{
    return ImageHoverSampler::rangeChannelName(m_rangeHoverFrame.get(), m_rangeHoverChannel);
}

bool ImageViewBackend::hasDisplayableImage() const
{
    return m_nativeTilesActive || !m_widget->image().isNull();
}

bool ImageViewBackend::nativeTileDisplayed() const noexcept
{
    return m_nativeTileDisplayed;
}

bool ImageViewBackend::fitSamplingDisplayed() const noexcept
{
    if (m_rangeHoverFrame && m_widget->isFitMode() && m_nativeTileDisplayed)
        return m_widget->image().size() != m_displayLogicalSize;
    if (!m_nativeSourceImage.has_value()
        || !m_nativeSourceImage->isValid()
        || !m_widget->isFitMode())
    {
        return false;
    }

    // Orange marks a real conversion downsample. Direct formats such as Mono8
    // ignore the Fit size and keep the full frame; the view only scales it.
    const auto& layout = m_sourcePlan.tile;
    if (layout.componentBits <= 0 || layout.componentCount <= 0)
    {
        return false;
    }

    const QImage& raster = m_widget->image();
    return !m_nativeTileDisplayed && !raster.isNull() && raster.size() != m_displayLogicalSize;
}

QRect ImageViewBackend::displayedNativeTileRect() const noexcept
{
    return m_nativeTileDisplayed ? m_tileScheduler.displayedRect() : QRect();
}

void ImageViewBackend::setNativeTileDisplayed(const bool displayed)
{
    if (m_nativeTileDisplayed == displayed)
    {
        return;
    }

    m_nativeTileDisplayed = displayed;
    emit nativeTileDisplayedChanged(displayed);
}

std::optional<GraphicsImage> ImageViewBackend::analysisSourceNativeImage() const
{
    if (m_nativeSourceImage.has_value() && m_nativeSourceImage->isValid())
    {
        return m_nativeSourceImage;
    }

    return std::nullopt;
}

std::optional<RangeFrameChannel> ImageViewBackend::analysisRangeChannel() const noexcept
{
    if (m_rangeHoverFrame == nullptr)
    {
        return std::nullopt;
    }
    return m_rangeHoverChannel;
}

qreal ImageViewBackend::zoomPercent() const noexcept
{
    return m_widget->zoomPercent();
}

void ImageViewBackend::setDiagnosticsEnabled(const bool enabled)
{
    if (m_diagnostics->enabled.exchange(enabled, std::memory_order_acq_rel) == enabled)
    {
        return;
    }
    if (enabled)
    {
        std::lock_guard<std::mutex> lock(m_diagnostics->mutex);
        m_diagnostics->conversion = {};
    }
    m_widget->setDiagnosticsEnabled(enabled);
    m_tileScheduler.setDiagnosticsEnabled(enabled);
}

GraphicsDiagnosticTiming ImageViewBackend::diagnosticConversionTiming() const
{
    std::lock_guard<std::mutex> lock(m_diagnostics->mutex);
    return m_diagnostics->conversion;
}

GraphicsDiagnosticTiming ImageViewBackend::diagnosticPaintTiming() const
{
    return m_widget->diagnosticPaintTiming();
}

GraphicsDiagnosticTiming ImageViewBackend::diagnosticTileConversionTiming() const
{
    return m_tileScheduler.diagnosticConversionTiming();
}

ImageViewWidget* ImageViewBackend::widget() const noexcept
{
    return m_widget;
}

QVector<AnalysisRegion> ImageViewBackend::analysisRegions() const
{
    return m_widget->analysisRegionGeometry();
}

QAction* ImageViewBackend::actionZoomIn() const noexcept
{
    return m_widget->actionZoomIn();
}

QAction* ImageViewBackend::actionZoomOut() const noexcept
{
    return m_widget->actionZoomOut();
}

QAction* ImageViewBackend::actionOriginal() const noexcept
{
    return m_widget->actionOriginal();
}

QAction* ImageViewBackend::actionFit() const noexcept
{
    return m_widget->actionFit();
}

QImage ImageViewBackend::renderedSourceImage() const
{
    GraphicsSaveProfiler::StageTimer saveStage("image.renderedSource");
    if (m_nativeSourceImage && m_nativeSourceImage->isValid())
    {
        ImageDisplayTransform transform;
        transform.setNativeSourceImage(*m_nativeSourceImage, m_sourcePlan, m_nativeFullResolutionBuffer,
                                       {}, 0, m_scalarWindow);
        return transform.displayImage();
    }
    ImageDisplayTransform transform;
    const QImage image = fullResolutionSourceImage();
    if (m_sourcePlan.decoder == Decoder::Range)
        transform.setSourceImage(image, m_sourcePlan);
    else
    {
        transform.setSourceImage(image);
        transform.setView(m_colorView);
    }
    return transform.displayImage();
}

GraphicsSaveImageSource ImageViewBackend::saveImageSource() const
{
    GraphicsSaveImageSource source;
    if (m_nativeSourceImage && m_nativeSourceImage->isValid())
    {
        source.kind = GraphicsSaveImageKind::NativeImage;
        source.nativeImage = *m_nativeSourceImage;
        source.scalarWindow = m_scalarWindow;
        source.colorView = m_colorView;
        return source;
    }
    if (m_rangeHoverFrame)
    {
        source.kind = GraphicsSaveImageKind::RangeFrameSource;
        source.rangeFrame = m_rangeHoverFrame;
        source.rangeChannel = m_rangeHoverChannel;
        source.rangeOptions = m_rangeDisplayOptions.scalarRangeMode == ScalarRangeMode::FirstFrame
            && m_resolvedRangeOptions ? *m_resolvedRangeOptions : m_rangeDisplayOptions;
        source.colorView = m_colorView;
        return source;
    }
    const QImage image = !m_viewTransform.sourceImage().isNull()
        ? m_viewTransform.sourceImage() : m_widget->image();
    if (!image.isNull())
    {
        source.kind = GraphicsSaveImageKind::QImageSource;
        source.sourceImage = image;
        source.colorView = m_colorView;
    }
    return source;
}

QImage ImageViewBackend::fullResolutionSourceImage() const
{
    if (m_rangeHoverFrame) {
        RangeFrameImageConverter converter;
        const auto& options = m_rangeDisplayOptions.scalarRangeMode == ScalarRangeMode::FirstFrame
            && m_resolvedRangeOptions ? *m_resolvedRangeOptions : m_rangeDisplayOptions;
        return converter.convert(*m_rangeHoverFrame, m_rangeHoverChannel, options);
    }
    return !m_viewTransform.sourceImage().isNull()
        ? m_viewTransform.sourceImage()
        : m_widget->image();
}

void ImageViewBackend::refreshImageView()
{
    m_rangeHoverFrame = nullptr;
    if (m_nativeSourceImage)
    {
        installNativeHoverProvider();
        m_widget->setPixelValueProvider([this](const QPoint& pixel) {
            return m_nativeSourceImage
                ? ImageHoverSampler::nativePixelValueText(*m_nativeSourceImage, m_sourcePlan, pixel,
                    ImageHoverSampler::rasterCoverageView(m_nativeRasterCoverage)) : QString();
        });
    }
    else
    {
        clearHoverProvider();
        m_widget->setHoverSourceImage(m_viewTransform.sourceImage());
    }
    const QPointer<ImageViewBackend> self(this);
    const bool installingGeometry = std::exchange(m_installingImageGeometry, true);
    installDisplayedWidgetImage(m_viewTransform.displayImage(), m_displayLogicalSize);
    if (self)
        m_installingImageGeometry = installingGeometry;
}

void ImageViewBackend::installDisplayedWidgetImage(const QImage& displayImage, const QSize logicalSize)
{
    if (displayImage.isNull())
    {
        m_widget->setImage(displayImage, logicalSize);
        return;
    }
    const bool wasFitSampled = fitSamplingDisplayed();
    const std::uint64_t revision = takeTarget();
    const QPointer<ImageViewBackend> self(this);
    m_widget->setImageWithRasterCoverage(displayImage, logicalSize, revision,
        m_nativeSourceImage && m_sourcePlan.decoder != Decoder::Jpeg
            && m_sourcePlan.decoder != Decoder::Range
            ? presentationCoverage(m_nativeRasterCoverage) : nullptr);
    if (self && wasFitSampled != fitSamplingDisplayed())
        emit fitSamplingDisplayedChanged();
}

void ImageViewBackend::completePresentationWaiters()
{
    // Moving an empty deque allocates on libstdc++, so leave the steady path untouched.
    if (m_presentationCompletions.empty())
    {
        return;
    }
    auto completions = std::move(m_presentationCompletions);
    m_presentationCompletions.clear();
    for (auto& completion : completions)
    {
        m_widget->whenPresented(std::move(completion));
    }
}

void ImageViewBackend::beginPresentationMutation()
{
    if (m_presentationMutationDepth++ != 0)
    {
        return;
    }
    takePresentationWaiters();
}

void ImageViewBackend::endPresentationMutation(const bool unwinding)
{
    if (--m_presentationMutationDepth != 0)
    {
        return;
    }
    if (unwinding)
    {
        // The body did not settle. Return the taken batch ahead of any waiters registered
        // during the attempt so the next settled mutation drains them in registration order.
        // This runs while unwinding, so it must not throw: an empty destination swaps
        // without allocating. If insertion has to allocate and that fails, the taken batch
        // is dropped instead of being partially restored.
        if (m_presentationCompletions.empty())
        {
            m_deferredPresentationCompletions.swap(m_presentationCompletions);
            return;
        }
        try
        {
            m_presentationCompletions.insert(
                m_presentationCompletions.begin(),
                std::make_move_iterator(m_deferredPresentationCompletions.begin()),
                std::make_move_iterator(m_deferredPresentationCompletions.end()));
        }
        catch (...)
        {
            // Drop what could not be moved; unwinding favours termination avoidance.
        }
        m_deferredPresentationCompletions.clear();
        return;
    }
    // Moving an empty deque allocates on libstdc++, so the common path stays allocation-free.
    if (m_deferredPresentationCompletions.empty())
    {
        return;
    }
    auto completions = std::move(m_deferredPresentationCompletions);
    m_deferredPresentationCompletions.clear();
    const QPointer<ImageViewBackend> self(this);
    for (auto completion = completions.begin(); completion != completions.end(); ++completion)
    {
        if (!self)
        {
            return;
        }
        if (!*completion)
        {
            continue;
        }
        try
        {
            (*completion)();
        }
        catch (...)
        {
            // Keep this batch's remaining waiters ahead of later registrations, then let
            // the exception reach the mutating caller. A waiter that destroyed the backend
            // leaves nothing to restore; a restore that fails to allocate drops the
            // remaining batch and must not replace the original exception.
            if (self)
            {
                try
                {
                    m_presentationCompletions.insert(
                        m_presentationCompletions.begin(),
                        std::make_move_iterator(completion + 1),
                        std::make_move_iterator(completions.end()));
                }
                catch (...)
                {
                    // Drop what could not be moved; the caller still sees the waiter failure.
                }
            }
            throw;
        }
    }
}

void ImageViewBackend::takePresentationWaiters()
{
    Q_ASSERT(m_presentationMutationDepth > 0);
    m_viewportRefreshTimer->stop();
    // The outermost take swaps storage, so a replacement that moves waiters allocates
    // nothing; both standard libraries implement deque swap without allocating.
    if (m_deferredPresentationCompletions.empty())
    {
        m_deferredPresentationCompletions.swap(m_presentationCompletions);
        return;
    }
    for (auto& completion : m_presentationCompletions)
    {
        m_deferredPresentationCompletions.push_back(std::move(completion));
    }
    m_presentationCompletions.clear();
}

void ImageViewBackend::cancelPresentationWork(const NativeTileScheduler::DropReason reason)
{
    m_sourceReplacementPending = false;
    takePresentationWaiters();
    setNativeTileDisplayed(false);
    m_nativeTilesActive = false;
    m_adaptiveFullFrame = false;
    m_tileScheduler.invalidate(reason);
}
