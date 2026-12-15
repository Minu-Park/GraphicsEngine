#include <QPointer>
#include "graphics/PresentationCompletion.h"
#include "MultiSourceImageBackend.h"

#include "engine/backends/ImageViewBackend.h"
#include "graphics/image/ImageViewWidget.h"

#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QGuiApplication>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QMetaObject>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QTabBar>
#include <QHBoxLayout>
#include <QToolButton>
#include <QScreen>
#include <QWindow>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace
{
const QString kDefaultSourceId = QStringLiteral("__default__");

QString normalizedSourceId(const QString& sourceId)
{
    const QString trimmed = sourceId.trimmed();
    return trimmed.isEmpty() ? kDefaultSourceId : trimmed;
}

QString defaultTitle(const QString& sourceId)
{
    return sourceId == kDefaultSourceId ? QObject::tr("Default") : sourceId;
}
}

MultiSourceImageBackend::MultiSourceImageBackend(QWidget* parent)
    : QWidget(parent)
{
    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setObjectName(QStringLiteral("GraphicsSourceRootLayout"));
    rootLayout->setProperty("layoutRole", "flush");

    m_sourceControls = new QWidget(this);
    m_sourceControls->setObjectName(QStringLiteral("GraphicsSourceControls"));
    auto* sourceControlsLayout = new QVBoxLayout(m_sourceControls);
    sourceControlsLayout->setObjectName(QStringLiteral("GraphicsSourceControlsLayout"));
    sourceControlsLayout->setProperty("layoutRole", "flush");

    m_tabBar = new QTabBar(m_sourceControls);
    m_tabBar->setObjectName(QStringLiteral("GraphicsSourceTabBar"));
    m_tabBar->setExpanding(false);
    m_tabBar->setUsesScrollButtons(true);
    m_tabBar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    // Strip drag tracking (#843) observes the bar's own input; the
    // application-wide observer exists only while a drag is in flight.
    m_tabBar->installEventFilter(this);
    sourceControlsLayout->addWidget(m_tabBar);

    // The glyph names the current layout: bottom tab strip for tabs, split frame for the grid.
    QIcon layoutIcon;
    layoutIcon.addFile(QStringLiteral(":/Resources/icon/layout-tabs-48.png"), QSize(), QIcon::Normal, QIcon::Off);
    layoutIcon.addFile(QStringLiteral(":/Resources/icon/layout-grid-48.png"), QSize(), QIcon::Normal, QIcon::On);
    m_sourceLayoutAction = new QAction(layoutIcon, tr("Grid view"), this);
    m_sourceLayoutAction->setObjectName(QStringLiteral("GraphicsSourceGridAction"));
    m_sourceLayoutAction->setToolTip(tr("Grid view when checked; tab view when unchecked"));
    m_sourceLayoutAction->setCheckable(true);
    m_sourceLayoutAction->setChecked(false);
    m_sourceLayoutAction->setVisible(false);

    m_viewHost = new QWidget(this);
    m_viewHost->setObjectName(QStringLiteral("GraphicsSourceViewHost"));
    m_viewLayout = new QGridLayout(m_viewHost);
    m_viewLayout->setObjectName(QStringLiteral("GraphicsSourceGridLayout"));
    m_viewLayout->setProperty("layoutRole", "flush");
    rootLayout->addWidget(m_viewHost, 1);

    m_presentationTimer = new QTimer(this);
    m_presentationTimer->setSingleShot(true);
    m_presentationTimer->setTimerType(Qt::PreciseTimer);
    connect(m_presentationTimer, &QTimer::timeout, this, &MultiSourceImageBackend::presentPendingImages);

    SourceEntry& defaultSource = ensureSource(kDefaultSourceId, tr("Default"));
    m_activeSourceId = defaultSource.id;

    // The default backend was just created by createPage() above, so its guarded
    // accessor returns the live backend here.
    ImageViewBackend* const defaultBackend = defaultSource.liveBackend();
    m_actionZoomIn = new QAction(defaultBackend->actionZoomIn()->icon(),
                                 defaultBackend->actionZoomIn()->text(),
                                 this);
    m_actionZoomOut = new QAction(defaultBackend->actionZoomOut()->icon(),
                                  defaultBackend->actionZoomOut()->text(),
                                  this);
    m_actionOriginal = new QAction(defaultBackend->actionOriginal()->icon(),
                                   defaultBackend->actionOriginal()->text(),
                                   this);
    m_actionFit = new QAction(defaultBackend->actionFit()->icon(),
                              defaultBackend->actionFit()->text(),
                              this);
    m_actionFit->setCheckable(true);
    connect(m_actionZoomIn, &QAction::triggered, this, [this]()
    {
        if (ImageViewBackend* const backend = activeBackend(); backend != nullptr)
            backend->actionZoomIn()->trigger();
    });
    connect(m_actionZoomOut, &QAction::triggered, this, [this]()
    {
        if (ImageViewBackend* const backend = activeBackend(); backend != nullptr)
            backend->actionZoomOut()->trigger();
    });
    connect(m_actionOriginal, &QAction::triggered, this, [this]()
    {
        if (ImageViewBackend* const backend = activeBackend(); backend != nullptr)
            backend->actionOriginal()->trigger();
    });
    connect(m_actionFit, &QAction::toggled, this, [this](const bool checked)
    {
        if (ImageViewBackend* const backend = activeBackend(); backend != nullptr)
            backend->actionFit()->setChecked(checked);
    });
    synchronizeActiveActions();

    connect(m_sourceLayoutAction, &QAction::toggled, this, [this](const bool checked)
    {
        const GraphicsSourceLayout requested = checked ? GraphicsSourceLayout::Grid : GraphicsSourceLayout::Tabs;
        if (m_hostManaged)
        {
            emit sourceLayoutPreferenceRequested(requested);
        }
        else
        {
            setSourceLayout(requested);
        }
    });
    connect(m_tabBar, &QTabBar::currentChanged, this, [this](const int index)
    {
        if (index < 0)
        {
            return;
        }
        if (m_hostManaged)
        {
            emit attachedTabActivated(m_tabBar->tabData(index).toString());
        }
        else
        {
            activate(m_tabBar->tabData(index).toString());
        }
    });

    rebuildLayout();
}

void MultiSourceImageBackend::setPaintCounters(std::shared_ptr<graphics::PresentationPaintCounters> counters)
{
    m_paintCounters = std::move(counters);
    for (auto& entry : m_sources)
        if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
            backend->setPaintCounters(m_paintCounters);
}

void MultiSourceImageBackend::setSourceSlotIndex(
    const QString& sourceId, const std::size_t slotIndex)
{
    const QString id = normalizedSourceId(sourceId);
    m_sourceSlotIndices.insert(id, slotIndex);
    if (SourceEntry* entry = source(id))
    {
        entry->sourceSlotIndex = slotIndex;
        if (ImageViewBackend* const backend = entry->liveBackend(); backend != nullptr)
        {
            backend->setSourceSlotIndex(slotIndex);
        }
    }
}

void MultiSourceImageBackend::reserveContributionSlots(const std::size_t slotCount)
{
    for (SourceEntry& entry : m_sources)
    {
        if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
        {
            backend->reserveContributionSlots(slotCount);
        }
    }
}

std::uint64_t MultiSourceImageBackend::targetSerial(const QString& pageId) const
{
    const ImageViewBackend* backend = pageBackend(pageId);
    return backend != nullptr ? backend->targetSerial() : 0U;
}

void MultiSourceImageBackend::observeTarget(const QString& pageId, std::uint64_t serial, graphics::SourceContributionTracker::TargetObserver observer)
{
    ImageViewBackend* backend = pageBackend(pageId);
    if (backend != nullptr) backend->observeTarget(serial, std::move(observer));
    else if (observer) observer(graphics::SourceContributionTracker::TargetState::StaleTarget);
}

void MultiSourceImageBackend::cancelTargetObservations()
{
    for (const auto& entry : m_sources)
        if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
            backend->cancelTargetObservations();
}

void MultiSourceImageBackend::cancelTargetObservations(const QString& pageId)
{
    if (ImageViewBackend* backend = pageBackend(pageId); backend != nullptr)
        backend->cancelTargetObservations();
}

bool MultiSourceImageBackend::presentsPage(const QString& id) const noexcept
{
    if (m_hostManaged && m_sourceLayout == GraphicsSourceLayout::Grid)
    {
        return m_gridCellPageIds.contains(id);
    }
    return m_sourceLayout == GraphicsSourceLayout::Grid || id == m_activeSourceId;
}

bool MultiSourceImageBackend::hasPendingPresentation(const SourceEntry& entry) const noexcept
{
    return entry.presentationDirty && presentsPage(entry.id);
}

bool MultiSourceImageBackend::hasPendingPresentations() const
{
    return std::any_of(m_sources.begin(), m_sources.end(), [this](const auto& entry)
    {
        return hasPendingPresentation(entry);
    });
}

bool MultiSourceImageBackend::hasDeferredPresentationCompletions() const
{
    return !m_presentationCompletions.empty()
        || std::any_of(m_sources.begin(), m_sources.end(), [](const auto& entry)
        {
            return !entry.deferredCompletions.empty();
        });
}

void MultiSourceImageBackend::whenPresented(std::function<void()> completion)
{
    if (!completion)
    {
        return;
    }

    const bool deferred = presentationActive() && hasPendingPresentations();
    if (m_presentationTimer->isActive() || deferred)
    {
        m_presentationCompletions.push_back(std::move(completion));
        return;
    }

    if (ImageViewBackend* const backend = activeBackend(); backend != nullptr)
    {
        backend->whenPresented(std::move(completion));
    }
    else if (completion)
    {
        // No live backend to present through: the display is cancelled, so the
        // waiter settles immediately instead of dereferencing a destroyed backend.
        completion();
    }
}

void MultiSourceImageBackend::setImage(const GraphicsImage& image, const QString& sourcePixelText)
{
    setImage(image, kDefaultSourceId, tr("Default"), sourcePixelText);
}

void MultiSourceImageBackend::setImage(const GraphicsImage& image,
                                       const QString& sourceId,
                                       const QString& sourceTitle,
                                       const QString& sourcePixelText)
{
    SourceEntry& entry = ensureSource(sourceId, sourceTitle);
    const bool wasDisplayable = isDisplayable(entry);
    const bool valid = image.isValid();
    notePendingPayloadDropped(
        entry,
        valid ? graphics::PresentationPaintCounters::ContributionOutcome::Superseded
              : graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
    if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
    {
        if (valid) backend->reserveTarget();
        else backend->cancelTargetObservations();
    }
    entry.latestNativeImage = valid ? std::optional<GraphicsImage>(image) : std::nullopt;
    entry.latestRangeFrame.reset();
    entry.latestSourcePixelText = valid ? sourcePixelText : QString();
    entry.presentationDirty = true;
    ++entry.payloadGeneration;
    if (m_sourceUpdateActive)
    {
        m_updatedSourceIds.insert(entry.id);
        return;
    }
    const QString entryId = entry.id;
    QPointer<MultiSourceImageBackend> self(this);
    const bool shouldActivate = valid && !retainsActiveSelection(*activeEntry())
        && !(m_hostManaged && m_sourceLayout == GraphicsSourceLayout::Grid);
    if (shouldActivate)
    {
        activate(entryId);
    }
    else
    {
        if (presentsPage(entryId))
        {
            schedulePresentation();
        }
        // schedulePresentation() may present synchronously and run completion
        // callbacks that destroy this host or replace the entry: re-resolve.
        if (!self)
        {
            return;
        }
        SourceEntry* const current = source(entryId);
        if (current != nullptr && wasDisplayable != isDisplayable(*current))
        {
            rebuildLayout();
        }
    }
}

void MultiSourceImageBackend::removeSource(const QString& sourceId)
{
    const QString id = normalizedSourceId(sourceId);
    for (qsizetype index = 0; index < m_sources.size(); ++index)
    {
        if (m_sources[index].id != id)
        {
            continue;
        }

        // Phase A: retire the page's state without running its completion callbacks.
        QPointer<MultiSourceImageBackend> self(this);
        std::vector<RetiredPage> retired;
        retired.reserve(1);
        if (id == kDefaultSourceId)
        {
            // The default page is retained: drop its payload and cancel its pending display.
            retired.push_back(retireDefaultSourcePage());
        }
        else
        {
            retired.push_back(retireSourcePage(index));
        }

        // Repair selection and rebuild the attached layout before any completion callback can
        // re-enter and observe the removed page or an invalidated source index.
        if (m_activeSourceId == id)
        {
            m_activeSourceId = layoutPages().front()->id;
            applyLatestPayload(*activeEntry());
            if (!self) return;
            emit activeSourceChanged(activeSource());
            if (!self) return;
        }
        rebuildLayout();
        if (!self) return;

        // Phase B: settle backend waiters, deferred completions, then delete the detached page.
        settleRetiredPages(retired);
        return;
    }
}

std::optional<MultiSourceImageBackend::DetachedImagePage>
MultiSourceImageBackend::takeSourcePage(const QString& sourceId, TakenPageSettlement* deferredSettlement)
{
    const QString id = normalizedSourceId(sourceId);
    if (id == kDefaultSourceId)
    {
        return std::nullopt;
    }
    qsizetype index = -1;
    for (qsizetype candidate = 0; candidate < m_sources.size(); ++candidate)
    {
        if (m_sources[candidate].id == id)
        {
            index = candidate;
            break;
        }
    }
    if (index < 0)
    {
        return std::nullopt;
    }

    // Phase A (#864): zero external callbacks before the page state is detached. The
    // backend itself is never cleared, so ROIs, zoom, pan, fitMode, colorView, range
    // channel/options and the resolved FirstFrame pin stay intact inside the moved page.
    // Observation cancellation and deferred-completion draining are deferred to phase B
    // (`settleTakenSourcePage`), after every host state below is already consistent.
    SourceEntry& entry = m_sources[index];
    std::deque<std::function<void()>> deferredCompletions = std::move(entry.deferredCompletions);
    entry.deferredCompletions.clear();
    ImageViewBackend* const backend = entry.liveBackend();
    if (backend != nullptr)
    {
        auto backendCompletions = backend->takePendingPresentationCompletions();
        for (auto& completion : backendCompletions)
        {
            deferredCompletions.push_back(std::move(completion));
        }
    }
    notePendingPayloadDropped(
        entry,
        graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);

    if (backend != nullptr)
    {
        disconnect(backend, nullptr, this, nullptr);
        backend->removeEventFilter(this);
    }
    QWidget* departingPage = entry.page.data();
    if (departingPage != nullptr)
    {
        // createPage() installed this host as event filter on the page and every child.
        departingPage->removeEventFilter(this);
        for (QObject* child : departingPage->findChildren<QObject*>())
        {
            child->removeEventFilter(this);
        }
        if (m_viewLayout != nullptr)
        {
            m_viewLayout->removeWidget(departingPage);
        }
    }

    DetachedImagePage detached;
    detached.id = std::move(entry.id);
    detached.title = std::move(entry.title);
    detached.page = entry.page;
    detached.titleLabel = entry.liveTitleLabel();
    detached.backend = backend;
    detached.latestNativeImage = std::move(entry.latestNativeImage);
    detached.colorView = entry.colorView;
    detached.latestRangeFrame = std::move(entry.latestRangeFrame);
    detached.latestRangeChannel = entry.latestRangeChannel;
    detached.latestSourcePixelText = std::move(entry.latestSourcePixelText);
    detached.presentationDirty = entry.presentationDirty;
    detached.gridOnly = entry.gridOnly;
    detached.sourceSlotIndex = entry.sourceSlotIndex;
    const QString departingId = detached.id;

    // Erase the departing source from every index before detaching the widget:
    // pending backend/view waiters were already extracted into `settlement` above, so
    // `hide()` and `setParent(nullptr)` run with zero external callbacks in phase A.
    m_sources.removeAt(index);
    m_sourceSlotIndices.remove(departingId);
    m_updatedSourceIds.remove(departingId);

    bool activeChanged = false;
    if (m_activeSourceId == departingId)
    {
        m_activeSourceId = layoutPages().front()->id;
        activeChanged = true;
    }

    TakenPageSettlement settlement;
    settlement.backend = detached.backend;
    settlement.deferredCompletions = std::move(deferredCompletions);
    settlement.activeChanged = activeChanged;

    const QPointer<MultiSourceImageBackend> self(this);
    const QPointer<QWidget> departingPageGuard(departingPage);
    if (departingPageGuard != nullptr)
    {
        departingPageGuard->hide();
        if (departingPageGuard != nullptr)
        {
            departingPageGuard->setParent(nullptr);
        }
    }
    if (self == nullptr)
    {
        // The host was destroyed by a callback running during `hide()`/`setParent()`:
        // never dereference `this` again, but still hand the settlement to the caller
        // or drain it standalone so the taken page's waiters settle exactly once.
        if (deferredSettlement != nullptr)
        {
            *deferredSettlement = std::move(settlement);
            return detached;
        }
        if (settlement.backend != nullptr)
        {
            settlement.backend->cancelTargetObservations();
        }
        auto completions = std::move(settlement.deferredCompletions);
        settlement.deferredCompletions.clear();
        for (auto& completion : completions)
        {
            if (completion)
            {
                completion();
            }
        }
        return detached;
    }

    if (deferredSettlement != nullptr)
    {
        *deferredSettlement = std::move(settlement);
        return detached;
    }
    settleTakenSourcePage(std::move(settlement));
    return detached;
}

void MultiSourceImageBackend::settleTakenSourcePage(TakenPageSettlement&& settlement)
{
    QPointer<MultiSourceImageBackend> self(this);
    bool backendSettled = false;
    const auto settleBackendAndCompletions = [&]() {
        if (backendSettled)
        {
            return;
        }
        backendSettled = true;
        if (settlement.backend != nullptr)
        {
            settlement.backend->cancelTargetObservations();
        }
        auto completions = std::move(settlement.deferredCompletions);
        settlement.deferredCompletions.clear();
        for (auto& completion : completions)
        {
            if (completion)
            {
                completion();
            }
        }
    };

    if (self != nullptr && settlement.activeChanged)
    {
        if (SourceEntry* const active = activeEntry(); active != nullptr)
        {
            applyLatestPayload(*active);
        }
        if (self == nullptr)
        {
            settleBackendAndCompletions();
            return;
        }
        emit activeSourceChanged(activeSource());
        if (self == nullptr)
        {
            settleBackendAndCompletions();
            return;
        }
    }
    if (self != nullptr)
    {
        rebuildLayout();
    }
    settleBackendAndCompletions();
}

bool MultiSourceImageBackend::isSourceStripVisible() const noexcept
{
    return !m_sourceControlsSuppressed && m_sourceControls != nullptr && m_sourceControls->isVisible()
        && m_tabBar != nullptr && m_tabBar->isVisible();
}

bool MultiSourceImageBackend::attachSourcePage(DetachedImagePage&& detached)
{
    if (m_viewHost == nullptr || detached.page == nullptr || detached.backend == nullptr
        || detached.id.isEmpty())
    {
        return false;
    }
    const QString id = normalizedSourceId(detached.id);
    if (id == kDefaultSourceId || source(id) != nullptr)
    {
        return false;
    }

    QPointer<MultiSourceImageBackend> self(this);
    QPointer<QWidget> viewHostGuard(m_viewHost);
    QPointer<QWidget> pageGuard(detached.page.data());
    // Verify backend/titleLabel against live QObject children of pageGuard before
    // dereferencing them, in case either child was destroyed while in transit.
    const QList<ImageViewBackend*> liveBackends = pageGuard->findChildren<ImageViewBackend*>();
    if (!liveBackends.contains(detached.backend))
    {
        return false;
    }
    QPointer<ImageViewBackend> backendGuard(detached.backend);
    QPointer<QLabel> titleLabelGuard(
        detached.titleLabel != nullptr && pageGuard->findChildren<QLabel*>().contains(detached.titleLabel)
            ? detached.titleLabel
            : nullptr);

    const auto attachStillValid = [&]() -> bool {
        return self != nullptr
            && viewHostGuard != nullptr
            && m_viewHost == viewHostGuard.data()
            && pageGuard != nullptr
            && backendGuard != nullptr
            && pageGuard->isAncestorOf(backendGuard.data())
            && source(id) == nullptr;
    };
    const auto cleanupFailedAttach = [&]() {
        detached.page = nullptr;
        detached.backend = nullptr;
        detached.titleLabel = nullptr;
        if (pageGuard == nullptr)
        {
            return;
        }
        const bool ownedByViewHost = viewHostGuard != nullptr
            && pageGuard->parentWidget() == viewHostGuard.data();
        const bool unparented = pageGuard->parentWidget() == nullptr;
        if (ownedByViewHost && self != nullptr)
        {
            pageGuard->removeEventFilter(this);
            const QList<QObject*> children = pageGuard->findChildren<QObject*>();
            for (QObject* child : children)
            {
                child->removeEventFilter(this);
            }
        }
        if ((ownedByViewHost || unparented) && pageGuard != nullptr)
        {
            delete pageGuard.data();
        }
    };

    if (!attachStillValid())
    {
        return false;
    }

    // Reparenting and property/filter wiring can synchronously deliver Qt events
    // (ParentChange, ChildAdded, DynamicPropertyChange) that destroy or mutate
    // this host, the page, or its backend. Revalidate host/page/backend survival
    // and identity after every step so no invalidated pointer is accessed and a
    // destroyed host is never installed as an event filter.
    pageGuard->setParent(viewHostGuard.data());
    if (!attachStillValid() || pageGuard->parentWidget() != viewHostGuard.data())
    {
        cleanupFailedAttach();
        return false;
    }
    pageGuard->setProperty("graphicsSourceId", id);
    if (!attachStillValid() || pageGuard->parentWidget() != viewHostGuard.data())
    {
        cleanupFailedAttach();
        return false;
    }
    pageGuard->installEventFilter(this);
    if (!attachStillValid() || pageGuard->parentWidget() != viewHostGuard.data())
    {
        cleanupFailedAttach();
        return false;
    }
    QVector<QPointer<QObject>> childGuards;
    const QList<QObject*> initialChildren = pageGuard->findChildren<QObject*>();
    childGuards.reserve(initialChildren.size());
    for (QObject* child : initialChildren)
    {
        childGuards.push_back(child);
    }
    for (const QPointer<QObject>& childGuard : std::as_const(childGuards))
    {
        if (childGuard == nullptr)
        {
            continue;
        }
        childGuard->setProperty("graphicsSourceId", id);
        if (!attachStillValid() || pageGuard->parentWidget() != viewHostGuard.data())
        {
            cleanupFailedAttach();
            return false;
        }
        if (childGuard == nullptr)
        {
            continue;
        }
        childGuard->installEventFilter(this);
        if (!attachStillValid() || pageGuard->parentWidget() != viewHostGuard.data())
        {
            cleanupFailedAttach();
            return false;
        }
    }

    SourceEntry entry;
    entry.id = id;
    entry.title = detached.title.trimmed().isEmpty() ? defaultTitle(id) : detached.title.trimmed();
    entry.page = pageGuard.data();
    entry.titleLabel = titleLabelGuard.data();
    entry.titleLabelGuard = titleLabelGuard.data();
    entry.backend = backendGuard.data();
    entry.backendGuard = backendGuard.data();
    entry.latestNativeImage = std::move(detached.latestNativeImage);
    entry.colorView = detached.colorView;
    entry.latestRangeFrame = std::move(detached.latestRangeFrame);
    entry.latestRangeChannel = detached.latestRangeChannel;
    entry.latestSourcePixelText = std::move(detached.latestSourcePixelText);
    entry.presentationDirty = detached.presentationDirty;
    entry.gridOnly = detached.gridOnly;
    entry.sourceSlotIndex = detached.sourceSlotIndex;

    // Re-check the QPointer guard before every call: a configuration call may
    // synchronously destroy the backend, and the raw pointer must never be reused.
    if (backendGuard != nullptr) backendGuard->setPaintCounters(m_paintCounters);
    if (backendGuard != nullptr) backendGuard->setSourceSlotIndex(entry.sourceSlotIndex);
    if (backendGuard != nullptr) backendGuard->setAnalysisAvailabilityCallback(m_analysisAvailabilityCallback);
    if (backendGuard != nullptr) backendGuard->setDiagnosticsEnabled(m_diagnosticsEnabled);
    if (m_paintCounters != nullptr && backendGuard != nullptr)
    {
        backendGuard->reserveContributionSlots(m_paintCounters->slotCount());
    }
    if (!attachStillValid() || pageGuard->parentWidget() != viewHostGuard.data())
    {
        cleanupFailedAttach();
        return false;
    }
    m_sourceSlotIndices.insert(entry.id, entry.sourceSlotIndex);

    // The moved page keeps its backend-owned display state (color view, range options and
    // resolved FirstFrame pin, viewport, ROIs); only a valid payload is re-presented.
    if (hasValidPayload(entry))
    {
        entry.presentationDirty = true;
    }
    if (entry.presentationDirty)
    {
        ++entry.payloadGeneration;
    }

    detached.page = nullptr;
    detached.backend = nullptr;
    detached.titleLabel = nullptr;

    const QString attachedId = entry.id;
    const std::uint64_t expectedEntryGeneration = ++m_nextEntryGeneration;
    entry.entryGeneration = expectedEntryGeneration;
    m_sources.push_back(std::move(entry));
    connectBackend(m_sources.back());

    const auto exactPageSurvived = [&]() -> bool {
        if (self == nullptr || pageGuard == nullptr || backendGuard == nullptr)
        {
            return false;
        }
        const SourceEntry* const current = source(attachedId);
        return current != nullptr
            && current->entryGeneration == expectedEntryGeneration
            && current->page.data() == pageGuard.data()
            && current->liveBackend() == backendGuard.data();
    };
    // Post-publication failure cleanup (#864 PR #867 P1): if a callback during
    // rebuildLayout() or schedulePresentation() invalidates this page/backend while
    // the host survives, remove ONLY our exact `(attachedId, expectedEntryGeneration)`
    // entry so the ID is never left dangling or blocked, while preserving any
    // replacement page a reentrant callback registered under the same ID.
    const auto rollbackPublishedEntry = [&]() {
        if (self == nullptr)
        {
            return;
        }
        qsizetype foundIndex = -1;
        for (qsizetype index = 0; index < m_sources.size(); ++index)
        {
            if (m_sources[index].id == attachedId
                && m_sources[index].entryGeneration == expectedEntryGeneration)
            {
                foundIndex = index;
                break;
            }
        }
        if (foundIndex < 0)
        {
            return;
        }
        std::deque<std::function<void()>> movedCompletions;
        {
            SourceEntry& failed = m_sources[foundIndex];
            if (backendGuard != nullptr && failed.liveBackend() == backendGuard.data())
            {
                backendGuard->cancelTargetObservations();
            }
            notePendingPayloadDropped(
                failed,
                graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
            movedCompletions = std::move(failed.deferredCompletions);
            failed.deferredCompletions.clear();
            if (pageGuard != nullptr && m_viewLayout != nullptr)
            {
                m_viewLayout->removeWidget(pageGuard.data());
            }
            m_sources.removeAt(foundIndex);
        }
        if (source(attachedId) == nullptr)
        {
            m_sourceSlotIndices.remove(attachedId);
        }
        if (m_activeSourceId == attachedId)
        {
            const QVector<SourceEntry*> remaining = layoutPages();
            m_activeSourceId = remaining.isEmpty() ? kDefaultSourceId : remaining.front()->id;
        }
        if (pageGuard != nullptr)
        {
            const bool ownedByViewHost = viewHostGuard != nullptr
                && pageGuard->parentWidget() == viewHostGuard.data();
            const bool unparented = pageGuard->parentWidget() == nullptr;
            if (ownedByViewHost)
            {
                pageGuard->removeEventFilter(this);
                const QList<QObject*> children = pageGuard->findChildren<QObject*>();
                for (QObject* child : children)
                {
                    child->removeEventFilter(this);
                }
            }
            if ((ownedByViewHost || unparented) && pageGuard != nullptr)
            {
                delete pageGuard.data();
            }
        }
        for (auto& completion : movedCompletions)
        {
            if (completion)
            {
                completion();
            }
        }
        if (self != nullptr)
        {
            rebuildLayout();
        }
    };

    // No raw SourceEntry reference crosses rebuildLayout()/schedulePresentation():
    // both may run callbacks that mutate or destroy this host, so re-resolve by id.
    rebuildLayout();
    if (!exactPageSurvived())
    {
        rollbackPublishedEntry();
        return false;
    }
    if (presentsPage(attachedId))
    {
        schedulePresentation();
        if (!exactPageSurvived())
        {
            rollbackPublishedEntry();
            return false;
        }
    }
    return true;
}

bool MultiSourceImageBackend::hasSourcePage(const QString& sourceId) const
{
    return source(sourceId) != nullptr;
}

void MultiSourceImageBackend::setActiveSource(const QString& sourceId)
{
    activate(normalizedSourceId(sourceId));
}

QString MultiSourceImageBackend::activeSource() const
{
    return m_activeSourceId == kDefaultSourceId ? QString() : m_activeSourceId;
}

std::vector<Graphics2DPageState> MultiSourceImageBackend::pageStates() const
{
    std::vector<Graphics2DPageState> result;
    if (m_hostManaged && m_sourceLayout == GraphicsSourceLayout::Grid)
    {
        result.reserve(m_gridCellPageIds.size());
        for (const QString& pageId : m_gridCellPageIds)
        {
            const SourceEntry* entry = source(pageId);
            if (entry == nullptr)
            {
                continue;
            }
            result.push_back({entry->id == kDefaultSourceId ? std::string() : entry->id.toStdString(),
                              entry->title.toStdString(), entry->latestRangeFrame != nullptr});
        }
        return result;
    }
    for (const auto* entry : displayableSources())
        result.push_back({entry->id == kDefaultSourceId ? std::string() : entry->id.toStdString(),
                          entry->title.toStdString(), entry->latestRangeFrame != nullptr});
    return result;
}

bool MultiSourceImageBackend::sourceLayoutAvailable() const
{
    if (m_hostManaged)
    {
        return !m_sourceControlsSuppressed && m_gridEligibleCount >= 2;
    }
    return m_sourceControlsAllowed && displayableSources().size() > 1;
}

void MultiSourceImageBackend::setHostManaged(const bool managed)
{
    m_hostManaged = managed;
    if (managed)
    {
        syncAttachedTabStripSelectors();
        syncSourceControlsVisibility();
    }
}

void MultiSourceImageBackend::setAttachedTabs(const QVector<AttachedTab>& tabs, const QString& activeTabId)
{
    m_hostManaged = true;
    bool changed = m_activeAttachedTabId != activeTabId || m_attachedTabs.size() != tabs.size();
    if (!changed)
    {
        for (qsizetype index = 0; index < tabs.size(); ++index)
        {
            if (m_attachedTabs[index].tabId != tabs[index].tabId || m_attachedTabs[index].title != tabs[index].title)
            {
                changed = true;
                break;
            }
        }
    }
    if (changed)
    {
        m_attachedTabs = tabs;
        m_activeAttachedTabId = activeTabId;
        syncAttachedTabStripSelectors();
    }
    syncSourceControlsVisibility();
}

void MultiSourceImageBackend::setAttachedTabActionsEnabled(const bool enabled)
{
    if (m_attachedTabActionsEnabled == enabled)
    {
        return;
    }
    m_attachedTabActionsEnabled = enabled;
    refreshAttachedTabActionButtons();
}

void MultiSourceImageBackend::clearAttachedTabActionButtons()
{
    for (int index = 0; index < m_tabBar->count() && index < m_attachedTabActionWidgets.size(); ++index)
    {
        m_tabBar->setTabButton(index, QTabBar::RightSide, nullptr);
    }
    // A button's own click can reach this through the Detach/Close request, so the
    // widgets are hidden now and deleted later, never inside their clicked() emission.
    for (const QPointer<QWidget>& widget : std::as_const(m_attachedTabActionWidgets))
    {
        if (widget != nullptr)
        {
            widget->hide();
            widget->deleteLater();
        }
    }
    m_attachedTabActionWidgets.clear();
}

void MultiSourceImageBackend::refreshAttachedTabActionButtons()
{
    const bool eligible = m_hostManaged && m_attachedTabActionsEnabled
        && m_sourceLayout == GraphicsSourceLayout::Tabs && !m_sourceControlsSuppressed
        && m_attachedTabs.size() >= 2;
    if (!eligible)
    {
        clearAttachedTabActionButtons();
        return;
    }
    bool current = m_attachedTabActionWidgets.size() == m_attachedTabs.size();
    for (qsizetype index = 0; current && index < m_attachedTabs.size(); ++index)
    {
        const QPointer<QWidget>& widget = m_attachedTabActionWidgets[index];
        current = widget != nullptr
            && widget->property("detachedTabId").toString() == m_attachedTabs[index].tabId;
    }
    if (current)
    {
        return;
    }
    clearAttachedTabActionButtons();

    // Shared Resources icons: Normal paints the outline glyph and Active (the
    // autoRaise hover paint) the rounded one; no local hover reimplementation.
    QIcon detachIcon;
    detachIcon.addFile(QStringLiteral(":/Resources/icon/maximize-window-outline-48.png"),
                       QSize(), QIcon::Normal, QIcon::Off);
    detachIcon.addFile(QStringLiteral(":/Resources/icon/maximize-window-rounded-48.png"),
                       QSize(), QIcon::Active, QIcon::Off);
    QIcon closeIcon;
    closeIcon.addFile(QStringLiteral(":/Resources/icon/close-window-outline-48.png"),
                      QSize(), QIcon::Normal, QIcon::Off);
    closeIcon.addFile(QStringLiteral(":/Resources/icon/close-window-rounded-48.png"),
                      QSize(), QIcon::Active, QIcon::Off);
    const auto makeButton = [](const QIcon& icon, const QString& objectName, const QString& text,
                               QWidget* parent) {
        auto* button = new QToolButton(parent);
        button->setObjectName(objectName);
        // Title-bar parity (#843): keep the supplied monochrome artwork on
        // hover (explicit Active rounded glyph, untinted) instead of the
        // generic hoverBorder glyph tint. `glyphStateTint=false` is the
        // Resources-owned opt-out; plain Qt without Resources ignores it.
        button->setProperty("glyphStateTint", false);
        button->setIcon(icon);
        button->setIconSize(QSize(16, 16));
        button->setFixedSize(20, 20);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setToolTip(text);
        button->setAccessibleName(text);
        return button;
    };
    m_attachedTabActionWidgets.reserve(m_attachedTabs.size());
    for (int index = 0; index < m_attachedTabs.size(); ++index)
    {
        const QString tabId = m_attachedTabs[index].tabId;
        auto* container = new QWidget(m_tabBar);
        container->setProperty("detachedTabId", tabId);
        container->setFixedSize(40, 20);
        auto* layout = new QHBoxLayout(container);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        QToolButton* detachButton = makeButton(detachIcon,
            QStringLiteral("GraphicsSourceTabDetachButton"), tr("Detach"), container);
        detachButton->setProperty("detachedTabId", tabId);
        QToolButton* closeButton = makeButton(closeIcon,
            QStringLiteral("GraphicsSourceTabCloseButton"), tr("Close"), container);
        closeButton->setProperty("detachedTabId", tabId);
        layout->addWidget(detachButton, 0, Qt::AlignVCenter);
        layout->addWidget(closeButton, 0, Qt::AlignVCenter);
        connect(detachButton, &QToolButton::clicked, this, [this, tabId]() {
            emit attachedTabDetachRequested(tabId);
        });
        connect(closeButton, &QToolButton::clicked, this, [this, tabId]() {
            emit attachedTabCloseRequested(tabId);
        });
        m_tabBar->setTabButton(index, QTabBar::RightSide, container);
        m_attachedTabActionWidgets.push_back(container);
    }
}

void MultiSourceImageBackend::syncAttachedTabStripSelectors()
{
    clearAttachedTabActionButtons();
    const QSignalBlocker tabBlocker(m_tabBar);
    const QSignalBlocker layoutBlocker(m_sourceLayoutAction);
    while (m_tabBar->count() > 0)
    {
        m_tabBar->removeTab(m_tabBar->count() - 1);
    }
    int activeIndex = 0;
    for (int index = 0; index < m_attachedTabs.size(); ++index)
    {
        const int tabIndex = m_tabBar->addTab(m_attachedTabs[index].title);
        m_tabBar->setTabData(tabIndex, m_attachedTabs[index].tabId);
        if (m_attachedTabs[index].tabId == m_activeAttachedTabId)
        {
            activeIndex = index;
        }
    }
    if (!m_attachedTabs.isEmpty())
    {
        m_tabBar->setCurrentIndex(activeIndex);
    }
    m_sourceLayoutAction->setChecked(m_sourceLayout == GraphicsSourceLayout::Grid);
    refreshAttachedTabActionButtons();
    updateTabBarDragMode();
}

void MultiSourceImageBackend::updateTabBarDragMode()
{
    if (m_tabBar == nullptr)
    {
        return;
    }
    // Dragging follows the hosted strip rule (#843): host-managed Tabs strip
    // with at least two attached tabs and unsuppressed source controls. The
    // Detach-button placement opt-in does not gate reordering; drag-out
    // Detach itself is rechecked at the viewer's user-action boundary.
    const bool movable = m_hostManaged && m_sourceLayout == GraphicsSourceLayout::Tabs
        && !m_sourceControlsSuppressed && m_attachedTabs.size() >= 2;
    if (m_tabBar->isMovable() != movable)
    {
        m_tabBar->setMovable(movable);
    }
}

QStringList MultiSourceImageBackend::tabBarTabIdsInOrder() const
{
    QStringList tabIds;
    if (m_tabBar == nullptr)
    {
        return tabIds;
    }
    tabIds.reserve(m_tabBar->count());
    for (int index = 0; index < m_tabBar->count(); ++index)
    {
        tabIds.push_back(m_tabBar->tabData(index).toString());
    }
    return tabIds;
}

void MultiSourceImageBackend::setGridCells(const QStringList& cellPageIds)
{
    QPointer<MultiSourceImageBackend> self(this);
    const bool changed = m_gridCellPageIds != cellPageIds;
    if (changed)
    {
        m_gridCellPageIds = cellPageIds;
    }
    m_gridEligibleCount = static_cast<int>(cellPageIds.size());
    if (changed && m_sourceLayout == GraphicsSourceLayout::Grid)
    {
        rebuildLayout();
        if (!self)
        {
            return;
        }
        // A cell that joined while Grid was already effective may hold a
        // payload forwarded before it was presented; present it now.
        schedulePresentation();
        if (!self)
        {
            return;
        }
    }
    syncSourceControlsVisibility();
}

void MultiSourceImageBackend::setEffectiveLayout(const GraphicsSourceLayout layout)
{
    if (m_sourceLayout == layout)
    {
        return;
    }
    m_sourceLayout = layout;
    QPointer<MultiSourceImageBackend> self(this);
    if (m_sourceLayout == GraphicsSourceLayout::Grid)
    {
        // Snapshot identities before applying: each apply may run callbacks
        // that clear or replace entries, invalidating any live iterator.
        QVector<QPair<QString, std::uint64_t>> targets;
        targets.reserve(m_sources.size());
        for (const SourceEntry& entry : m_sources)
        {
            targets.push_back({entry.id, entry.entryGeneration});
        }
        for (const auto& [id, entryGeneration] : std::as_const(targets))
        {
            if (!self) return;
            SourceEntry* const entry = source(id);
            if (entry == nullptr || entry->entryGeneration != entryGeneration) continue;
            // Reapplying an already-presented payload would allocate a second
            // conversion for the same revision and paint it twice; only dirty
            // or buffer-released pages need their latest payload applied.
            ImageViewBackend* const backend = entry->liveBackend();
            const bool needsApply = entry->presentationDirty
                || (backend != nullptr && hasValidPayload(*entry) && !backend->hasDisplayableImage());
            if (!needsApply) continue;
            // `applyLatestPayload()` clears `dirty` itself after revalidation.
            (void)applyLatestPayload(*entry);
            if (!self) return;
        }
    }
    else
    {
        (void)applyLatestPayload(*activeEntry());
        if (!self) return;
        releaseInactiveImageBackends();
        if (!self) return;
    }
    rebuildLayout();
    if (self)
    {
        refreshAttachedTabActionButtons();
    }
}

void MultiSourceImageBackend::setSourceLayout(const GraphicsSourceLayout layout)
{
    if (m_hostManaged)
    {
        emit sourceLayoutPreferenceRequested(layout);
        return;
    }
    setEffectiveLayout(layout);
}

void MultiSourceImageBackend::setGridOnlyPage(const QString& pageId, const QString& title)
{
    // Per-frame forwarding reaches this for every 3D-anchored tab; once the
    // page exists with the same title there is nothing left to register.
    if (SourceEntry* existing = source(pageId);
        existing != nullptr && existing->gridOnly && existing->title == title.trimmed())
    {
        return;
    }
    SourceEntry& entry = ensureSource(pageId, title);
    entry.gridOnly = true;
}

GraphicsSourceLayout MultiSourceImageBackend::sourceLayout() const noexcept
{
    return m_sourceLayout;
}

bool MultiSourceImageBackend::eventFilter(QObject* watched, QEvent* event)
{
    // Strip tab drag (#843): reorder inside the strip, Detach when released
    // outside it. Tracking only observes; QTabBar's movable drag owns the
    // live visual shift, and settlement runs queued after the release so the
    // bar is never rebuilt underneath an active drag.
    if (event != nullptr && watched == m_tabBar)
    {
        const auto insideBar = [this](const QPoint& pos) {
            return pos.x() >= 0 && pos.y() >= 0 && pos.x() < m_tabBar->width()
                && pos.y() < m_tabBar->height();
        };
        if (event->type() == QEvent::MouseButtonPress)
        {
            const auto* mouse = static_cast<const QMouseEvent*>(event);
            m_tabDragActive = false;
            m_tabDragEndedEarly = false;
            m_tabDragOutside = false;
            m_dragTabId.clear();
            if (mouse->button() == Qt::LeftButton && m_tabBar->isMovable())
            {
                const int index = m_tabBar->tabAt(mouse->position().toPoint());
                if (index >= 0)
                {
                    m_dragTabId = m_tabBar->tabData(index).toString();
                    m_dragPressPos = mouse->position().toPoint();
                    m_tabDragActive = !m_dragTabId.isEmpty();
                }
            }
            // Escape, application/window deactivation and a release that
            // never reaches the bar end the drag wherever they are delivered,
            // so observe the application only while a strip drag is in
            // flight (never other viewers' input otherwise).
            setTabDragCancelObserver(m_tabDragActive);
        }
        else if (event->type() == QEvent::MouseMove && m_tabDragActive)
        {
            const auto* mouse = static_cast<const QMouseEvent*>(event);
            if (mouse->buttons() & Qt::LeftButton)
            {
                m_tabDragOutside = !insideBar(mouse->position().toPoint());
            }
        }
        else if (event->type() == QEvent::MouseButtonRelease && m_tabDragActive)
        {
            const auto* mouse = static_cast<const QMouseEvent*>(event);
            const QPoint releasePos = mouse->position().toPoint();
            const QString draggedTabId = m_dragTabId;
            const bool releasedOutside = !insideBar(releasePos);
            const bool draggedOut = releasedOutside
                && (releasePos - m_dragPressPos).manhattanLength() > QApplication::startDragDistance();
            const QStringList barOrder = tabBarTabIdsInOrder();
            m_tabDragActive = false;
            m_tabDragOutside = false;
            m_dragTabId.clear();
            setTabDragCancelObserver(false);
            if (mouse->button() == Qt::LeftButton && !draggedTabId.isEmpty())
            {
                const QPointer<MultiSourceImageBackend> self(this);
                QMetaObject::invokeMethod(this, [self, draggedTabId, draggedOut, barOrder]() {
                    if (self == nullptr)
                    {
                        return;
                    }
                    if (draggedOut)
                    {
                        // Restore the pre-drag order first; the request then
                        // runs the exact Detach-button path, whose boundary
                        // rechecks eligibility (a refusal leaves the tab in
                        // place). An in-strip release never reaches this.
                        self->syncAttachedTabStripSelectors();
                        emit self->attachedTabDetachRequested(draggedTabId);
                        return;
                    }
                    QStringList attachedOrder;
                    attachedOrder.reserve(self->m_attachedTabs.size());
                    for (const AttachedTab& attached : std::as_const(self->m_attachedTabs))
                    {
                        attachedOrder.push_back(attached.tabId);
                    }
                    if (barOrder != attachedOrder && barOrder.size() == attachedOrder.size())
                    {
                        emit self->attachedTabStripReordered(barOrder);
                    }
                }, Qt::QueuedConnection);
            }
        }
        else if (event->type() == QEvent::MouseButtonRelease && m_tabDragEndedEarly)
        {
            // A drag that already ended (cancel or lost release) stores
            // nothing; QTabBar may finish its own move on this late release,
            // so restore the logical order once more.
            m_tabDragEndedEarly = false;
            queueTabStripRestore();
        }
    }
    const bool escapePressed = event != nullptr && event->type() == QEvent::KeyPress
        && static_cast<const QKeyEvent*>(event)->key() == Qt::Key_Escape;
    if (event != nullptr && m_tabDragActive)
    {
        const bool releasedElsewhere = event->type() == QEvent::MouseButtonRelease && watched != m_tabBar;
        const bool barWindowDeactivated = event->type() == QEvent::WindowDeactivate
            && watched == m_tabBar->window();
        const bool barHidden = event->type() == QEvent::Hide && watched == m_tabBar;
        if (escapePressed || event->type() == QEvent::ApplicationDeactivate || releasedElsewhere
            || barWindowDeactivated || barHidden)
        {
            endTabDragWithoutSettling();
        }
    }
    if (event && event->type() == QEvent::MouseButtonPress)
    {
        const QString sourceId = watched->property("graphicsSourceId").toString();
        const SourceEntry* entry = sourceId.isEmpty() ? nullptr : source(sourceId);
        // Only a press on this backend's own page (or its descendants)
        // activates: another viewer may hold a page with the same source id.
        bool ownPage = false;
        for (const QObject* object = watched; entry != nullptr && object != nullptr; object = object->parent())
        {
            if (object == entry->page)
            {
                ownPage = true;
                break;
            }
        }
        if (ownPage && sourceId != m_activeSourceId)
        {
            // The queued activation must target the page that received the press, not a page
            // that later reused the same text id.
            const QPointer<QWidget> page = entry->page;
            QMetaObject::invokeMethod(this, [this, sourceId, page]()
            {
                const SourceEntry* current = source(sourceId);
                if (current != nullptr && current->page == page.data()) activate(sourceId);
            }, Qt::QueuedConnection);
        }
    }
    return QWidget::eventFilter(watched, event);
}

void MultiSourceImageBackend::queueTabStripRestore()
{
    const QPointer<MultiSourceImageBackend> self(this);
    QMetaObject::invokeMethod(this, [self]() {
        if (self != nullptr)
        {
            self->syncAttachedTabStripSelectors();
        }
    }, Qt::QueuedConnection);
}

void MultiSourceImageBackend::endTabDragWithoutSettling()
{
    // Cancel, lost release or deactivation (#843): the drag ends here, the
    // previous logical order is restored, observation stops, and a late
    // release on the bar stores nothing.
    m_tabDragActive = false;
    m_tabDragOutside = false;
    m_dragTabId.clear();
    m_tabDragEndedEarly = true;
    setTabDragCancelObserver(false);
    queueTabStripRestore();
}

void MultiSourceImageBackend::setTabDragCancelObserver(const bool observing)
{
    if (m_tabDragCancelObserver == observing)
    {
        return;
    }
    QCoreApplication* const app = QCoreApplication::instance();
    if (app == nullptr)
    {
        m_tabDragCancelObserver = false;
        return;
    }
    m_tabDragCancelObserver = observing;
    if (observing)
    {
        app->installEventFilter(this);
    }
    else
    {
        app->removeEventFilter(this);
    }
}

bool MultiSourceImageBackend::hasAnyDisplayableImage() const
{
    return !displayableSources().isEmpty();
}

QWidget* MultiSourceImageBackend::sourceControlsWidget() const noexcept
{
    return m_sourceControls;
}

void MultiSourceImageBackend::setSourceControlsAllowed(const bool allowed)
{
    if (m_sourceControlsAllowed == allowed)
    {
        return;
    }
    m_sourceControlsAllowed = allowed;
    rebuildLayout();
}

void MultiSourceImageBackend::setRangeSourcesVisible(const bool ranges)
{
    if (m_rangeSourcesVisible == ranges) return;
    m_rangeSourcesVisible = ranges;
    rebuildLayout();
}

void MultiSourceImageBackend::setSources(const QVector<QPair<QString, QString>>& sources)
{
    QPointer<MultiSourceImageBackend> self(this);
    clearData();
    // clearData() drains completions synchronously; one may destroy this host.
    if (!self)
    {
        return;
    }
    for (const auto& source : sources)
    {
        ensureSource(source.first, source.second);
        if (!self)
        {
            return;
        }
    }
}

void MultiSourceImageBackend::beginSourceUpdate(const QString& preferredActiveSourceId)
{
    m_sourceUpdateActive = true;
    m_preferredActiveSourceId = normalizedSourceId(preferredActiveSourceId);
    m_updatedSourceIds.clear();
}

void MultiSourceImageBackend::endSourceUpdate()
{
    if (!m_sourceUpdateActive)
    {
        return;
    }
    m_sourceUpdateActive = false;

    // Phase A: collect every withdrawn page and the retained default reset without callbacks.
    QPointer<MultiSourceImageBackend> self(this);
    // Allocates only when a page actually retires; an all-updated pass stays allocation-free.
    std::vector<RetiredPage> retired;
    withdrawUnupdatedSourcePages(retired);
    resetUnupdatedDefaultPage(retired);

    resolveUpdatedActiveSource();
    if (!self) return;
    // Present the update as one pass, then rebuild the attached layout from its result.
    if (m_sourceLayout == GraphicsSourceLayout::Grid)
    {
        schedulePresentation();
        // The synchronous pass may run callbacks that destroy this host.
        if (!self)
        {
            return;
        }
    }
    rebuildLayout();
    if (!self) return;
    m_preferredActiveSourceId.clear();
    m_updatedSourceIds.clear();

    // Phase B: settle once, after every retired page is detached and selection is repaired.
    settleRetiredPages(retired);
}

void MultiSourceImageBackend::withdrawUnupdatedSourcePages(std::vector<RetiredPage>& retired)
{
    // The default page at index 0 is retained; every other page must have been updated.
    for (qsizetype index = m_sources.size() - 1; index > 0; --index)
    {
        if (m_updatedSourceIds.contains(m_sources[index].id))
        {
            continue;
        }
        retired.push_back(retireSourcePage(index));
    }
}

void MultiSourceImageBackend::resetUnupdatedDefaultPage(std::vector<RetiredPage>& retired)
{
    SourceEntry& defaultEntry = m_sources.front();
    if (m_updatedSourceIds.contains(defaultEntry.id)
        || (!defaultEntry.latestNativeImage.has_value()
            && defaultEntry.latestRangeFrame == nullptr))
    {
        return;
    }
    retired.push_back(retireDefaultSourcePage());
}

void MultiSourceImageBackend::resolveUpdatedActiveSource()
{
    QString desiredId = m_preferredActiveSourceId;
    const SourceEntry* desired = source(desiredId);
    if (desired == nullptr || !retainsActiveSelection(*desired))
    {
        const SourceEntry* current = source(m_activeSourceId);
        if (current != nullptr && retainsActiveSelection(*current))
        {
            desiredId = current->id;
        }
        else
        {
            desiredId = layoutPages().front()->id;
        }
    }

    if (m_activeSourceId != desiredId)
    {
        activate(desiredId);
    }
    else if (SourceEntry* active = source(desiredId); active != nullptr && active->presentationDirty)
    {
        schedulePresentation();
    }
}

void MultiSourceImageBackend::setRangeFrame(const RangeFrame& frame, const RangeFrameChannel channel)
{
    setRangeFrame(frame, channel, kDefaultSourceId, tr("Default"));
}

void MultiSourceImageBackend::setRangeFrame(const RangeFrame& frame,
                                            const RangeFrameChannel channel,
                                            const QString& sourceId,
                                            const QString& sourceTitle)
{
    setRangeFrame(frame.isValid() ? std::make_shared<const RangeFrame>(frame) : nullptr,
                  channel, sourceId, sourceTitle);
}

void MultiSourceImageBackend::setRangeFrame(std::shared_ptr<const RangeFrame> sharedFrame,
                                            const RangeFrameChannel channel,
                                            const QString& sourceId,
                                            const QString& sourceTitle)
{
    SourceEntry& entry = ensureSource(sourceId, sourceTitle);
    const bool wasDisplayable = isDisplayable(entry);
    const bool valid = sharedFrame != nullptr && sharedFrame->isValid();
    notePendingPayloadDropped(
        entry,
        valid ? graphics::PresentationPaintCounters::ContributionOutcome::Superseded
              : graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
    if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
    {
        if (valid) backend->reserveTarget();
        else backend->cancelTargetObservations();
    }
    entry.latestNativeImage.reset();
    entry.latestRangeFrame = valid ? std::move(sharedFrame) : nullptr;
    entry.latestRangeChannel = channel;
    entry.latestSourcePixelText.clear();
    entry.presentationDirty = true;
    ++entry.payloadGeneration;
    if (m_sourceUpdateActive)
    {
        m_updatedSourceIds.insert(entry.id);
        return;
    }
    const QString entryId = entry.id;
    QPointer<MultiSourceImageBackend> self(this);
    const bool shouldActivate = valid && !retainsActiveSelection(*activeEntry())
        && !(m_hostManaged && m_sourceLayout == GraphicsSourceLayout::Grid);
    if (shouldActivate)
    {
        activate(entryId);
    }
    else
    {
        if (presentsPage(entryId))
        {
            schedulePresentation();
        }
        // schedulePresentation() may present synchronously and run completion
        // callbacks that destroy this host or replace the entry: re-resolve.
        if (!self)
        {
            return;
        }
        SourceEntry* const current = source(entryId);
        if (current != nullptr && wasDisplayable != isDisplayable(*current))
        {
            rebuildLayout();
        }
    }
}

void MultiSourceImageBackend::setRangeDisplayOptions(const RangeImageDisplayOptions& options)
{
    if (m_rangeDisplayOptions == options) return;
    m_rangeDisplayOptions = options;
    for (SourceEntry& entry : m_sources)
    {
        if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
        {
            backend->setRangeDisplayOptions(m_rangeDisplayOptions);
        }
    }
}

void MultiSourceImageBackend::setRangeDisplayOptions(const RangeImageDisplayOptions& options,
                                                     const QString& sourceId)
{
    m_rangeDisplayOptions = options;
    if (ImageViewBackend* backend = pageBackend(sourceId))
    {
        backend->setRangeDisplayOptions(options);
    }
}

void MultiSourceImageBackend::releaseDisplayBuffers(const QString& sourceId)
{
    if (ImageViewBackend* backend = pageBackend(sourceId))
    {
        backend->releaseDisplayBuffers();
    }
}

void MultiSourceImageBackend::setRangeChannel(const RangeFrameChannel channel)
{
    bool visibleRangeChanged = false;
    for (SourceEntry& entry : m_sources)
    {
        if (entry.latestRangeFrame == nullptr || !entry.latestRangeFrame->isValid())
        {
            continue;
        }
        entry.latestRangeChannel = channel;
        entry.presentationDirty = true;
        ++entry.payloadGeneration;
        visibleRangeChanged = visibleRangeChanged || presentsPage(entry.id);
    }
    if (visibleRangeChanged)
    {
        schedulePresentation();
    }
}

void MultiSourceImageBackend::setRangeChannel(const RangeFrameChannel channel, const QString& sourceId)
{
    SourceEntry* entry = source(sourceId);
    if (entry == nullptr || entry->latestRangeFrame == nullptr || !entry->latestRangeFrame->isValid())
    {
        return;
    }
    entry->latestRangeChannel = channel;
    entry->presentationDirty = true;
    ++entry->payloadGeneration;
    if (presentsPage(entry->id))
    {
        schedulePresentation();
    }
}

void MultiSourceImageBackend::resetRangeDisplayState()
{
    if (ImageViewBackend* const backend = activeBackend(); backend != nullptr)
        backend->resetRangeDisplayState();
}

void MultiSourceImageBackend::setColorView(const ImageColorView view)
{
    QPointer<MultiSourceImageBackend> self(this);
    materializeActivePage();
    if (!self)
    {
        return;
    }
    ImageViewBackend* const backend = activeBackend();
    if (backend == nullptr)
    {
        return;
    }
    const QString activeId = activeEntry()->id;
    backend->setColorView(view);
    // The backend call may have destroyed this host, the backend or replaced
    // the entry: re-check survival and re-resolve before reading back.
    if (!self)
    {
        return;
    }
    if (SourceEntry* const current = source(activeId))
    {
        if (ImageViewBackend* const currentBackend = current->liveBackend(); currentBackend != nullptr)
        {
            current->colorView = currentBackend->colorView();
            ++current->payloadGeneration;
        }
    }
}

void MultiSourceImageBackend::setAnalysisAvailabilityCallback(std::function<bool()> callback)
{
    m_analysisAvailabilityCallback = std::move(callback);
    for (SourceEntry& entry : m_sources)
    {
        if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
            backend->setAnalysisAvailabilityCallback(m_analysisAvailabilityCallback);
    }
}

void MultiSourceImageBackend::setLineProfileLine(const QString& sourceId,
                                                 const std::uint64_t lineProfileId,
                                                 const QLine& line)
{
    if (ImageViewBackend* backend = pageBackend(sourceId))
    {
        backend->setLineProfileLine(lineProfileId, line);
    }
}

void MultiSourceImageBackend::setLineProfileLine(const std::uint64_t lineProfileId, const QLine& line)
{
    if (ImageViewBackend* const backend = activeBackend(); backend != nullptr)
        backend->setLineProfileLine(lineProfileId, line);
}

void MultiSourceImageBackend::setActiveAnalysisRegion(const AnalysisRegionKey& regionKey)
{
    const QString sourceId = normalizedSourceId(regionKey.sourceId);
    for (auto& entry : m_sources)
    {
        if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
        {
            backend->setActiveAnalysisRegion(
                entry.id == sourceId ? regionKey.regionId : 0);
        }
    }
}

void MultiSourceImageBackend::clearData()
{
    // Phase A: collect every page for one retirement pass. The whole-scene waiters move ahead of
    // the per-page completions, matching the previous cancelPendingPresentations() order.
    QPointer<MultiSourceImageBackend> self(this);
    std::vector<RetiredPage> retired;
    retired.reserve(static_cast<std::size_t>(m_sources.size()) + 1U);
    if (!m_presentationCompletions.empty())
    {
        RetiredPage scene;
        scene.completions = std::move(m_presentationCompletions);
        m_presentationCompletions.clear();
        retired.push_back(std::move(scene));
    }

    m_layoutApplied = false;
    m_sourceUpdateActive = false;
    m_preferredActiveSourceId.clear();
    m_updatedSourceIds.clear();

    // The default page stays and becomes the only presented page again. Its retirement is
    // collected first, matching the previous whole-scene waiter ordering.
    retired.push_back(retireDefaultSourcePage());
    while (m_sources.size() > 1)
    {
        retired.push_back(retireSourcePage(1));
    }
    SourceEntry& defaultEntry = m_sources.front();
    defaultEntry.sourceSlotIndex = m_sourceSlotIndices.value(
        kDefaultSourceId, graphics::PresentationPaintCounters::kInvalidSlotIndex);
    if (ImageViewBackend* const backend = defaultEntry.liveBackend(); backend != nullptr)
        backend->setSourceSlotIndex(defaultEntry.sourceSlotIndex);
    m_activeSourceId = kDefaultSourceId;
    rebuildLayout();
    if (!self) return;

    // Phase B: clear retired backends, deliver deferred completions, then delete detached pages.
    settleRetiredPages(retired);
}

void MultiSourceImageBackend::resetView(const GraphicsDisplayOptions& options)
{
    if (ImageViewBackend* const backend = activeBackend(); backend != nullptr)
        backend->resetView(options);
}

void MultiSourceImageBackend::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    const bool pacingChanged = m_displayOptions.limitToMonitorRefresh != options.limitToMonitorRefresh;
    m_displayOptions = options;
    QPointer<MultiSourceImageBackend> self(this);
    QVarLengthArray<QPointer<ImageViewBackend>, 8> backends;
    for (const SourceEntry& entry : m_sources)
    {
        if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
        {
            backends.push_back(backend);
        }
    }
    for (const QPointer<ImageViewBackend>& backend : std::as_const(backends))
    {
        if (backend != nullptr)
        {
            backend->setDisplayOptions(options);
            if (!self)
            {
                return;
            }
        }
    }
    if (pacingChanged && m_presentationTimer->isActive())
    {
        m_presentationTimer->stop();
        schedulePresentation();
    }
}

void MultiSourceImageBackend::setDisplayOptions(const GraphicsDisplayOptions& options, const QString& sourceId)
{
    const bool pacingChanged = m_displayOptions.limitToMonitorRefresh != options.limitToMonitorRefresh;
    m_displayOptions = options;
    QPointer<MultiSourceImageBackend> self(this);
    if (ImageViewBackend* backend = pageBackend(sourceId))
    {
        backend->setDisplayOptions(options);
    }
    if (!self)
    {
        return;
    }
    if (pacingChanged && m_presentationTimer->isActive())
    {
        m_presentationTimer->stop();
        schedulePresentation();
    }
}

GraphicsSaveImageSource MultiSourceImageBackend::saveImageSource()
{
    materializeActivePage();
    ImageViewBackend* const backend = activeBackend();
    return backend != nullptr ? backend->saveImageSource() : GraphicsSaveImageSource{};
}

QString MultiSourceImageBackend::statusSummary() const
{
    const ImageViewBackend* const backend = activeBackend();
    return backend != nullptr ? backend->statusSummary() : QString();
}

ImageColorView MultiSourceImageBackend::colorView() const noexcept
{
    const ImageViewBackend* const backend = activeBackend();
    return backend != nullptr ? backend->colorView() : ImageColorView{};
}

QString MultiSourceImageBackend::colorViewText() const
{
    const ImageViewBackend* const backend = activeBackend();
    return backend != nullptr ? backend->colorViewText() : QString();
}

ColorLayerModel MultiSourceImageBackend::colorLayerModel() const
{
    const ImageViewBackend* const backend = activeBackend();
    return backend != nullptr ? backend->colorLayerModel() : ColorLayerModel::Source;
}

bool MultiSourceImageBackend::hasColorLayerView() const
{
    const ImageViewBackend* const backend = activeBackend();
    return backend != nullptr && backend->hasColorLayerView();
}

bool MultiSourceImageBackend::hasDisplayableImage() const
{
    if (m_hostManaged && m_sourceLayout == GraphicsSourceLayout::Grid)
    {
        const SourceEntry* entry = activeEntry();
        const ImageViewBackend* const backend = entry != nullptr ? entry->liveBackend() : nullptr;
        return entry != nullptr
            && (hasValidPayload(*entry) || (backend != nullptr && backend->hasDisplayableImage()));
    }
    return isDisplayable(*activeEntry());
}

bool MultiSourceImageBackend::nativeTileDisplayed() const noexcept
{
    const ImageViewBackend* const backend = activeBackend();
    return backend != nullptr && backend->nativeTileDisplayed();
}

bool MultiSourceImageBackend::fitSamplingDisplayed() const noexcept
{
    const ImageViewBackend* const backend = activeBackend();
    return backend != nullptr && backend->fitSamplingDisplayed();
}

QImage MultiSourceImageBackend::renderedSourceImage()
{
    QPointer<MultiSourceImageBackend> self(this);
    if (!m_presentationEnabled) (void)applyLatestPayload(*activeEntry(), true);
    else materializeActivePage();
    // Applying may have run callbacks that destroyed this host.
    if (!self) return QImage();
    ImageViewBackend* const backend = activeBackend();
    return backend != nullptr ? backend->renderedSourceImage() : QImage();
}

std::optional<GraphicsImage> MultiSourceImageBackend::analysisSourceNativeImage() const
{
    return activeEntry()->latestNativeImage;
}

std::optional<RangeFrameChannel> MultiSourceImageBackend::analysisRangeChannel() const noexcept
{
    const auto* entry = activeEntry();
    return entry->latestRangeFrame ? std::optional<RangeFrameChannel>(entry->latestRangeChannel) : std::nullopt;
}

qreal MultiSourceImageBackend::zoomPercent() const noexcept
{
    const ImageViewBackend* const backend = activeBackend();
    return backend != nullptr ? backend->zoomPercent() : 0.0;
}

std::optional<Graphics2DViewportState> MultiSourceImageBackend::viewportStateForSource(const QString& sourceId) const
{
    const SourceEntry* const entry = source(sourceId);
    if (entry == nullptr)
    {
        return std::nullopt;
    }
    const ImageViewBackend* const backend = entry->liveBackend();
    if (backend == nullptr || backend->widget() == nullptr)
    {
        return std::nullopt;
    }
    if (!hasValidPayload(*entry) && !backend->hasDisplayableImage())
    {
        return std::nullopt;
    }
    const Graphics2DViewportState viewport = backend->widget()->viewportState();
    if (viewport.sourceWidth <= 0 || viewport.sourceHeight <= 0
        || viewport.viewportWidth < 0 || viewport.viewportHeight < 0
        || viewport.width < 0 || viewport.height < 0
        || !std::isfinite(viewport.zoomPercent) || viewport.zoomPercent < 0.0)
    {
        return std::nullopt;
    }
    return viewport;
}

ImageViewWidget* MultiSourceImageBackend::widget()
{
    materializeActivePage();
    ImageViewBackend* const backend = activeBackend();
    return backend != nullptr ? backend->widget() : nullptr;
}

void MultiSourceImageBackend::setDiagnosticsEnabled(const bool enabled)
{
    m_diagnosticsEnabled = enabled;
    for (auto& entry : m_sources)
    {
        if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
            backend->setDiagnosticsEnabled(enabled);
    }
}

QJsonObject MultiSourceImageBackend::diagnosticTiming() const
{
    const auto* const backend = activeBackend();
    if (backend == nullptr) return {};
    return {{"fitConversion", backend->diagnosticConversionTiming().json()},
        {"paint", backend->diagnosticPaintTiming().json()},
        {"nativeTileConversion", backend->diagnosticTileConversionTiming().json()}};
}

QVector<AnalysisRegion> MultiSourceImageBackend::analysisRegions(const QString& sourceId) const
{
    const QString id = normalizedSourceId(sourceId);
    const ImageViewBackend* backend = pageBackend(id);
    if (backend == nullptr) return {};
    QVector<AnalysisRegion> regions = backend->analysisRegions();
    for (AnalysisRegion& region : regions) qualifyAnalysisRegion(region, id);
    return regions;
}

QAction* MultiSourceImageBackend::actionZoomIn() const noexcept
{
    return m_actionZoomIn;
}

QAction* MultiSourceImageBackend::actionZoomOut() const noexcept
{
    return m_actionZoomOut;
}

QAction* MultiSourceImageBackend::actionOriginal() const noexcept
{
    return m_actionOriginal;
}

QAction* MultiSourceImageBackend::actionFit() const noexcept
{
    return m_actionFit;
}

QAction* MultiSourceImageBackend::sourceLayoutAction() const noexcept
{
    return m_sourceLayoutAction;
}

MultiSourceImageBackend::SourceEntry* MultiSourceImageBackend::source(const QString& sourceId)
{
    const QString id = normalizedSourceId(sourceId);
    for (SourceEntry& entry : m_sources)
    {
        if (entry.id == id)
        {
            return &entry;
        }
    }
    return nullptr;
}

const MultiSourceImageBackend::SourceEntry* MultiSourceImageBackend::source(const QString& sourceId) const
{
    const QString id = normalizedSourceId(sourceId);
    for (const SourceEntry& entry : m_sources)
    {
        if (entry.id == id)
        {
            return &entry;
        }
    }
    return nullptr;
}

ImageViewBackend* MultiSourceImageBackend::pageBackend(const QString& pageId)
{
    SourceEntry* entry = source(pageId);
    return entry != nullptr ? entry->liveBackend() : nullptr;
}

const ImageViewBackend* MultiSourceImageBackend::pageBackend(const QString& pageId) const
{
    const SourceEntry* entry = source(pageId);
    return entry != nullptr ? entry->liveBackend() : nullptr;
}

void MultiSourceImageBackend::qualifyAnalysisRegion(AnalysisRegion& region, const QString& pageId) const
{
    region.sourceId = pageId;
}

MultiSourceImageBackend::SourceEntry& MultiSourceImageBackend::ensureSource(const QString& sourceId,
                                                                            const QString& title)
{
    const QString id = normalizedSourceId(sourceId);
    if (SourceEntry* existing = source(id))
    {
        if (!title.trimmed().isEmpty() && existing->title != title.trimmed())
        {
            existing->title = title.trimmed();
            if (QLabel* const titleLabel = existing->liveTitleLabel(); titleLabel != nullptr)
                titleLabel->setText(existing->title);
            // The tab shows the same title; a retitled page must not keep the old tab text.
            for (int tab = 0; tab < m_tabBar->count(); ++tab)
                if (m_tabBar->tabData(tab).toString() == existing->id) m_tabBar->setTabText(tab, existing->title);
        }
        return *existing;
    }
    return createPage(id, title);
}

MultiSourceImageBackend::SourceEntry& MultiSourceImageBackend::createPage(const QString& id,
                                                                           const QString& title)
{
    SourceEntry entry;
    entry.id = id;
    entry.title = title.trimmed().isEmpty() ? defaultTitle(id) : title.trimmed();
    // Freshly constructed widgets are alive by construction; keep them in locals
    // and publish only the owning pointers/guards into the entry.
    QWidget* const page = new QWidget(m_viewHost);
    entry.page = page;
    page->setObjectName(QStringLiteral("GraphicsSourcePage"));
    auto* pageLayout = new QGridLayout(page);
    pageLayout->setObjectName(QStringLiteral("GraphicsSourcePageLayout"));
    pageLayout->setProperty("layoutRole", "flush");
    QLabel* const titleLabel = new QLabel(entry.title, page);
    entry.titleLabel = titleLabel;
    entry.titleLabelGuard = titleLabel;
    titleLabel->setObjectName(QStringLiteral("GraphicsSourceTitle"));
    ImageViewBackend* const backend = new ImageViewBackend(page);
    entry.backend = backend;
    entry.backendGuard = backend;
    entry.entryGeneration = ++m_nextEntryGeneration;
    entry.sourceSlotIndex = m_sourceSlotIndices.value(
        id, graphics::PresentationPaintCounters::kInvalidSlotIndex);
    backend->setPaintCounters(m_paintCounters);
    if (m_paintCounters != nullptr)
    {
        backend->reserveContributionSlots(m_paintCounters->slotCount());
    }
    backend->setSourceSlotIndex(entry.sourceSlotIndex);
    backend->setDisplayOptions(m_displayOptions);
    backend->setRangeDisplayOptions(m_rangeDisplayOptions);
    backend->setAnalysisAvailabilityCallback(m_analysisAvailabilityCallback);
    pageLayout->addWidget(backend, 0, 0);
    pageLayout->addWidget(titleLabel, 0, 0, Qt::AlignLeft | Qt::AlignTop);
    titleLabel->raise();
    m_sources.push_back(entry);
    connectBackend(m_sources.back());
    const QList<QObject*> sourceObjects = page->findChildren<QObject*>();
    page->setProperty("graphicsSourceId", id);
    page->installEventFilter(this);
    for (QObject* sourceObject : sourceObjects)
    {
        sourceObject->setProperty("graphicsSourceId", id);
        sourceObject->installEventFilter(this);
    }
    return m_sources.back();
}

MultiSourceImageBackend::RetiredPage MultiSourceImageBackend::retireSourcePage(const qsizetype index)
{
    RetiredPage retired;
    SourceEntry& entry = m_sources[index];
    retired.page = entry.page;
    // The backend may already be destroyed (a reentrant callback in the same
    // event that is retiring this page deleted it): only the guarded accessor
    // is safe to read, and a QPointer must never be constructed from the raw
    // dangling raw backend pointer. Retirement still proceeds without a live backend:
    // the pending contribution is recorded, deferred completions are moved for
    // phase B to drain, and the entry is erased below.
    ImageViewBackend* const backend = entry.liveBackend();
    retired.backend = backend;
    if (backend != nullptr)
    {
        backend->cancelTargetObservations();
    }
    // Record the pending contribution before its payload is dropped.
    notePendingPayloadDropped(
        entry,
        graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
    retired.completions = std::move(entry.deferredCompletions);
    entry.deferredCompletions.clear();
    if (entry.page != nullptr && m_viewLayout != nullptr)
    {
        m_viewLayout->removeWidget(entry.page.data());
    }
    m_sources.removeAt(index);
    return retired;
}

MultiSourceImageBackend::RetiredPage MultiSourceImageBackend::retireDefaultSourcePage()
{
    RetiredPage retired;
    retired.retainedDefault = true;
    SourceEntry& entry = m_sources.front();
    // As in retireSourcePage(): a destroyed backend must not be dereferenced or
    // wrapped in a QPointer here; the retained entry still resets cleanly and
    // its moved completions drain in phase B.
    ImageViewBackend* const backend = entry.liveBackend();
    retired.backend = backend;
    if (backend != nullptr)
    {
        backend->cancelTargetObservations();
    }
    notePendingPayloadDropped(
        entry,
        graphics::PresentationPaintCounters::ContributionOutcome::Cancelled);
    retired.completions = std::move(entry.deferredCompletions);
    entry.deferredCompletions.clear();
    // Identity, order and slot index stay; only the retained payload and dirty state are reset.
    resetSourcePayload(entry);
    return retired;
}

void MultiSourceImageBackend::settleRetiredPages(std::vector<RetiredPage>& retired)
{
    if (retired.empty())
    {
        return;
    }

    QPointer<MultiSourceImageBackend> self(this);

    // Phase B1a: the retained default backend settles before any other phase B callback can run.
    // Hiding a detached page or clearing another backend drains waiters synchronously, and those
    // callbacks may reinstall a payload on the retained default page. Clearing the default first
    // means such a reinstall lands after the clear and survives untouched, then follows the normal
    // scheduled presentation path. A waiter owned by the retained default backend is drained after
    // its own clearData() finishes resetting that backend, so its reinstall also lands after the
    // clear instead of being wiped by the rest of the clear.
    for (RetiredPage& page : retired)
    {
        if (!self) return;
        if (!page.retainedDefault || !page.backend) continue;
        page.backend->clearData();
    }

    // Phase B0: the detached page stops painting before its backend waiters settle. Hiding may
    // synchronously complete the widget's own paint waiters, which is allowed from this phase on.
    for (RetiredPage& page : retired)
    {
        if (!self) return;
        if (page.page) page.page->hide();
    }

    // Phase B1b: every other retired backend settles with the backend's existing clear semantics.
    for (RetiredPage& page : retired)
    {
        if (!self) return;
        if (!page.backend || page.retainedDefault) continue;
        page.backend->clearData();
    }

    // Phase B2: completions deferred by this backend after the paths above are settled.
    for (RetiredPage& page : retired)
    {
        auto completions = std::move(page.completions);
        page.completions.clear();
        for (auto& completion : completions)
        {
            if (!self) return;
            if (completion) completion();
        }
    }

    // Phase B3: only now may the detached page and its backend storage disappear.
    for (RetiredPage& page : retired)
    {
        if (!self) return;
        delete page.page.data();
    }
}

void MultiSourceImageBackend::resetSourcePayload(SourceEntry& entry)
{
    entry.latestNativeImage.reset();
    entry.latestRangeFrame.reset();
    entry.latestSourcePixelText.clear();
    entry.presentationDirty = false;
    ++entry.payloadGeneration;
}

MultiSourceImageBackend::SourceEntry* MultiSourceImageBackend::activeEntry()
{
    // The retained default page is the presentation fallback when the active id has no entry.
    if (SourceEntry* entry = source(m_activeSourceId))
    {
        return entry;
    }
    return &m_sources.front();
}

const MultiSourceImageBackend::SourceEntry* MultiSourceImageBackend::activeEntry() const
{
    if (const SourceEntry* entry = source(m_activeSourceId))
    {
        return entry;
    }
    return &m_sources.front();
}

ImageViewBackend* MultiSourceImageBackend::activeBackend()
{
    return activeEntry()->liveBackend();
}

const ImageViewBackend* MultiSourceImageBackend::activeBackend() const
{
    return activeEntry()->liveBackend();
}

QVector<MultiSourceImageBackend::SourceEntry*> MultiSourceImageBackend::displayableSources()
{
    QVector<SourceEntry*> result;
    for (SourceEntry& entry : m_sources)
    {
        if (isDisplayable(entry))
        {
            result.push_back(&entry);
        }
    }
    return result;
}

QVector<const MultiSourceImageBackend::SourceEntry*> MultiSourceImageBackend::displayableSources() const
{
    QVector<const SourceEntry*> result;
    for (const SourceEntry& entry : m_sources)
    {
        if (isDisplayable(entry))
        {
            result.push_back(&entry);
        }
    }
    return result;
}

bool MultiSourceImageBackend::hasValidPayload(const SourceEntry& entry) const
{
    return (entry.latestNativeImage.has_value() && entry.latestNativeImage->isValid())
        || (entry.latestRangeFrame != nullptr && entry.latestRangeFrame->isValid());
}

bool MultiSourceImageBackend::isDisplayable(const SourceEntry& entry) const
{
    if (entry.gridOnly)
    {
        return false;
    }
    if (m_rangeSourcesVisible.has_value())
    {
        if (*m_rangeSourcesVisible)
            return entry.latestRangeFrame != nullptr && entry.latestRangeFrame->isValid();
        return entry.latestNativeImage.has_value() && entry.latestNativeImage->isValid();
    }

    const ImageViewBackend* const backend = entry.liveBackend();
    return hasValidPayload(entry) || (backend != nullptr && backend->hasDisplayableImage());
}

QVector<MultiSourceImageBackend::SourceEntry*> MultiSourceImageBackend::layoutPages()
{
    if (m_hostManaged && m_sourceLayout == GraphicsSourceLayout::Grid)
    {
        QVector<SourceEntry*> cells;
        cells.reserve(m_gridCellPageIds.size());
        for (const QString& pageId : m_gridCellPageIds)
        {
            if (SourceEntry* entry = source(pageId))
            {
                cells.push_back(entry);
            }
        }
        if (!cells.isEmpty())
        {
            return cells;
        }
    }
    QVector<SourceEntry*> pages = displayableSources();
    // The retained default page is the explicit layout fallback when no page is eligible.
    if (pages.isEmpty())
    {
        pages.push_back(&m_sources.front());
    }
    return pages;
}

bool MultiSourceImageBackend::applyLatestPayload(SourceEntry& entry, const bool force)
{
    if (!presentationActive() && !force)
    {
        // Not converted now: the page is presented when presentation is active again.
        entry.presentationDirty = true;
        return false;
    }
    // A backend destroyed while its entry stayed registered cannot be presented
    // through: keep the payload dirty and its deferred completions on the entry
    // (retirement moves and drains them in phase B) instead of dereferencing it.
    ImageViewBackend* const backend = entry.liveBackend();
    if (backend == nullptr)
    {
        return false;
    }
    const QPointer<MultiSourceImageBackend> self(this);
    const QPointer<ImageViewBackend> backendGuard(backend);
    const QString entryId = entry.id;
    const std::uint64_t expectedEntryGeneration = entry.entryGeneration;
    const std::uint64_t expectedPayloadGeneration = entry.payloadGeneration;
    const std::optional<GraphicsImage> nativeImage = entry.latestNativeImage;
    const QString sourcePixelText = entry.latestSourcePixelText;
    const std::optional<ImageColorView> colorView = entry.colorView;
    const std::shared_ptr<const RangeFrame> rangeFrame = entry.latestRangeFrame;
    const RangeFrameChannel rangeChannel = entry.latestRangeChannel;
    const std::size_t sourceSlotIndex = entry.sourceSlotIndex;
    // Detach this payload's deferred completions before any callback runs, so
    // reentrant registrations stay on the entry for the next apply. Keep the
    // snapshot unconstructed on the normal empty path: creating or
    // move-constructing a `std::deque` allocates its container proxy on MSVC
    // (`_Container_base12` is used even in Release), one `operator new` per
    // frame, while libc++'s move is allocation-free.
    std::optional<std::deque<std::function<void()>>> completions;
    if (!entry.deferredCompletions.empty())
    {
        completions.emplace(std::move(entry.deferredCompletions));
        entry.deferredCompletions.clear();
    }

    backend->setSourceSlotIndex(sourceSlotIndex);
    if (nativeImage.has_value() && nativeImage->isValid())
    {
        if (backendGuard != nullptr)
        {
            backendGuard->setImage(*nativeImage, sourcePixelText);
        }
        if (colorView.has_value() && backendGuard != nullptr)
        {
            backendGuard->setColorView(*colorView);
            if (self != nullptr && backendGuard != nullptr)
            {
                // Write the applied color view back only to the exact entry and
                // payload that was applied. This mirror write must not bump
                // `payloadGeneration`: it records the payload just applied, so
                // bumping would make this very apply look superseded.
                if (SourceEntry* const current = source(entryId);
                    current != nullptr
                    && current->entryGeneration == expectedEntryGeneration
                    && current->payloadGeneration == expectedPayloadGeneration
                    && current->liveBackend() == backendGuard.data())
                {
                    current->colorView = backendGuard->colorView();
                }
            }
        }
    }
    else if (rangeFrame != nullptr && rangeFrame->isValid())
    {
        if (backendGuard != nullptr)
        {
            backendGuard->setRangeFrame(rangeFrame, rangeChannel);
        }
    }
    else if (backendGuard != nullptr)
    {
        backendGuard->clearData();
    }
    if (completions.has_value())
    {
        for (auto& completion : *completions)
        {
            if (backendGuard != nullptr && self != nullptr)
            {
                backendGuard->whenPresented(std::move(completion));
            }
            else if (completion)
            {
                // The host or backend died mid-apply: its display is cancelled, so
                // settle the waiter directly rather than dereferencing either or
                // dropping it on the floor.
                completion();
            }
        }
    }
    // Every backend and completion call above may have run callbacks that
    // cleared or replaced this entry (even under the same id, e.g. the retained
    // default page) or destroyed this host or the backend. Clear `dirty` only
    // after re-resolving and proving the exact snapshotted entry, payload and
    // backend survived; otherwise the replacement payload stays dirty and is
    // presented by its own scheduled path. No caller may touch the pre-call
    // `SourceEntry` after this returns.
    if (self == nullptr || backendGuard == nullptr)
    {
        return false;
    }
    SourceEntry* const current = source(entryId);
    if (current == nullptr
        || current->entryGeneration != expectedEntryGeneration
        || current->payloadGeneration != expectedPayloadGeneration
        || current->liveBackend() != backendGuard.data())
    {
        return false;
    }
    current->presentationDirty = false;
    return true;
}

void MultiSourceImageBackend::setPresentationEnabled(const bool enabled)
{
    if (m_presentationEnabled == enabled) return;
    m_presentationEnabled = enabled;
    if (!enabled && hasDeferredPresentationCompletions())
        m_presentationTimer->start(0);
    if (enabled)
    {
        for (auto& entry : m_sources) entry.presentationDirty = true;
        schedulePresentation();
    }
}

void MultiSourceImageBackend::setPresentationSuspended(const bool suspended)
{
    if (m_presentationSuspended == suspended) return;
    m_presentationSuspended = suspended;
    if (suspended)
    {
        // A hidden viewer does not wait for paint: complete pending waiters on the timer, as a
        // mode switch does, and keep dirty pages for the resume.
        if (hasDeferredPresentationCompletions())
            m_presentationTimer->start(0);
        return;
    }
    if (!m_presentationEnabled) return; // A mode switch back to 2D presents every page.
    // A reveal is one event, not a frame cadence: present now, as a first activation does, so an
    // explicit request right after the reveal sees the latest page.
    if (hasPendingPresentations()) presentPendingImages();
}

void MultiSourceImageBackend::materializeActivePage()
{
    // Only a 2D page deferred by a hidden viewer is materialized; a visible page or a page disabled
    // by a 3D mode keeps its own presentation path.
    if (!m_presentationEnabled || !m_presentationSuspended) return;
    QPointer<MultiSourceImageBackend> self(this);
    SourceEntry& entry = *activeEntry();
    if (!entry.presentationDirty) return;
    // `applyLatestPayload()` clears `dirty` itself, only after revalidating the
    // exact entry/payload/backend; never write through the pre-call reference.
    (void)applyLatestPayload(entry, true);
    if (!self) return;
}

void MultiSourceImageBackend::schedulePresentation()
{
    if (!presentationActive()) return;
    if (!m_displayOptions.limitToMonitorRefresh)
    {
        presentPendingImages();
        return;
    }
    if (!m_presentationTimer->isActive())
    {
        m_presentationTimer->start(presentationIntervalMs());
    }
}

void MultiSourceImageBackend::presentPendingImages()
{
    // Detach only this pass's waiters before any callback-producing step
    // (applyLatestPayload(), activeImagePresented, ...): a waiter registered
    // reentrantly during the pass lands in m_presentationCompletions and
    // belongs to the next pass, never to this pass's backend snapshot.
    // The normal continuous-acquisition frame has no waiters: keep that path
    // at zero heap allocations by leaving `m_presentationCompletions`
    // untouched (a `std::vector` default-constructs without allocating on
    // libstdc++/libc++/MSVC STL, unlike a moved-from `std::deque`) and by
    // snapshotting into stack-backed `QVarLengthArray`s below.
    std::vector<std::function<void()>> passCompletions;
    if (!m_presentationCompletions.empty())
    {
        passCompletions.reserve(m_presentationCompletions.size());
        while (!m_presentationCompletions.empty())
        {
            passCompletions.push_back(std::move(m_presentationCompletions.front()));
            m_presentationCompletions.pop_front();
        }
    }
    // Settles the detached waiters directly, exactly once, without touching
    // a dead `this` or any waiter added reentrantly during the drain.
    const auto drainPassCompletions = [&passCompletions]() {
        auto completions = std::move(passCompletions);
        passCompletions.clear();
        drainPresentationCompletions(completions);
    };
    if (!presentationActive())
    {
        if (!passCompletions.empty() || hasDeferredPresentationCompletions())
        {
            // Preserve timer-delivered completion for work admitted before a mode switch or a hide.
            completePendingPresentations({}, std::move(passCompletions));
        }
        return;
    }
    QPointer<MultiSourceImageBackend> self(this);
    bool didPresentActiveImage = false;
    QVarLengthArray<QPointer<ImageViewBackend>, 8> visibleBackends;
    // Snapshot identities before iterating: `applyLatestPayload()` and every
    // completion it drains may run callbacks that clear, replace or erase
    // entries, so no iterator or reference into `m_sources` may cross them.
    // Each target is re-resolved and generation-checked afresh.
    struct Target
    {
        QString id;
        std::uint64_t entryGeneration = 0;
    };
    QVarLengthArray<Target, 8> targets;
    for (const SourceEntry& entry : m_sources)
    {
        targets.push_back({entry.id, entry.entryGeneration});
    }
    for (const Target& target : targets)
    {
        if (!self)
        {
            drainPassCompletions();
            return;
        }
        SourceEntry* const entry = source(target.id);
        if (entry == nullptr || entry->entryGeneration != target.entryGeneration) continue;
        if (!presentsPage(entry->id)) continue;
        ImageViewBackend* const backend = entry->liveBackend();
        if (backend != nullptr)
        {
            visibleBackends.push_back(backend);
        }
        if (!entry->presentationDirty) continue;

        // Keep the selected conversion current until it finishes. Incoming frames
        // replace only the existing latest payload slot, not the converting revision.
        // Empty input is a clear and must invalidate immediately.
        if (backend != nullptr && backend->conversionBusy()
            && (entry->latestNativeImage.has_value() || entry->latestRangeFrame != nullptr))
        {
            // Viewport requests must not occupy the next conversion forever.
            // The next source reads the current viewport when it is selected.
            backend->prioritizePendingSource();
            continue;
        }
        const bool applied = applyLatestPayload(*entry);
        if (!self)
        {
            drainPassCompletions();
            return;
        }
        if (!applied) continue;
        didPresentActiveImage = didPresentActiveImage || target.id == m_activeSourceId;
    }

    if (!self)
    {
        drainPassCompletions();
        return;
    }
    if (didPresentActiveImage)
    {
        emit activeImagePresented();
        if (!self)
        {
            drainPassCompletions();
            return;
        }
    }
    // A waiter for a deferred replacement belongs to that replacement, not to
    // the old conversion. Grid completion also waits for already-applied pages.
    // Only the waiters detached at pass entry settle here; reentrant additions
    // during applyLatestPayload()/activeImagePresented stay for the next pass.
    // Decide on live visible backends AFTER callbacks: a backend added to
    // `visibleBackends` during the loop may have been destroyed inside
    // `applyLatestPayload()` or `activeImagePresented`, nulling its QPointer
    // without shrinking the array. With at least one live visible backend and
    // no detached waiters (the normal continuous-acquisition frame), skip
    // settlement entirely; with zero live visible backends, still route any
    // detached or entry-deferred waiters through the empty-backend cancel path.
    const bool hasLiveVisibleBackend = std::any_of(
        visibleBackends.cbegin(), visibleBackends.cend(),
        [](const QPointer<ImageViewBackend>& backend) { return backend != nullptr; });
    if (!hasLiveVisibleBackend)
    {
        if (!passCompletions.empty() || hasDeferredPresentationCompletions())
        {
            completePendingPresentations({}, std::move(passCompletions));
        }
    }
    else if (!passCompletions.empty())
    {
        completePendingPresentations(visibleBackends, std::move(passCompletions));
    }
}

int MultiSourceImageBackend::presentationIntervalMs() const
{
    QScreen* screen = nullptr;
    if (QWindow* window = this->window()->windowHandle())
    {
        screen = window->screen();
    }
    if (screen == nullptr)
    {
        screen = QGuiApplication::primaryScreen();
    }

    const qreal refreshRate = screen != nullptr ? screen->refreshRate() : 0.0;
    return refreshRate > 1.0 ? std::max(1, qRound(1000.0 / refreshRate)) : 16;
}

void MultiSourceImageBackend::releaseInactiveImageBackends()
{
    if (m_sourceLayout != GraphicsSourceLayout::Tabs)
    {
        return;
    }
    for (SourceEntry& entry : m_sources)
    {
        if (entry.id != m_activeSourceId) drainPresentationCompletions(entry.deferredCompletions);
        if (entry.id != m_activeSourceId && hasValidPayload(entry))
        {
            if (ImageViewBackend* const backend = entry.liveBackend(); backend != nullptr)
                backend->releaseDisplayBuffers();
        }
    }
}

void MultiSourceImageBackend::connectBackend(SourceEntry& entry)
{
    // Called only for a just-created or just-attached backend, but go through the
    // guarded accessor so a backend destroyed before wiring is never dereferenced
    // or wrapped in a QPointer.
    ImageViewBackend* const backend = entry.liveBackend();
    if (backend == nullptr)
    {
        return;
    }
    backend->setDiagnosticsEnabled(m_diagnosticsEnabled);
    const QString sourceId = entry.id;
    // The queued idle event may survive a remove/re-register of the same text id. Require the
    // current entry to still own the backend that emitted it.
    const QPointer<ImageViewBackend> backendGuard(backend);
    connect(backend, &ImageViewBackend::conversionIdle, this, [this, sourceId, backendGuard] {
        const auto* entry = source(sourceId);
        if (backendGuard && entry && entry->liveBackend() == backendGuard.data()
            && hasPendingPresentation(*entry))
            schedulePresentation();
    }, Qt::QueuedConnection);
    connect(backend, &ImageViewBackend::hoverInfoChanged, this, [this, sourceId](const QString& text)
    {
        if (presentsPage(sourceId))
        {
            emit hoverInfoChanged(text);
        }
    });
    connect(backend, &ImageViewBackend::zoomChanged, this, [this, sourceId](const qreal zoom)
    {
        if (m_activeSourceId == sourceId)
        {
            synchronizeActiveActions();
            emit zoomChanged(zoom);
        }
    });
    connect(backend,
            &ImageViewBackend::nativeTileDisplayedChanged,
            this,
            [this, sourceId](const bool displayed)
            {
                if (m_activeSourceId == sourceId)
                {
                    emit nativeTileDisplayedChanged(displayed);
                }
            });
    connect(backend, &ImageViewBackend::fitSamplingDisplayedChanged, this, [this, sourceId]
    {
        if (m_activeSourceId == sourceId)
            emit fitSamplingDisplayedChanged();
    });
    connect(backend,
            &ImageViewBackend::analysisRequestCreated,
            this,
            [this, sourceId](const AnalysisRequest& request)
            {
                // Selection effect first: a request activates the page that raised it.
                activate(sourceId);
                // Identity only: stamp the captured page id, then emit in the same order as before.
                AnalysisRequest qualifiedRequest = request;
                qualifyAnalysisRegion(qualifiedRequest.region, sourceId);
                emit analysisRequestCreated(std::move(qualifiedRequest));
            });
    connect(backend,
            &ImageViewBackend::analysisResultsClearRequested,
            this,
            &MultiSourceImageBackend::analysisResultsClearRequested);
    connect(backend,
            &ImageViewBackend::lineProfileRemoved,
            this,
            [this, sourceId](const std::uint64_t lineProfileId)
            {
                emit lineProfileRemoved({sourceId, lineProfileId});
            });
    connect(backend,
            &ImageViewBackend::analysisRegionChanged,
            this,
            [this, sourceId](AnalysisRegion region)
            {
                qualifyAnalysisRegion(region, sourceId);
                emit analysisRegionChanged(std::move(region));
            });
    connect(backend,
            &ImageViewBackend::analysisRegionRemoved,
            this,
            [this, sourceId](const std::uint64_t regionId)
            {
                emit analysisRegionRemoved({sourceId, regionId});
            });
}

void MultiSourceImageBackend::completePendingPresentations(
    const QVarLengthArray<QPointer<ImageViewBackend>, 8>& presentedBackends,
    std::vector<std::function<void()>> completions)
{
    if (presentedBackends.isEmpty())
    {
        // Cancelled display: settle this pass's detached waiters plus every
        // entry-deferred waiter. All are moved out before any callback runs,
        // so waiters added reentrantly during the drain stay queued in
        // m_presentationCompletions for the next pass.
        for (auto& entry : m_sources)
        {
            while (!entry.deferredCompletions.empty())
            {
                completions.push_back(std::move(entry.deferredCompletions.front()));
                entry.deferredCompletions.pop_front();
            }
        }
        drainPresentationCompletions(completions);
        return;
    }
    QPointer<MultiSourceImageBackend> self(this);
    if (completions.empty())
    {
        return;
    }

    // The pass waiters were detached at pass entry: every share below may
    // synchronously run user callbacks (directly, deferred through a
    // still-dirty entry, or through `backend->whenPresented()`) that mutate
    // `m_sources` or destroy this host. No remaining waiter may be dropped
    // or settled through a dead `this`.
    struct CompletionGroup
    {
        qsizetype remaining = 0;
        std::function<void()> completion;
    };
    for (auto& completion : completions)
    {
        auto group = std::make_shared<CompletionGroup>();
        group->remaining = presentedBackends.size();
        group->completion = std::move(completion);
        for (const QPointer<ImageViewBackend>& presentedBackend : presentedBackends)
        {
            auto stepCompletion = [group]()
            {
                --group->remaining;
                if (group->remaining == 0 && group->completion)
                {
                    group->completion();
                }
            };
            // A presented backend may have been destroyed by a callback since the
            // presentation pass collected it, and an earlier waiter's callback may
            // have destroyed this host: either way this share settles directly
            // instead of dereferencing a dead backend or a dead `this`, and the
            // loop proceeds to the remaining waiters and backends.
            ImageViewBackend* const backend = presentedBackend.data();
            if (backend == nullptr || self == nullptr)
            {
                stepCompletion();
                continue;
            }
            auto entry = std::find_if(m_sources.begin(), m_sources.end(), [backend](const auto& source) {
                return source.liveBackend() == backend;
            });
            if (entry != m_sources.end() && entry->presentationDirty)
                entry->deferredCompletions.push_back(std::move(stepCompletion));
            else backend->whenPresented(std::move(stepCompletion));
        }
    }
}

void MultiSourceImageBackend::activateSourceControlsParentLayout(const bool wasHidden)
{
    if (m_sourceControls->isHidden())
    {
        // A hidden layout item keeps its last geometry; zero the height so the
        // strip reserves nothing (hidden at 0/1 attached tabs, #854 F2b).
        m_sourceControls->resize(m_sourceControls->width(), 0);
    }
    if (m_sourceControls->isHidden() == wasHidden)
    {
        return;
    }
    // Hidden source controls must surrender their reserved height (and shown
    // ones reclaim it) immediately, not at the next incidental polish: the
    // frame layout activation is cheap and runs only on visibility changes.
    if (QWidget* parent = m_sourceControls->parentWidget(); parent != nullptr)
    {
        if (QLayout* layout = parent->layout(); layout != nullptr)
        {
            layout->activate();
        }
    }
}

void MultiSourceImageBackend::syncSourceControlsVisibility()
{
    updateTabBarDragMode();
    const bool wasHidden = m_sourceControls->isHidden();
    if (m_sourceControlsSuppressed)
    {
        m_sourceControls->setVisible(false);
        m_sourceLayoutAction->setVisible(false);
        m_tabBar->setVisible(false);
        activateSourceControlsParentLayout(wasHidden);
        return;
    }

    if (m_hostManaged)
    {
        // #854 F2b: the strip counts attached logical tabs only, never the 2D
        // kind filter. Hidden at 0/1 attached tabs with zero reserved height,
        // visible at >= 2 in Tabs mode (including 3D active tabs), hidden in
        // effective Grid. The layout action stays reachable in Grid.
        const bool multipleTabs = m_attachedTabs.size() >= 2;
        const bool stripVisible = multipleTabs && m_sourceLayout == GraphicsSourceLayout::Tabs;
        m_sourceControls->setVisible(stripVisible);
        m_tabBar->setVisible(stripVisible);
        m_sourceLayoutAction->setVisible(m_gridEligibleCount >= 2);
        activateSourceControlsParentLayout(wasHidden);
        return;
    }

    QVector<SourceEntry*> visibleSources = layoutPages();
    const bool multipleSources = visibleSources.size() > 1;
    m_sourceControls->setVisible(
        multipleSources
        && m_sourceControlsAllowed
        && m_sourceLayout == GraphicsSourceLayout::Tabs);
    m_sourceLayoutAction->setVisible(multipleSources && m_sourceControlsAllowed);
    m_tabBar->setVisible(multipleSources && m_sourceLayout == GraphicsSourceLayout::Tabs);
    activateSourceControlsParentLayout(wasHidden);
}

void MultiSourceImageBackend::setSourceControlsSuppressed(const bool suppressed)
{
    if (m_sourceControlsSuppressed == suppressed)
    {
        return;
    }
    m_sourceControlsSuppressed = suppressed;
    syncSourceControlsVisibility();
    refreshAttachedTabActionButtons();
}

void MultiSourceImageBackend::rebuildLayout()
{
    QVector<SourceEntry*> pages = layoutPages();
    // `repairActiveSelection()` applies a payload, whose synchronous callbacks
    // may clear or replace entries and invalidate the raw `pages` pointers.
    // Snapshot the ids first, then re-resolve every page afresh.
    QStringList pageIds;
    pageIds.reserve(pages.size());
    for (const SourceEntry* entry : pages)
    {
        pageIds.push_back(entry->id);
    }
    QPointer<MultiSourceImageBackend> self(this);
    repairActiveSelection(pages);
    if (!self) return;
    pages.clear();
    for (const QString& id : std::as_const(pageIds))
    {
        if (SourceEntry* entry = source(id))
        {
            pages.push_back(entry);
        }
    }
    if (pages.isEmpty())
    {
        pages.push_back(&m_sources.front());
    }

    QStringList visibleSourceIds;
    visibleSourceIds.reserve(pages.size());
    for (const SourceEntry* entry : pages)
    {
        visibleSourceIds.push_back(entry->id);
    }
    // Hiding and re-adding pages sends Leave/Enter to the viewport under the
    // pointer. A live source must not repeat that per frame, because it would
    // clear the hover readout and mark the pointer as outside the view.
    if (m_layoutApplied
        && m_appliedVisibleSourceIds == visibleSourceIds
        && m_appliedActiveSourceId == m_activeSourceId
        && m_appliedLayout == m_sourceLayout
        && m_appliedSourceControlsAllowed == m_sourceControlsAllowed)
    {
        syncSourceControlsVisibility();
        return;
    }
    m_layoutApplied = true;
    m_appliedVisibleSourceIds = visibleSourceIds;
    m_appliedActiveSourceId = m_activeSourceId;
    m_appliedLayout = m_sourceLayout;
    m_appliedSourceControlsAllowed = m_sourceControlsAllowed;

    arrangeLayoutPages(pages);
}

bool MultiSourceImageBackend::retainsActiveSelection(const SourceEntry& entry) const
{
    return isDisplayable(entry)
        || (!m_presentationEnabled && !m_sourceControlsAllowed && hasValidPayload(entry));
}

void MultiSourceImageBackend::repairActiveSelection(const QVector<SourceEntry*>& pages)
{
    if (m_hostManaged && m_sourceLayout == GraphicsSourceLayout::Grid && source(m_activeSourceId) != nullptr)
    {
        // Grid cells are host-selected claims (mixed kinds); the Tabs kind
        // filter must not repair the active cell back to the first cell.
        return;
    }
    const SourceEntry* current = source(m_activeSourceId);
    if (current != nullptr && retainsActiveSelection(*current))
    {
        return;
    }
    // The fallback page becomes active for presentation only; no selection notification is emitted.
    m_activeSourceId = pages.front()->id;
    QPointer<MultiSourceImageBackend> self(this);
    (void)applyLatestPayload(*activeEntry());
    // The apply may have run callbacks that mutated or destroyed host state;
    // callers re-resolve entries by id instead of reusing `pages` pointers.
    if (!self) return;
}

void MultiSourceImageBackend::arrangeLayoutPages(const QVector<SourceEntry*>& pages)
{
    QPointer<MultiSourceImageBackend> self(this);
    QStringList pageIds;
    pageIds.reserve(pages.size());
    for (const SourceEntry* entry : pages)
    {
        pageIds.push_back(entry->id);
    }
    QVector<QPointer<QWidget>> existingPages;
    existingPages.reserve(m_sources.size());
    for (const SourceEntry& entry : m_sources)
    {
        existingPages.push_back(entry.page);
    }
    for (const QPointer<QWidget>& page : std::as_const(existingPages))
    {
        if (page != nullptr && m_viewLayout != nullptr)
        {
            m_viewLayout->removeWidget(page.data());
            page->hide();
        }
        if (!self)
        {
            return;
        }
    }

    syncSourceControlsVisibility();
    if (!self)
    {
        return;
    }
    const bool multipleSources = m_hostManaged
        ? (m_sourceLayout == GraphicsSourceLayout::Grid ? pageIds.size() > 1 : m_attachedTabs.size() >= 2)
        : pageIds.size() > 1;
    synchronizeSelectors(layoutPages());
    if (!self)
    {
        return;
    }

    if (multipleSources && m_sourceLayout == GraphicsSourceLayout::Grid)
    {
        const int columns = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(pageIds.size()))));
        for (int index = 0; index < pageIds.size(); ++index)
        {
            const QString& pageId = pageIds[index];
            SourceEntry* entry = source(pageId);
            if (entry == nullptr || !entry->hasLiveWidgets())
            {
                return;
            }
            if (QLabel* const titleLabel = entry->liveTitleLabel(); titleLabel != nullptr)
            {
                titleLabel->show();
                if (!self)
                {
                    return;
                }
                entry = source(pageId);
                if (entry == nullptr || !entry->hasLiveWidgets())
                {
                    return;
                }
            }
            QWidget* const pageWidget = entry->page.data();
            m_viewLayout->addWidget(pageWidget, index / columns, index % columns);
            if (!self)
            {
                return;
            }
            entry = source(pageId);
            if (entry == nullptr || !entry->hasLiveWidgets() || entry->page.data() != pageWidget)
            {
                return;
            }
            pageWidget->show();
            if (!self)
            {
                return;
            }
            entry = source(pageId);
            if (entry == nullptr || !entry->hasLiveWidgets() || entry->page.data() != pageWidget)
            {
                return;
            }
        }
    }
    else
    {
        const SourceEntry* const initialActive = activeEntry();
        const QString activeId = initialActive != nullptr ? initialActive->id : QString();
        SourceEntry* entry = activeId.isEmpty() ? nullptr : source(activeId);
        if (entry != nullptr)
        {
            if (!entry->hasLiveWidgets())
            {
                return;
            }
            if (QLabel* const titleLabel = entry->liveTitleLabel(); titleLabel != nullptr)
            {
                titleLabel->hide();
                if (!self)
                {
                    return;
                }
                entry = source(activeId);
                if (entry == nullptr || !entry->hasLiveWidgets())
                {
                    return;
                }
            }
            QWidget* const pageWidget = entry->page.data();
            m_viewLayout->addWidget(pageWidget, 0, 0);
            if (!self)
            {
                return;
            }
            entry = source(activeId);
            if (entry == nullptr || !entry->hasLiveWidgets() || entry->page.data() != pageWidget)
            {
                return;
            }
            pageWidget->show();
            if (!self)
            {
                return;
            }
            entry = source(activeId);
            if (entry == nullptr || !entry->hasLiveWidgets() || entry->page.data() != pageWidget)
            {
                return;
            }
        }
    }
    restoreHoverUnderPointer();
    if (!self)
    {
        return;
    }
    if (m_hasMultipleSources != multipleSources)
    {
        m_hasMultipleSources = multipleSources;
        emit multiSourceAvailabilityChanged(multipleSources);
    }
}

void MultiSourceImageBackend::restoreHoverUnderPointer()
{
    const QPoint global = QCursor::pos();
    QVector<QPair<QPointer<QWidget>, QPointer<ImageViewBackend>>> candidates;
    candidates.reserve(m_sources.size());
    for (const SourceEntry& entry : m_sources)
    {
        if (!entry.hasLiveWidgets() || !entry.page->isVisible())
        {
            continue;
        }
        candidates.push_back({entry.page, QPointer<ImageViewBackend>(entry.liveBackend())});
    }
    for (const auto& [page, backend] : std::as_const(candidates))
    {
        if (page == nullptr || backend == nullptr || !page->isVisible())
        {
            continue;
        }
        const QPoint local = page->mapFromGlobal(global);
        if (!page->rect().contains(local))
        {
            continue;
        }
        if (ImageViewWidget* const viewWidget = backend->widget(); viewWidget != nullptr)
        {
            viewWidget->republishHover();
        }
        return;
    }
}

void MultiSourceImageBackend::synchronizeSelectors(const QVector<SourceEntry*>& visibleSources)
{
    if (m_hostManaged)
    {
        syncAttachedTabStripSelectors();
        return;
    }
    const QSignalBlocker tabBlocker(m_tabBar);
    const QSignalBlocker layoutBlocker(m_sourceLayoutAction);

    while (m_tabBar->count() > 0)
    {
        m_tabBar->removeTab(m_tabBar->count() - 1);
    }
    int activeIndex = 0;
    for (int index = 0; index < visibleSources.size(); ++index)
    {
        SourceEntry* entry = visibleSources[index];
        const int tabIndex = m_tabBar->addTab(entry->title);
        m_tabBar->setTabData(tabIndex, entry->id);
        if (entry->id == m_activeSourceId)
        {
            activeIndex = index;
        }
    }
    m_tabBar->setCurrentIndex(activeIndex);
    m_sourceLayoutAction->setChecked(m_sourceLayout == GraphicsSourceLayout::Grid);
}

void MultiSourceImageBackend::synchronizeActiveActions()
{
    const QSignalBlocker fitBlocker(m_actionFit);
    if (ImageViewBackend* const backend = activeBackend(); backend != nullptr)
        m_actionFit->setChecked(backend->actionFit()->isChecked());
}

void MultiSourceImageBackend::activate(const QString& sourceId)
{
    SourceEntry* entry = source(sourceId);
    if (!entry || m_activeSourceId == entry->id)
    {
        return;
    }
    QPointer<MultiSourceImageBackend> self(this);
    SourceEntry* previousEntry = activeEntry();
    const QString incomingId = entry->id;
    m_activeSourceId = incomingId;
    releaseOutgoingTabsPage(*previousEntry, *entry);
    if (!self) return;
    // The release above may have run callbacks that replaced the incoming
    // entry: re-resolve it instead of reusing the pre-call pointer. Applying
    // clears `dirty` itself after revalidation, so nothing writes through a
    // stale entry here.
    if (SourceEntry* const current = source(incomingId); current != nullptr)
    {
        (void)applyLatestPayload(*current);
        if (!self) return;
    }
    rebuildLayout();
    if (!self) return;
    synchronizeActiveActions();
    emit activeSourceChanged(activeSource());
}

void MultiSourceImageBackend::releaseOutgoingTabsPage(const SourceEntry& outgoing,
                                                      const SourceEntry& incoming)
{
    // Render/backing release only: deferred completions and native-only retention are separate rules.
    if (m_sourceLayout != GraphicsSourceLayout::Tabs
        || &outgoing == &incoming
        || !hasValidPayload(outgoing))
    {
        return;
    }
    if (ImageViewBackend* const backend = outgoing.liveBackend(); backend != nullptr)
        backend->releaseDisplayBuffers();
}

void MultiSourceImageBackend::notePendingPayloadDropped(
    const SourceEntry& entry,
    const graphics::PresentationPaintCounters::ContributionOutcome outcome) const noexcept
{
    const bool hadValidPayload = hasValidPayload(entry);
    if (m_paintCounters != nullptr
        && entry.sourceSlotIndex != graphics::PresentationPaintCounters::kInvalidSlotIndex
        && entry.presentationDirty
        && hadValidPayload
        && presentationActive()
        && presentsPage(entry.id))
    {
        m_paintCounters->noteSourceOutcome(entry.sourceSlotIndex, outcome);
    }
}
