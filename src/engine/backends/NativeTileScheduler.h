#pragma once

#include "data/GraphicsImageReader.h"

/**
 * @file NativeTileScheduler.h
 * @brief Schedules native viewport-tile conversions for the 2D backend.
 */

#include <GraphicsEngine/GraphicsFrame.h>
#include "data/GraphicsResourceHandle.h"
#include "graphics/data/GraphicsLengthDisplayUnit.h"
#include "engine/backends/ImageDisplayPlan.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/GraphicsDiagnostics.h"
#include "engine/GraphicsSceneTypes.h"
#include "engine/range/RangeFrameImageConverter.h"
#include "graphics/PresentationPaintCounters.h"

#include <QFutureWatcher>
#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>
#include <QThreadPool>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <functional>
#include <optional>

class QObject;

/**
 * @brief Converts native image and organized-range viewport tiles off the GUI thread, one at a time.
 *
 * @details At most one conversion runs, with one pending slot where the
 *          latest request wins. A request already covered by the displayed or
 *          pending tile at the same scale, view, and source is dropped. A
 *          result is offered to the accept callback only while its generation
 *          and source revision are current; invalidate() makes every earlier request stale.
 *          A job remains active through its GUI completion callbacks, so
 *          requests from those callbacks use the same pending slot.
 *          All calls and callbacks run on the GUI thread; the worker only
 *          converts a private copy of the request. Range scans share one worker-only
 *          range cache and stop cooperatively after invalidation or destruction.
 */
class NativeTileScheduler final
{
public:
    /** One tile conversion. */
    struct Request
    {
        /** Native source; shares the caller's pixel storage. */
        /** What is converted, and the image whose values the pixel labels show. */
        GraphicsImageHandle source;
        GraphicsImageHandle original;
        /** Shared immutable report metadata of the same source's displayed
         * raster and captured labels; owns no frame or pixel storage.
         */
        ImageHoverSampler::RasterCoverageSnapshotPtr rasterCoverage;
        /** Organized source alternative; source measurements remain immutable. */
        GraphicsRangeHandle rangeSource;
        RangeFrameChannel rangeChannel = RangeFrameChannel::Range;
        RangeImageDisplayOptions rangeOptions;
        std::uint64_t rangeEpoch = 0;
        GraphicsLengthDisplayUnit lengthUnit = GraphicsLengthDisplayUnit::Automatic;
        /** Tile-aligned source rectangle, from normalizedNativeTileRect(). */
        QRect sourceRect;
        QSize presentationSize;
        ImageColorView colorView;
        ImageDisplayPlan::Plan plan;
        /** Identifies the source frame; set by the caller. */
        std::uint64_t sourceSerial = 0;
        /** Capture bounded raw labels when source cells are large enough to show text. */
        bool capturePixelValues = false;
        /** Conversion contribution tracking revision allocated on GUI submission. */
        std::uint64_t conversionRevision = 0;
    };

    using DropReason = graphics::PresentationPaintCounters::ContributionOutcome;
    using DropRevision = std::function<void(std::uint64_t revision, DropReason reason)>;

    /** A tile-local text snapshot that retains no source frame storage. */
    using PixelValues = std::function<QString(const QPoint&)>;

    /**
     * Offers a converted tile for display.
     * @param pixelValues Raw-label text from the same source revision as the image.
     * @return True when the tile was shown, which makes it the displayed tile.
     */
    using AcceptTile = std::function<bool(const QImage& image, const QRect& sourceRect, PixelValues pixelValues)>;

    /**
     * @param context Receives the finished notification; must outlive this object.
     * @param accept Called on the GUI thread with each current, non-null result.
     * @param shown Called after an accepted tile became the displayed tile.
     * @param idle Called when a finished conversion leaves nothing pending.
     * @param rangeMapped Publishes resolved mapping only for a current source.
     * @param currentSourceSerial GUI-thread source authority, including replacements
     *        that have not yet requested another tile; empty for a fixed source.
     */
    NativeTileScheduler(QObject* context,
                        AcceptTile accept,
                        std::function<void()> shown,
                        std::function<void()> idle,
                        std::function<void(const RangeImageDisplayOptions&)> rangeMapped = {},
                        std::function<std::uint64_t()> currentSourceSerial = {});
    ~NativeTileScheduler();
    NativeTileScheduler(const NativeTileScheduler&) = delete;
    NativeTileScheduler& operator=(const NativeTileScheduler&) = delete;

    /**
     * @brief Requests a tile that covers @p visibleRect.
     * @param request Conversion to run; its generation is assigned here.
     * @param visibleRect Source area the view needs; a displayed or pending
     *        tile that already contains it is reused unless @p forceRender.
     */
    bool request(Request request, const QRect& visibleRect, bool forceRender);

    void setDropRevisionCallback(DropRevision callback) { m_dropRevision = std::move(callback); }
    [[nodiscard]] std::uint64_t acceptingConversionRevision() const noexcept { return m_acceptingRevision; }
    /** Metadata of the exact converted tile during its existing acceptance callback. */
    [[nodiscard]] const ImageHoverSampler::RasterCoverageSnapshotPtr& acceptingRasterCoverage() const noexcept
    {
        return m_acceptingRasterCoverage;
    }

    /** @brief Makes every earlier request stale and drops the pending one. */
    void invalidate(DropReason reason = DropReason::Cancelled);
    /** @brief Drops the pending request without making the running one stale. */
    void dropPending(DropReason reason = DropReason::Superseded);
    /** @brief Forgets the displayed tile, so the next request always converts. */
    void forgetDisplayed();

    /** @brief Reports whether a conversion is running or pending. */
    [[nodiscard]] bool busy() const;
    /** @brief Returns the source rectangle of the last accepted tile. */
    [[nodiscard]] QRect displayedRect() const noexcept;
    /** Reports the accepted tile revision so raw overlays cannot label an older display. */
    [[nodiscard]] std::optional<std::uint64_t> displayedSourceSerial() const noexcept;
    /** Enables bounded conversion timing for the Debug diagnostic path. */
    void setDiagnosticsEnabled(bool enabled);
    /** Returns the bounded tile-conversion timing. */
    [[nodiscard]] GraphicsDiagnosticTiming diagnosticConversionTiming() const;

private:
    friend class ImageViewBackendRoiTests;
    struct Job
    {
        Request request;
        std::uint64_t generation = 0;
    };

    struct Result
    {
        QImage image;
        PixelValues pixelValues;
        ImageHoverSampler::RasterCoverageSnapshotPtr rasterCoverage;
        Job job;
        RangeImageDisplayOptions rangeOptions;
        bool convertedRange = false;
    };

    void start(Job job);
    void handleFinished();
    [[nodiscard]] static bool covers(const Job& job, const Job& candidate, const QRect& visibleRect);

    AcceptTile m_accept;
    std::function<void()> m_shown;
    std::function<void()> m_idle;
    std::function<void(const RangeImageDisplayOptions&)> m_rangeMapped;
    std::function<std::uint64_t()> m_currentSourceSerial;
    DropRevision m_dropRevision;
    DropReason m_invalidationReason = DropReason::Cancelled;
    std::uint64_t m_acceptingRevision = 0;
    ImageHoverSampler::RasterCoverageSnapshotPtr m_acceptingRasterCoverage;
    /** Runs on the worker before a conversion; only a test sets it. */
    std::function<void()> m_beforeConversionForTest;
    struct RangeState
    {
        RangeFrameImageConverter converter;
        std::uint64_t epoch = 0;
    };
    // Only the serialized worker jobs access this state, never the GUI thread.
    std::shared_ptr<RangeState> m_rangeState = std::make_shared<RangeState>();
    std::shared_ptr<std::atomic<bool>> m_activeCancellation;
    std::optional<Job> m_pending;
    std::uint64_t m_generation = 0;
    std::optional<Job> m_displayed;
    // A job remains active until its GUI finished handler and callbacks settle.
    bool m_active = false;
    struct DiagnosticState
    {
        mutable std::mutex mutex;
        GraphicsDiagnosticTiming conversion;
        std::atomic<bool> enabled{false};
    };
    std::shared_ptr<DiagnosticState> m_diagnostics = std::make_shared<DiagnosticState>();
    // Declared last: the watcher is destroyed first, so no finished signal
    // arrives during destruction; the pool destructor then waits for the job.
    QThreadPool m_pool;
    QFutureWatcher<Result> m_watcher;
};
