#pragma once

/**
 * @file TabLayout.h
 * @brief Strip order and Grid cells of the tabs attached to one viewer.
 *
 * Holds the order the user gave the tabs, the Grid cell each tab claims, and
 * whether the viewer shows Tabs or Grid. It is internal, knows no widgets, and
 * runs no callbacks. The slots it reads stay with the caller; a claim pointer
 * is valid until the next `recomputeClaims()`.
 */

#include "engine/source/SourceTabs.h"

#include <QString>
#include <QStringList>

#include <utility>
#include <vector>

namespace graphics::source
{

/** Source-qualified 2D target of one Grid claim (#854 F2b, D-854-4). */
struct GridTargetKey
{
    GraphicsSourceBinding binding;
    bool isRange = false;
    std::string resourceId;

    [[nodiscard]] friend bool operator==(const GridTargetKey& left, const GridTargetKey& right)
    {
        return left.binding == right.binding && left.isRange == right.isRange && left.resourceId == right.resourceId;
    }
};

/** Grid cell of one participating tab. */
struct GridClaim
{
    QString tabId;
    GridTargetKey target;

    /** 2D display mode that renders the claimed target. */
    [[nodiscard]] GraphicsDisplayMode mode() const noexcept
    {
        return target.isRange ? GraphicsDisplayMode::Range2D : GraphicsDisplayMode::Image2D;
    }
    [[nodiscard]] friend bool operator==(const GridClaim& left, const GridClaim& right)
    {
        return left.tabId == right.tabId && left.target == right.target;
    }
};

class TabLayout final
{
public:
    using Slots = std::vector<SourceSlot>;

    /**
     * @brief Attached tab IDs in strip order (#843).
     * @details Tabs placed by the user first, then the rest in materialization (slot page) order.
     *          A tab recreated after Close therefore follows the placed ones.
     */
    [[nodiscard]] QStringList orderedTabIds(const Slots& sources) const;
    /** Places the attached tabs of `tabIds` in that order; false when the strip order stays the same. */
    bool reorder(const Slots& sources, const QStringList& tabIds);
    /** Replaces the user order as given. */
    void setUserOrder(QStringList tabIds) { m_userOrder = std::move(tabIds); }
    /** Drops one tab from the user order. */
    void forget(const QString& tabId) { m_userOrder.removeAll(tabId); }
    /** Drops every tab that is no longer attached, so a later Attach Back appends at the end. */
    void pruneUserOrder(const Slots& sources);

    /**
     * @brief Recomputes the deterministic 2-pass Grid claims over all attached tabs.
     * @details Pass 1: 2D-anchored tabs claim their own anchor. Pass 2: 3D-anchored tabs in strip
     *          order claim their first unclaimed cohort 2D target, image before range. Tabs without
     *          a 2D resource take no part (D-854-4). Needed only when tabs or their order change,
     *          never on selection alone.
     */
    void recomputeClaims(const Slots& sources);
    /** Claims in strip order. */
    [[nodiscard]] const std::vector<GridClaim>& claims() const noexcept { return m_claims; }
    /** Claim of one tab, or null; allocates nothing. */
    [[nodiscard]] const GridClaim* claimForTab(const QString& tabId) const;
    /**
     * Claim to select instead of a tab that lost its own in the latest recompute: the one that took
     * its target, or the first. Null when the tab lost none or no claim is left.
     */
    [[nodiscard]] const GridClaim* replacementFor(const QString& tabId) const;
    /** True once when the latest recompute changed a claim or their order. */
    [[nodiscard]] bool takeClaimsChanged() noexcept { return std::exchange(m_claimsChanged, false); }
    /** Grid needs at least two cells. */
    [[nodiscard]] bool gridAvailable() const noexcept { return m_claims.size() >= 2; }

    /** Layout the user or host asked for. */
    [[nodiscard]] GraphicsSourceLayout preference() const noexcept { return m_preference; }
    void setPreference(GraphicsSourceLayout layout) noexcept { m_preference = layout; }
    /** False after selecting something that is not a Grid cell; keeps the viewer in Tabs until reset. */
    [[nodiscard]] bool selectionFitsGrid() const noexcept { return m_selectionFitsGrid; }
    void setSelectionFitsGrid(bool fits) noexcept { m_selectionFitsGrid = fits; }
    /** Layout in effect since the latest `updateEffective()`. */
    [[nodiscard]] GraphicsSourceLayout effective() const noexcept { return m_effective; }
    [[nodiscard]] bool isGrid() const noexcept { return m_effective == GraphicsSourceLayout::Grid; }
    /** Derives the effective layout from the preference, the available cells and the selection. */
    void updateEffective() noexcept;

private:
    QStringList m_userOrder;
    std::vector<GridClaim> m_claims;
    std::vector<GridClaim> m_previousClaims;
    bool m_claimsChanged = false;
    bool m_selectionFitsGrid = true;
    GraphicsSourceLayout m_preference = GraphicsSourceLayout::Tabs;
    GraphicsSourceLayout m_effective = GraphicsSourceLayout::Tabs;
};

} // namespace graphics::source
