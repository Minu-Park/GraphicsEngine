#include "engine/source/TabLayout.h"

#include <algorithm>
#include <optional>

namespace graphics::source
{
namespace
{
struct AttachedTab
{
    const SourceSlot* slot = nullptr;
    const PageEntry* tab = nullptr;
};

/** Attached tabs: the placed ones in user order, then the rest in materialization order. */
std::vector<AttachedTab> orderedTabs(const TabLayout::Slots& sources, const QStringList& userOrder)
{
    std::vector<AttachedTab> tabs;
    for (const SourceSlot& slot : sources)
    {
        if (!slot.active) continue;
        for (const PageEntry& tab : slot.pages) tabs.push_back({&slot, &tab});
    }
    auto next = tabs.begin();
    for (const QString& tabId : userOrder)
    {
        const auto found = std::find_if(next, tabs.end(), [&](const AttachedTab& item) { return item.tab->pageId == tabId; });
        if (found == tabs.end()) continue;
        std::rotate(next, found, found + 1);
        ++next;
    }
    return tabs;
}

const GridClaim* findClaim(const std::vector<GridClaim>& claims, const QString& tabId)
{
    const auto found = std::find_if(claims.begin(), claims.end(), [&](const GridClaim& claim) { return claim.tabId == tabId; });
    return found == claims.end() ? nullptr : &*found;
}

QStringList idsOf(const std::vector<AttachedTab>& tabs)
{
    QStringList ids;
    ids.reserve(static_cast<qsizetype>(tabs.size()));
    for (const AttachedTab& item : tabs) ids.push_back(item.tab->pageId);
    return ids;
}
} // namespace

QStringList TabLayout::orderedTabIds(const Slots& sources) const { return idsOf(orderedTabs(sources, m_userOrder)); }

bool TabLayout::reorder(const Slots& sources, const QStringList& tabIds)
{
    const QStringList current = orderedTabIds(sources);
    QStringList order;
    for (const QString& tabId : tabIds)
    {
        if (current.contains(tabId) && !order.contains(tabId)) order.push_back(tabId);
    }
    if (order == current) return false;
    m_userOrder = std::move(order);
    return true;
}

void TabLayout::pruneUserOrder(const Slots& sources)
{
    const QStringList attached = orderedTabIds(sources);
    m_userOrder.removeIf([&](const QString& tabId) { return !attached.contains(tabId); });
    m_userOrder.removeDuplicates();
}

void TabLayout::recomputeClaims(const Slots& sources)
{
    const std::vector<AttachedTab> tabs = orderedTabs(sources, m_userOrder);
    std::vector<std::optional<GridTargetKey>> targets(tabs.size());
    const auto is2D = [](const PageEntry& tab) {
        return tab.anchorKind == DataTabAnchorKind::Image || tab.anchorKind == DataTabAnchorKind::Range;
    };
    for (std::size_t index = 0; index < tabs.size(); ++index)
    {
        const auto& [slot, tab] = tabs[index];
        if (is2D(*tab)) targets[index] = GridTargetKey{slot->binding, tab->anchorKind == DataTabAnchorKind::Range, tab->resourceId};
    }
    for (std::size_t index = 0; index < tabs.size(); ++index)
    {
        const auto& [slot, tab] = tabs[index];
        if (is2D(*tab)) continue;
        const TabCohort cohort = resolveTabCohort(*slot, *tab);
        for (const bool range : {false, true})
        {
            GridTargetKey candidate{slot->binding, range, cohort[range ? 1 : 0]};
            if (candidate.resourceId.empty() || std::find(targets.begin(), targets.end(), candidate) != targets.end()) continue;
            targets[index] = std::move(candidate);
            break;
        }
    }
    m_previousClaims = std::exchange(m_claims, {});
    for (std::size_t index = 0; index < tabs.size(); ++index)
    {
        if (targets[index].has_value()) m_claims.push_back({tabs[index].tab->pageId, std::move(*targets[index])});
    }
    m_claimsChanged = m_claims != m_previousClaims;
}

const GridClaim* TabLayout::claimForTab(const QString& tabId) const { return findClaim(m_claims, tabId); }

const GridClaim* TabLayout::replacementFor(const QString& tabId) const
{
    const GridClaim* const previous = findClaim(m_previousClaims, tabId);
    if (previous == nullptr || claimForTab(tabId) != nullptr || m_claims.empty()) return nullptr;
    const auto taker = std::find_if(m_claims.begin(), m_claims.end(),
                                    [&](const GridClaim& claim) { return claim.target == previous->target; });
    return taker == m_claims.end() ? &m_claims.front() : &*taker;
}

void TabLayout::updateEffective() noexcept
{
    m_effective = m_preference == GraphicsSourceLayout::Grid && gridAvailable() && m_selectionFitsGrid
        ? GraphicsSourceLayout::Grid : GraphicsSourceLayout::Tabs;
}

} // namespace graphics::source
