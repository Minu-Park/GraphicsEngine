#include "GraphicsViewer.h"

#include "engine/backends/MultiSourceImageBackend.h"
#include "engine/chrome/GraphicsEngineChrome.h"

#include <QLayout>
#include <QPointer>
#include <QStatusBar>
#include <QTabBar>
#include <algorithm>

bool GraphicsViewer::attachDragIdentity(QString& tabId, QString& title) const
{
    // #890: same traversal as attachBack() — first active slot, first hosted
    // page — independent of 2D-only state, so 3D-only tabs qualify identically.
    for (const SourceSlot& slot : m_sourceState.sourceSlots)
    {
        if (!slot.active || slot.pages.empty())
        {
            continue;
        }
        const PageEntry& entry = slot.pages.front();
        tabId = entry.pageId;
        title = entry.title.isEmpty() ? tr("Tab") : entry.title;
        return !tabId.isEmpty();
    }
    return false;
}

GraphicsViewer* GraphicsViewer::attachDragEligibleOwner(const QString& tabId)
{
    if (!isDetachedView() || tabId.isEmpty())
    {
        return nullptr;
    }
    GraphicsViewer* const owner = authoritativeOwner();
    if (owner == nullptr || owner == this || owner->m_imageBackend == nullptr)
    {
        return nullptr;
    }
    if (!owner->isVisible())
    {
        return nullptr;
    }
    const QWidget* const ownerWindow = owner->window();
    if (ownerWindow == nullptr || ownerWindow->isMinimized())
    {
        return nullptr;
    }
    if (owner->m_viewportOnly || owner->m_effectiveSourceLayout != GraphicsSourceLayout::Tabs)
    {
        return nullptr;
    }
    // The reservation/anchor must still name this host for this exact tab.
    const auto reserved = owner->m_detachedTabBindings.constFind(tabId);
    if (reserved == owner->m_detachedTabBindings.cend()
        || owner->m_detachedTabHosts.value(tabId).data() != this)
    {
        return nullptr;
    }
    return owner;
}

QString GraphicsViewer::attachDragOwnerTag() const
{
    // Unique for this view's lifetime; only compared while this view lives.
    return QStringLiteral("detached-%1").arg(reinterpret_cast<quintptr>(this), 0, 16);
}

void GraphicsViewer::cancelAttachDrag()
{
    GraphicsViewer* owner = m_attachDragOwner.data();
    if (owner == nullptr)
    {
        GraphicsViewer* const authoritative = authoritativeOwner();
        if (authoritative != nullptr && authoritative != this)
        {
            owner = authoritative;
        }
    }
    const QPointer<GraphicsViewer> self(this);
    const QPointer<GraphicsViewer> ownerGuard(owner);
    if (ownerGuard != nullptr && ownerGuard->m_imageBackend != nullptr)
    {
        ownerGuard->m_imageBackend->clearAttachDragGhost(attachDragOwnerTag());
    }
    if (!self)
    {
        return;
    }
    m_attachDragActive = false;
    m_attachDragOwner = nullptr;
    m_attachDragTabId.clear();
    m_attachDragTitle.clear();
    m_attachDragInsertIndex = -1;
}

bool GraphicsViewer::updateAttachDrag(const QPoint& globalPos)
{
    const QPointer<GraphicsViewer> self(this);
    QString tabId;
    QString title;
    if (!attachDragIdentity(tabId, title))
    {
        cancelAttachDrag();
        return false;
    }
    GraphicsViewer* const owner = attachDragEligibleOwner(tabId);
    if (owner == nullptr)
    {
        cancelAttachDrag();
        return false;
    }
    const QPointer<GraphicsViewer> ownerGuard(owner);
    const QString ownerTag = attachDragOwnerTag();
    MultiSourceImageBackend* const backend = owner->m_imageBackend;

    // Strip-band hit test in owner-local coordinates (#890): the visible
    // strip qualifies from 12px above it; a hidden 0/1-tab strip previews
    // from 36px above the status bar (or the owner bottom), so the band that
    // opens the 28px strip is a strict subset of the band that then keeps it
    // open — zero flicker. The upper viewport canvas never qualifies.
    const QPoint ownerLocal = owner->mapFromGlobal(globalPos);
    if (!owner->rect().contains(ownerLocal))
    {
        if (self && ownerGuard)
        {
            backend->clearAttachDragGhost(ownerTag);
        }
        if (self)
        {
            m_attachDragActive = false;
            m_attachDragOwner = nullptr;
            m_attachDragInsertIndex = -1;
        }
        return false;
    }
    QWidget* const strip = backend->sourceControlsWidget();
    QWidget* const statusBar = owner->m_chrome != nullptr ? owner->m_chrome->statusBar() : nullptr;
    int stripTop = 0;
    if (strip != nullptr && strip->isVisible())
    {
        stripTop = std::max(0, strip->mapTo(owner, QPoint(0, 0)).y() - 12);
    }
    else
    {
        const int statusTop = (statusBar != nullptr && statusBar->isVisible())
            ? statusBar->mapTo(owner, QPoint(0, 0)).y()
            : owner->height();
        stripTop = std::max(0, statusTop - 36);
    }
    if (ownerLocal.y() < stripTop || ownerLocal.y() >= owner->height())
    {
        if (self && ownerGuard)
        {
            backend->clearAttachDragGhost(ownerTag);
        }
        if (self)
        {
            m_attachDragActive = false;
            m_attachDragOwner = nullptr;
            m_attachDragInsertIndex = -1;
        }
        return false;
    }

    const int attachedCount = owner->attachedTabCount();
    const bool stripWasVisible = strip != nullptr && strip->isVisible();
    int insertIndex = attachedCount;
    if (stripWasVisible)
    {
        insertIndex = backend->attachDropIndexForGlobalPos(globalPos);
        if (insertIndex < 0)
        {
            insertIndex = attachedCount;
        }
        backend->setAttachDragGhost(ownerTag, title, insertIndex);
    }
    else
    {
        // Hidden strip: show the ghost at the end first so the strip lays
        // out, then re-evaluate against the real tab rects — even a single
        // move straight onto index 0 places the ghost accurately.
        backend->setAttachDragGhost(ownerTag, title, attachedCount);
        if (!self || !ownerGuard)
        {
            return false;
        }
        if (owner->layout() != nullptr)
        {
            owner->layout()->activate();
        }
        if (strip != nullptr && strip->layout() != nullptr)
        {
            strip->layout()->activate();
        }
        if (backend->m_tabBar != nullptr && backend->m_tabBar->width() > 0)
        {
            const int recomputed = backend->attachDropIndexForGlobalPos(globalPos);
            if (recomputed >= 0 && recomputed != attachedCount)
            {
                insertIndex = recomputed;
                backend->setAttachDragGhost(ownerTag, title, insertIndex);
            }
        }
    }
    if (!self || !ownerGuard)
    {
        return false;
    }
    const int ghostIndex = backend->attachDragGhostIndex();
    m_attachDragActive = true;
    m_attachDragOwner = ownerGuard.data();
    m_attachDragTabId = tabId;
    m_attachDragTitle = title;
    m_attachDragInsertIndex = ghostIndex >= 0 ? ghostIndex : insertIndex;
    return true;
}

bool GraphicsViewer::finishAttachDrag(const QPoint& globalPos)
{
    if (!isDetachedView())
    {
        return false;
    }
    const QPointer<GraphicsViewer> self(this);
    QString tabId;
    QString title;
    if (!attachDragIdentity(tabId, title))
    {
        cancelAttachDrag();
        return false;
    }
    GraphicsViewer* const owner = attachDragEligibleOwner(tabId);
    if (owner == nullptr)
    {
        cancelAttachDrag();
        return false;
    }
    const QPointer<GraphicsViewer> ownerGuard(owner);
    // Rollback position on this detached host, captured before the take
    // (same seam as a refused Detach placement, #890).
    const qsizetype originalIndex = userOrderedAttachedTabIds().indexOf(tabId);

    if (!updateAttachDrag(globalPos))
    {
        if (self)
        {
            cancelAttachDrag();
        }
        return false;
    }
    if (!self || !ownerGuard)
    {
        return false;
    }
    // Re-read the exact tab/index the recompute settled on; identity or
    // index drift since the eligibility check aborts the drop cleanly.
    if (m_attachDragTabId != tabId)
    {
        cancelAttachDrag();
        return false;
    }
    const int insertIndex = m_attachDragInsertIndex;
    const QString ownerTag = attachDragOwnerTag();
    // Clear the ghost BEFORE transferring so the strip is clean for the take.
    ownerGuard->m_imageBackend->clearAttachDragGhost(ownerTag);
    if (!self || !ownerGuard)
    {
        return false;
    }
    m_attachDragActive = false;
    m_attachDragOwner = nullptr;
    m_attachDragInsertIndex = -1;
    return transferAttachDragTab(self, ownerGuard, tabId, originalIndex, insertIndex);
}
