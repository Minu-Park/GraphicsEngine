#pragma once

#include "GraphicsEngineExport.h"

#include "graphics/PresentationPaintCounters.h"
#include "engine/GraphicsSceneTypes.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/io/GraphicsSaveSnapshot.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QImage>
#include <QHash>
#include <QJsonObject>
#include <QPair>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVarLengthArray>
#include <QVector>
#include <QWidget>

#include <memory>
#include <optional>
#include <functional>
#include <deque>
#include <vector>

class QAction;
class QEvent;
class QGridLayout;
class QLabel;
class QTabBar;
class ImageViewBackend;
class ImageViewWidget;

class GRAPHICSENGINE_EXPORT MultiSourceImageBackend final : public QWidget
{
    Q_OBJECT

public:
    explicit MultiSourceImageBackend(QWidget* parent = nullptr);

    void setImage(const GraphicsImage& image, const QString& sourcePixelText = QString());
    /** Adds or replaces one named image source for the multi-source preview.
     * Copies only the exact image's resolved coverage metadata, if supplied,
     * alongside its existing payload revision.
     */
    void setImage(const GraphicsImage& image,
                  const QString& sourceId,
                  const QString& sourceTitle,
                  const QString& sourcePixelText = QString(),
                  const std::optional<GraphicsRasterCoverageView>& coverage = std::nullopt,
                  GraphicsContentKind content = GraphicsContentKind::Unspecified);
    /** Completes after selected visible payloads convert/paint, or their display is cancelled. */
    void whenPresented(std::function<void()> completion);
    [[nodiscard]] std::uint64_t targetSerial(const QString& pageId) const;
    void observeTarget(const QString& pageId, std::uint64_t serial, graphics::SourceContributionTracker::TargetObserver observer);
    void cancelTargetObservations();
    /** Cancels only one page's pending target observations, leaving sibling pages untouched. */
    void cancelTargetObservations(const QString& pageId);
    /** Observation only: shared with every present and future source view. */
    void setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters);
    void setSourceSlotIndex(const QString& sourceId, std::size_t slotIndex);
    void reserveContributionSlots(std::size_t slotCount);
    void removeSource(const QString& sourceId);
    /**
     * @brief A 2D page detached from its host for transfer to another host (#854 F3).
     * @details Move-only RAII owner of the moved page widget: the destructor deletes the page
     * only while it is still unattached (no parent), so reparenting into a destination host's
     * view host (see `attachSourcePage`) transfers Qt ownership and disarms the deletion. All
     * logical payload state moves by shared/optional alias with zero payload or ROI copy.
     */
    struct DetachedImagePage
    {
        QString id;
        QString title;
        QPointer<QWidget> page = nullptr;
        QLabel* titleLabel = nullptr;
        ImageViewBackend* backend = nullptr;
        std::optional<GraphicsImage> latestNativeImage;
        ImageHoverSampler::RasterCoverageSnapshotPtr latestRasterCoverage;
        GraphicsContentKind latestImageContent = GraphicsContentKind::Unspecified;
        std::optional<ImageColorView> colorView;
        std::shared_ptr<const RangeFrame> latestRangeFrame;
        RangeFrameChannel latestRangeChannel = RangeFrameChannel::Range;
        QString latestSourcePixelText;
        bool presentationDirty = false;
        bool gridOnly = false;
        std::size_t sourceSlotIndex = graphics::PresentationPaintCounters::kInvalidSlotIndex;

        DetachedImagePage() = default;
        DetachedImagePage(const DetachedImagePage&) = delete;
        DetachedImagePage& operator=(const DetachedImagePage&) = delete;
        DetachedImagePage(DetachedImagePage&& other) noexcept
            : id(std::move(other.id)),
              title(std::move(other.title)),
              page(other.page),
              titleLabel(other.titleLabel),
              backend(other.backend),
              latestNativeImage(std::move(other.latestNativeImage)),
              latestRasterCoverage(std::move(other.latestRasterCoverage)),
              latestImageContent(other.latestImageContent),
              colorView(other.colorView),
              latestRangeFrame(std::move(other.latestRangeFrame)),
              latestRangeChannel(other.latestRangeChannel),
              latestSourcePixelText(std::move(other.latestSourcePixelText)),
              presentationDirty(other.presentationDirty),
              gridOnly(other.gridOnly),
              sourceSlotIndex(other.sourceSlotIndex)
        {
            other.page = nullptr;
            other.titleLabel = nullptr;
            other.backend = nullptr;
        }
        DetachedImagePage& operator=(DetachedImagePage&& other) noexcept
        {
            if (this != &other)
            {
                if (page != nullptr && page->parentWidget() == nullptr)
                {
                    delete page.data();
                }
                id = std::move(other.id);
                title = std::move(other.title);
                page = other.page;
                titleLabel = other.titleLabel;
                backend = other.backend;
                latestNativeImage = std::move(other.latestNativeImage);
                latestRasterCoverage = std::move(other.latestRasterCoverage);
                latestImageContent = other.latestImageContent;
                colorView = other.colorView;
                latestRangeFrame = std::move(other.latestRangeFrame);
                latestRangeChannel = other.latestRangeChannel;
                latestSourcePixelText = std::move(other.latestSourcePixelText);
                presentationDirty = other.presentationDirty;
                gridOnly = other.gridOnly;
                sourceSlotIndex = other.sourceSlotIndex;
                other.page = nullptr;
                other.titleLabel = nullptr;
                other.backend = nullptr;
            }
            return *this;
        }
        ~DetachedImagePage()
        {
            if (page != nullptr && page->parentWidget() == nullptr)
            {
                delete page.data();
            }
        }
    };
    /**
     * @brief Detaches one named 2D page intact for transfer to another host (#854 F3).
     * @details Refuses the retained default page and unknown ids. The page keeps its ROIs,
     * viewport, color/range state and shared payload backing; only its departing-host
     * observations and signal wiring are torn down, and its deferred completions drain after
     * the departing host's selection and layout are consistent again.
     */
    /**
     * @brief Phase-B settlement state of one taken page (#864 internal transfer seam).
     * @details Move-only carrier between `takeSourcePage` phase A (zero callbacks, state
     * already detached) and `settleTakenSourcePage` phase B (active-source repair,
     * layout rebuild, observation cancellation and deferred-completion drain). Not a
     * public ABI surface: only the owning Presentation Host transfer code names it.
     */
    struct TakenPageSettlement
    {
        QPointer<ImageViewBackend> backend = nullptr;
        std::deque<std::function<void()>> deferredCompletions;
        bool activeChanged = false;

        TakenPageSettlement() = default;
        TakenPageSettlement(const TakenPageSettlement&) = delete;
        TakenPageSettlement& operator=(const TakenPageSettlement&) = delete;
        TakenPageSettlement(TakenPageSettlement&&) noexcept = default;
        TakenPageSettlement& operator=(TakenPageSettlement&&) noexcept = default;
    };
    [[nodiscard]] std::optional<DetachedImagePage> takeSourcePage(const QString& sourceId,
                                                                  TakenPageSettlement* deferredSettlement = nullptr);
    /**
     * @brief Attaches a detached 2D page intact to this host (#854 F3).
     * @details Refuses an incomplete page, the retained default id, and a duplicate id. The
     * page is reparented into this host's view host, its signals and event filters are
     * reinstalled, and a valid payload is marked dirty so the destination presents it without
     * resetting zoom, pan, ROIs or the resolved FirstFrame pin.
     */
    bool attachSourcePage(DetachedImagePage&& detached);
    [[nodiscard]] bool hasSourcePage(const QString& sourceId) const;
    void setActiveSource(const QString& sourceId);
    [[nodiscard]] QString activeSource() const;
    /** @brief Copies populated pages in the same order and filter used by the tabs/grid. */
    [[nodiscard]] std::vector<Graphics2DPageState> pageStates() const;
    /** @brief Reports the existing multiple-source layout control availability. */
    [[nodiscard]] bool sourceLayoutAvailable() const;
    void setSourceLayout(GraphicsSourceLayout layout);
    [[nodiscard]] GraphicsSourceLayout sourceLayout() const noexcept;

    /** One attached logical data tab supplied by the Presentation Host (#854 F2b). */
    struct AttachedTab
    {
        QString tabId;
        QString title;
    };
    /**
     * @brief Switches the backend to Presentation-Host management (#854 F2b).
     * @details The host owns the layout preference and effective presentation; this
     * backend only renders the attached tab list and Grid cells the host supplies.
     * Layout requests from the toolbar action or `setSourceLayout()` are reported
     * through `sourceLayoutPreferenceRequested()` instead of being applied locally.
     */
    void setHostManaged(bool managed);
    /** Replaces the attached-tab strip content (all logical tabs, strip order) and active tab. */
    void setAttachedTabs(const QVector<AttachedTab>& tabs, const QString& activeTabId);
    /**
     * @brief Enables per-tab Detach/Close buttons on eligible attached tabs (#844).
     * @details The host supplies eligibility (placement installed, originating host,
     *          Tabs, not viewport-only); this backend additionally requires a visible
     *          Tabs strip with at least two attached tabs. Buttons are created only on
     *          the cold strip-sync path, never per frame.
     */
    void setAttachedTabActionsEnabled(bool enabled);
    /**
     * @brief Shows or moves the drag-attach ghost preview tab (#890).
     * @details Inserts a disabled, empty-text placeholder tab at logical
     *          @p insertIndex (`0 .. attachedTabs.size()`) showing @p title at
     *          ~40% opacity, owned by @p ownerTag. While active the strip
     *          counts `attachedTabs.size() + 1` bar tabs, real tab `i` sits at
     *          bar index `i + 1` when `i >= insertIndex`, per-tab Detach/Close
     *          buttons rebind to those exact bar indices, tab reordering is
     *          disabled, and a hidden (0/1-tab) strip previews temporarily.
     *          Repeating the same `(ownerTag, title, insertIndex)` is a no-op.
     */
    void setAttachDragGhost(const QString& ownerTag, const QString& title, int insertIndex);
    /**
     * @brief Removes the drag-attach ghost if @p ownerTag owns it (#890).
     * @details An empty @p ownerTag clears any active ghost. Real action
     *          buttons rebind to their unshifted bar indices, drag mode is
     *          restored, and a 0/1-tab strip hides again with zero height.
     */
    void clearAttachDragGhost(const QString& ownerTag = QString());
    /** @brief True while a drag-attach ghost preview tab is shown (#890). */
    [[nodiscard]] bool hasAttachDragGhost() const noexcept;
    /** @brief Logical ghost insert index (`0 .. attachedTabs.size()`), or -1 while inactive (#890). */
    [[nodiscard]] int attachDragGhostIndex() const noexcept;
    /**
     * @brief Logical drop index for a global drag position (#890).
     * @details Counts real (non-ghost) tabs whose tab-rect center lies left of
     *          the pointer in the tab bar, giving natural ghost-width
     *          hysteresis; `-1` without a tab bar.
     */
    [[nodiscard]] int attachDropIndexForGlobalPos(const QPoint& globalPos) const;
    /** Replaces the Grid cell backend pages in strip order; their count is the eligible count. */
    void setGridCells(const QStringList& cellPageIds);
    [[nodiscard]] int gridEligibleCount() const noexcept { return m_gridEligibleCount; }
    /** Sets the effective backend layout without emitting a preference request. */
    void setEffectiveLayout(GraphicsSourceLayout layout);
    /** Ensures a backend page that only participates as a Grid cell for a 3D-anchored tab. */
    void setGridOnlyPage(const QString& pageId, const QString& title);
    [[nodiscard]] bool hasAnyDisplayableImage() const;
    [[nodiscard]] QWidget* sourceControlsWidget() const noexcept;
    void setSourceControlsAllowed(bool allowed);
    /** @brief Reapplies Tabs/Grid source-control visibility without rebuilding pages. */
    void syncSourceControlsVisibility();
    void setSourceControlsSuppressed(bool suppressed);
    /** @brief Retains current sources while suspending hidden display conversion. */
    void setPresentationEnabled(bool enabled);
    /**
     * @brief Suspends display conversion while the owning viewer is hidden.
     *
     * Payloads, page order and selection keep updating; only conversion is deferred. Resuming
     * presents each visible page that changed while suspended, once, and nothing else.
     */
    void setPresentationSuspended(bool suspended);
    /**
     * @brief Applies the active 2D page's latest payload now when a hidden viewer deferred it.
     *
     * For explicit commands, queries and exports only, never per frame.
     */
    void materializeActivePage();
    /** @brief Filters visible pages by payload kind without discarding retained resources. */
    void setRangeSourcesVisible(bool ranges);
    /** Pre-registers stable source order and titles before payload arrival. */
    void setSources(const QVector<QPair<QString, QString>>& sources);
    /** Starts an ID-keyed frame update without presenting intermediate sources. */
    void beginSourceUpdate(const QString& preferredActiveSourceId);
    /** Removes missing sources, restores the preferred source, and schedules one presentation pass. */
    void endSourceUpdate();

    void setRangeFrame(const RangeFrame& frame, RangeFrameChannel channel);
    /** Adds or replaces one named range resource for the multi-resource preview. */
    void setRangeFrame(const RangeFrame& frame,
                       RangeFrameChannel channel,
                       const QString& sourceId,
                       const QString& sourceTitle);
    /**
     * @brief Adds or replaces one named range resource without copying it.
     * @param frame Shared immutable frame retained by the source view; null or
     *        invalid clears that source's range payload.
     */
    void setRangeFrame(std::shared_ptr<const RangeFrame> frame,
                       RangeFrameChannel channel,
                       const QString& sourceId,
                       const QString& sourceTitle);
    void setRangeDisplayOptions(const RangeImageDisplayOptions& options);
    /** Applies range options to one page only; the stored options still seed new pages. */
    void setRangeDisplayOptions(const RangeImageDisplayOptions& options, const QString& sourceId);
    /** Changes the displayed range channel without copying retained range payloads. */
    void setRangeChannel(RangeFrameChannel channel);
    /** Changes one page's displayed range channel only. */
    void setRangeChannel(RangeFrameChannel channel, const QString& sourceId);
    /** Drops one page's converted display buffers while preserving its logical view state. */
    void releaseDisplayBuffers(const QString& sourceId);
    void resetRangeDisplayState();
    void setColorView(ImageColorView view);
    /**
     * @brief Supplies the current result-panel state to every source view.
     * @param callback Returns true when an analysis result can be cleared.
     */
    void setAnalysisAvailabilityCallback(std::function<bool()> callback);
    void setLineProfileLine(const QString& sourceId, std::uint64_t lineProfileId, const QLine& line);
    /** Compatibility path for callers that intentionally target the active source. */
    void setLineProfileLine(std::uint64_t lineProfileId, const QLine& line);
    void setActiveAnalysisRegion(const AnalysisRegionKey& regionKey);
    void clearData();
    void resetView(const GraphicsDisplayOptions& options);
    void setDisplayOptions(const GraphicsDisplayOptions& options);
    /** Applies display options to one page only; the stored options still seed new pages. */
    void setDisplayOptions(const GraphicsDisplayOptions& options, const QString& sourceId);
    /** Save source of the active page; materializes its latest payload when presentation is deferred. */
    [[nodiscard]] GraphicsSaveImageSource saveImageSource();

    [[nodiscard]] QString statusSummary() const;
    [[nodiscard]] ImageColorView colorView() const noexcept;
    [[nodiscard]] QString colorViewText() const;
    [[nodiscard]] ColorLayerModel colorLayerModel() const;
    [[nodiscard]] bool hasColorLayerView() const;
    /**
     * @brief Reports whether the active source has current or pending image data.
     * @note Pending images count before the deferred presentation timer applies them.
     */
    [[nodiscard]] bool hasDisplayableImage() const;
    /**
     * @brief Reports whether the active source has a completed native tile displayed.
     * @return True only for the active source's accepted native-tile presentation.
     */
    [[nodiscard]] bool nativeTileDisplayed() const noexcept;
    [[nodiscard]] bool fitSamplingDisplayed() const noexcept;
    /** Full-resolution rendered export of the active source. */
    [[nodiscard]] QImage renderedSourceImage();
    /** Returns the active source's native payload when one is available. */
    [[nodiscard]] std::optional<GraphicsImage> analysisSourceNativeImage() const;
    /** Returns the displayed RangeFrame field, when applicable. */
    [[nodiscard]] std::optional<RangeFrameChannel> analysisRangeChannel() const noexcept;
    [[nodiscard]] qreal zoomPercent() const noexcept;
    /** Returns the preserved 2D viewport state of one live source page without switching the active page. */
    [[nodiscard]] std::optional<Graphics2DViewportState> viewportStateForSource(const QString& sourceId) const;

    /** The active page's view for an explicit command; materializes the page if its presentation is deferred. */
    [[nodiscard]] ImageViewWidget* widget();
    /** Enables bounded conversion and paint timing on every source backend. */
    void setDiagnosticsEnabled(bool enabled);
    /** Returns the active source backend timing summary. */
    [[nodiscard]] QJsonObject diagnosticTiming() const;
    /** @brief Returns a copy of one source's committed analysis geometry. */
    [[nodiscard]] QVector<AnalysisRegion> analysisRegions(const QString& sourceId) const;
    [[nodiscard]] QAction* actionZoomIn() const noexcept;
    [[nodiscard]] QAction* actionZoomOut() const noexcept;
    [[nodiscard]] QAction* actionOriginal() const noexcept;
    [[nodiscard]] QAction* actionFit() const noexcept;
    [[nodiscard]] QAction* sourceLayoutAction() const noexcept;

signals:
    void analysisRequestCreated(AnalysisRequest request);
    /** @brief Requests removal of all retained analysis results. */
    void analysisResultsClearRequested();
    void lineProfileRemoved(AnalysisRegionKey regionKey);
    /** Reports committed ROI geometry with its stable source identity. */
    void analysisRegionChanged(AnalysisRegion region);
    /** Reports ROI removal with its stable source identity. */
    void analysisRegionRemoved(AnalysisRegionKey regionKey);
    void hoverInfoChanged(const QString& text);
    void zoomChanged(qreal zoomPercent);
    void activeSourceChanged(const QString& sourceId);
    // Emitted after the active backend, rather than only its latest-frame
    // mailbox, has received a deferred image presentation.
    void activeImagePresented();
    /** Reports native-tile display changes from the active source backend. */
    void nativeTileDisplayedChanged(bool displayed);
    void fitSamplingDisplayedChanged();
    void multiSourceAvailabilityChanged(bool available);
    /** Reports a hosted tab-strip activation by opaque tab ID (#854 F2b). */
    void attachedTabActivated(const QString& tabId);
    /** Reports a per-tab Detach request for the exact opaque tab ID (#844). */
    void attachedTabDetachRequested(const QString& tabId);
    /**
     * @brief Reports a completed strip reorder as tab IDs in their new order (#843).
     * @details Emitted once when a tab drag released inside the strip settles;
     *          intermediate `QTabBar::tabMoved` shifts during the drag never emit.
     */
    void attachedTabStripReordered(const QStringList& tabIdsInOrder);
    /** Reports a per-tab Close request for the exact opaque tab ID (#844). */
    void attachedTabCloseRequested(const QString& tabId);
    /** Reports an explicit user/API layout choice while host-managed (#854 F2b). */
    void sourceLayoutPreferenceRequested(GraphicsSourceLayout layout);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct SourceEntry
    {
        QString id;
        QString title;
        QPointer<QWidget> page;
        QLabel* titleLabel = nullptr;
        QPointer<QWidget> titleLabelGuard;
        ImageViewBackend* backend = nullptr;
        QPointer<QWidget> backendGuard;
        std::optional<GraphicsImage> latestNativeImage;
        ImageHoverSampler::RasterCoverageSnapshotPtr latestRasterCoverage;
        GraphicsContentKind latestImageContent = GraphicsContentKind::Unspecified;
        // Source-local display preferences survive inactive-backend payload release.
        std::optional<ImageColorView> colorView;
        // Shared with the source backend so a QVector reallocation or entry
        // reset cannot invalidate the frame used for hover and redisplay.
        std::shared_ptr<const RangeFrame> latestRangeFrame;
        RangeFrameChannel latestRangeChannel = RangeFrameChannel::Range;
        QString latestSourcePixelText;
        bool presentationDirty = false;
        /** True for a 3D-anchored tab's own page: shown only as a Grid cell (#854 F2b). */
        bool gridOnly = false;
        std::size_t sourceSlotIndex = graphics::PresentationPaintCounters::kInvalidSlotIndex;
        // Unique per-entry identity, stamped by both `createPage()` and
        // `attachSourcePage()` so every entry (created or attached) carries a
        // non-zero generation that no replacement entry can reuse.
        std::uint64_t entryGeneration = 0;
        // Incremented whenever this entry's payload changes (`setImage`,
        // `setRangeFrame`, `resetSourcePayload`, channel/color updates, attach
        // when dirty, ...), so a reentrant replacement of the same surviving
        // entry during `applyLatestPayload()` is never mistaken for the payload
        // that was being applied and its `presentationDirty` is preserved.
        std::uint64_t payloadGeneration = 0;
        // Completion for a deferred payload transfers to that payload's conversion/paint.
        std::deque<std::function<void()>> deferredCompletions;

        [[nodiscard]] bool hasLiveWidgets() const noexcept
        {
            return page != nullptr && backendGuard != nullptr
                && static_cast<const void*>(backend) == static_cast<const void*>(backendGuard.data());
        }
        [[nodiscard]] bool hasLiveTitleLabel() const noexcept
        {
            return titleLabelGuard != nullptr
                && static_cast<const void*>(titleLabel) == static_cast<const void*>(titleLabelGuard.data());
        }
        [[nodiscard]] ImageViewBackend* liveBackend() const noexcept
        {
            return (backendGuard != nullptr
                    && static_cast<const void*>(backend) == static_cast<const void*>(backendGuard.data()))
                ? backend
                : nullptr;
        }
        [[nodiscard]] QLabel* liveTitleLabel() const noexcept
        {
            return hasLiveTitleLabel() ? titleLabel : nullptr;
        }
    };

    /**
     * @brief One page whose pending work is being settled.
     *
     * A removed page is detached in phase A, hidden after the retained default clear, then deleted
     * after its backend and waiters settle. The hide cannot run in phase A because `hideEvent`
     * completes view paint waiters synchronously. The retained default page keeps its identity and
     * widget: `page` stays null and `retainedDefault` marks the backend clear that must run first.
     */
    struct RetiredPage
    {
        QPointer<QWidget> page;
        QPointer<ImageViewBackend> backend;
        std::deque<std::function<void()>> completions;
        bool retainedDefault = false;
    };

    friend class GraphicsViewer;
    /**
     * @brief Phase B of `takeSourcePage` (#864): repairs the active selection, rebuilds
     * the layout, then cancels the taken page's observations and drains its deferred
     * completions exactly once, even if this host is destroyed mid-settlement.
     */
    void settleTakenSourcePage(TakenPageSettlement&& settlement);
    /** True when the multi-source strip and its controls are both actually visible. */
    [[nodiscard]] bool isSourceStripVisible() const noexcept;

    std::shared_ptr<graphics::PresentationPaintCounters> m_paintCounters;
    QHash<QString, std::size_t> m_sourceSlotIndices;
    bool m_hostManaged = false;
    bool m_attachedTabActionsEnabled = false;
    /** Per-tab Detach/Close button containers in strip order (#844); empty while ineligible. */
    QVector<QPointer<QWidget>> m_attachedTabActionWidgets;
    /** In-flight strip tab drag (#843): pressed tab, origin point and cancellation. */
    QString m_dragTabId;
    QPoint m_dragPressPos;
    bool m_tabDragActive = false;
    /** From the drag's release until its queued settlement runs; activation and the stored order still wait. */
    bool m_tabDragSettling = false;
    /** The drag ended before its release (cancel, lost release, deactivation); a late bar release only restores. */
    bool m_tabDragEndedEarly = false;
    bool m_tabDragOutside = false;
    std::uint64_t m_tabDragGeneration = 0;
    /** Host-managed tab the user selected during a movable-strip drag; activation is deferred to release settlement. */
    QString m_pendingActivatedTabId;
    /** True while the application-wide drag-cancel observer is installed (only during a strip drag). */
    bool m_tabDragCancelObserver = false;
    QVector<AttachedTab> m_attachedTabs;
    QString m_activeAttachedTabId;
    /**
     * @brief Active drag-attach ghost preview (#890).
     * @details While true, `m_tabBar` holds `m_attachedTabs.size() + 1` tabs:
     *          the ghost (empty tab data, disabled) at logical
     *          `m_attachGhostIndex`, real tabs shifted behind it. Only the drag
     *          owner named by `m_attachGhostOwnerTag` may clear or move it.
     */
    bool m_attachGhostActive = false;
    QString m_attachGhostOwnerTag;
    QString m_attachGhostTitle;
    int m_attachGhostIndex = 0;
    QPointer<QWidget> m_attachGhostWidget;
    QPointer<QLabel> m_attachGhostLabel;
    QStringList m_gridCellPageIds;
    int m_gridEligibleCount = 0;
    std::uint64_t m_nextEntryGeneration = 0;

    SourceEntry* source(const QString& sourceId);
    const SourceEntry* source(const QString& sourceId) const;
    /** Exact page lookup: the page's backend, or null when the page does not exist. */
    ImageViewBackend* pageBackend(const QString& pageId);
    const ImageViewBackend* pageBackend(const QString& pageId) const;
    /** Stamps the owning page id on one analysis payload; identity only, no selection effect. */
    void qualifyAnalysisRegion(AnalysisRegion& region, const QString& pageId) const;
    SourceEntry& ensureSource(const QString& sourceId, const QString& title);
    /** Creates one source page for an already-normalized id: widget, title label, backend and wiring. */
    SourceEntry& createPage(const QString& id, const QString& title);
    /**
     * Phase A for a removed page: cancels its target observations, records the pending payload
     * as cancelled, moves its deferred completions, and detaches the page from the source vector
     * and layout. No completion callback runs here; phase B clears the retained default backend
     * before hiding the page, so its view waiters settle after that clear.
     */
    RetiredPage retireSourcePage(qsizetype index);
    /**
     * Phase A for the retained default page: records the pending payload as cancelled and moves
     * its deferred completions. Identity, position and slot index stay; the payload is reset.
     * Its backend clear runs before every other phase B callback, so a reinstall that happens
     * after it survives and is presented by the normal scheduled path.
     */
    RetiredPage retireDefaultSourcePage();
    /**
     * Phase B: clears the retained default backend first, hides detached pages, clears the other
     * retired backends (draining backend waiters), drains the moved completions, then deletes the
     * detached pages. Reentrant callbacks may destroy anything collected here, so each object is
     * guarded by a QPointer and `this` is re-checked. A reinstall triggered by
     * `ImageViewBackend::clearData()`'s own waiter drain is the documented remaining window,
     * pre-existing and owned by ImageViewBackend.
     */
    void settleRetiredPages(std::vector<RetiredPage>& retired);
    /** Drops one entry's retained payload, pixel text and dirty state; the page itself stays. */
    void resetSourcePayload(SourceEntry& entry);
    /** True when the entry holds a valid native image or a valid range frame. */
    [[nodiscard]] bool hasValidPayload(const SourceEntry& entry) const;
    /** Active page entry; the retained default page is the fallback when the active id has no entry. */
    SourceEntry* activeEntry();
    const SourceEntry* activeEntry() const;
    ImageViewBackend* activeBackend();
    const ImageViewBackend* activeBackend() const;
    QVector<SourceEntry*> displayableSources();
    QVector<const SourceEntry*> displayableSources() const;
    /**
     * Layout-membership rule for one page: a valid payload matching the current display filter,
     * or the backend's displayed conversion fallback. Single authority consumed by the layout,
     * selection fallback, pageStates and sourceLayoutAvailable.
     */
    [[nodiscard]] bool isDisplayable(const SourceEntry& entry) const;
    /** True when the active page keeps its selection (displayable, or still populated while 2D presentation and controls are hidden). */
    [[nodiscard]] bool retainsActiveSelection(const SourceEntry& entry) const;
    /** Pages the attached layout shows: eligible pages, or the default page as the explicit fallback. */
    QVector<SourceEntry*> layoutPages();
    /** Repairs a missing or ineligible active page to the first layout page; never emits. */
    void repairActiveSelection(const QVector<SourceEntry*>& pages);
    /** Applies page geometry, controls and selectors for one layout page set. */
    void arrangeLayoutPages(const QVector<SourceEntry*>& pages);
    /**
     * Applies the entry's latest payload; returns false and keeps it dirty while presentation is off.
     * Snapshots `(id, entryGeneration, payloadGeneration)` plus the live backend before any
     * callback-producing call, settles every moved completion exactly once, then re-resolves the
     * entry and clears `presentationDirty` only when that exact entry, payload and backend
     * survived. Callers must never touch a pre-call `SourceEntry` after it returns.
     */
    bool applyLatestPayload(SourceEntry& entry, bool force = false);
    [[nodiscard]] bool presentationActive() const noexcept { return m_presentationEnabled && !m_presentationSuspended; }
    /** True when the attached layout presents this page: every Grid page, or the active Tabs page. */
    [[nodiscard]] bool presentsPage(const QString& id) const noexcept;
    /** True when a presented page still has pending presentation work (a dirty payload). */
    [[nodiscard]] bool hasPendingPresentation(const SourceEntry& entry) const noexcept;
    /** True when any page the layout presents still has pending presentation work. */
    [[nodiscard]] bool hasPendingPresentations() const;
    /** True when any completion waits for a deferred presentation. */
    [[nodiscard]] bool hasDeferredPresentationCompletions() const;
    void schedulePresentation();
    void presentPendingImages();
    [[nodiscard]] int presentationIntervalMs() const;
    void releaseInactiveImageBackends();
    void connectBackend(SourceEntry& entry);
    void rebuildLayout();
    void restoreHoverUnderPointer();
    void synchronizeSelectors(const QVector<SourceEntry*>& visibleSources);
    /** Rebuilds the hosted tab strip from the attached-tab list supplied by the host. */
    void syncAttachedTabStripSelectors();
    /** Installs/removes the application-wide Escape/deactivation observer for an in-flight strip drag (#843). */
    void setTabDragCancelObserver(bool observing);
    /** Ends an in-flight strip drag without storing an order and restores the logical order (#843). */
    void endTabDragWithoutSettling();
    /** Queues a rebuild of the strip from the logical attached-tab order. */
    void queueTabStripRestore();
    /** Creates or removes per-tab Detach/Close buttons to match current eligibility (#844, cold path). */
    void refreshAttachedTabActionButtons();
    /** Deletes every per-tab Detach/Close button container without touching tab content. */
    void clearAttachedTabActionButtons();
    /** Enables tab-bar drag (reorder + drag-out Detach) exactly while the hosted strip allows it (#843). */
    void updateTabBarDragMode();
    /** Current strip order as opaque tab IDs, read back from the tab bar widgets (ghost skipped, #890). */
    [[nodiscard]] QStringList tabBarTabIdsInOrder() const;
    /** Bar index of real tab `i` while a drag ghost shifts the tail (#890). */
    [[nodiscard]] int attachGhostBarIndexFor(int realIndex) const noexcept;
    /** Builds the faded ghost preview widget with title label and glyph placeholders (#890). */
    [[nodiscard]] QWidget* createAttachGhostWidget(const QString& title);
    /** Detaches the ghost widget/tab without deleting the widget (#890). */
    void removeAttachGhostTab();
    /** Activates the frame layout when source-controls visibility actually changed. */
    void activateSourceControlsParentLayout(bool wasHidden);
    void synchronizeActiveActions();
    void activate(const QString& sourceId);
    /** Releases the outgoing page's displayed data when a Tabs activation leaves it. */
    void releaseOutgoingTabsPage(const SourceEntry& outgoing, const SourceEntry& incoming);
    void notePendingPayloadDropped(
        const SourceEntry& entry,
        graphics::PresentationPaintCounters::ContributionOutcome outcome) const noexcept;
    /**
     * @brief Settles one presentation pass's detached waiters against its backends.
     * @details `completions` are the waiters detached at pass entry; waiters registered
     * reentrantly during the pass stay in `m_presentationCompletions` for the next pass.
     * An empty backend list cancels the pass waiters plus every entry-deferred waiter.
     */
    void completePendingPresentations(const QVarLengthArray<QPointer<ImageViewBackend>, 8>& presentedBackends,
                                      std::vector<std::function<void()>> completions);
    /** Collects every page the current source update did not replace for phase A retirement. */
    void withdrawUnupdatedSourcePages(std::vector<RetiredPage>& retired);
    /** Collects the retained default page when the update produced no payload for it. */
    void resetUnupdatedDefaultPage(std::vector<RetiredPage>& retired);
    /** Resolves the post-update active source and schedules its presentation. */
    void resolveUpdatedActiveSource();

    QVector<SourceEntry> m_sources;
    QString m_activeSourceId;
    GraphicsSourceLayout m_sourceLayout = GraphicsSourceLayout::Tabs;
    GraphicsDisplayOptions m_displayOptions;
    RangeImageDisplayOptions m_rangeDisplayOptions;
    QAction* m_actionZoomIn = nullptr;
    QAction* m_actionZoomOut = nullptr;
    QAction* m_actionOriginal = nullptr;
    QAction* m_actionFit = nullptr;
    QAction* m_sourceLayoutAction = nullptr;
    QTabBar* m_tabBar = nullptr;
    QWidget* m_sourceControls = nullptr;
    QWidget* m_viewHost = nullptr;
    QGridLayout* m_viewLayout = nullptr;
    QTimer* m_presentationTimer = nullptr;
    std::optional<bool> m_rangeSourcesVisible;
    bool m_sourceControlsAllowed = true;
    bool m_sourceControlsSuppressed = false;
    bool m_presentationEnabled = true;
    bool m_presentationSuspended = false;
    bool m_hasMultipleSources = false;
    bool m_sourceUpdateActive = false;
    bool m_diagnosticsEnabled = false;
    bool m_layoutApplied = false;
    QStringList m_appliedVisibleSourceIds;
    QString m_appliedActiveSourceId;
    GraphicsSourceLayout m_appliedLayout = GraphicsSourceLayout::Tabs;
    bool m_appliedSourceControlsAllowed = true;
    QString m_preferredActiveSourceId;
    QSet<QString> m_updatedSourceIds;
    std::function<bool()> m_analysisAvailabilityCallback;
    std::deque<std::function<void()>> m_presentationCompletions;
};
