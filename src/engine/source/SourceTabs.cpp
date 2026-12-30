#include "engine/source/SourceTabs.h"

#include <GraphicsEngine/GraphicsFrame.h>

#include <QUtf8StringView>

#include <algorithm>
#include <set>
#include <string_view>
#include <type_traits>

namespace graphics::source
{
namespace
{
int kindOf(const DataTabAnchorKind kind) noexcept { return static_cast<int>(kind); }

/** The Range that an image descriptor explicitly names as its registration target, if present. */
const GraphicsRangeResource* registeredRangeTarget(const GraphicsFrame& root,
                                                   const GraphicsImageResource& image) noexcept
{
    if (image.descriptor.registeredResourceId.empty()) return nullptr;
    const auto target = std::find_if(root.ranges().begin(), root.ranges().end(),
        [&image](const GraphicsRangeResource& range) {
            return range.descriptor.id == image.descriptor.registeredResourceId;
        });
    return target == root.ranges().end() ? nullptr : &*target;
}

const GraphicsImageResource* registeredImageForRange(const GraphicsFrame& root,
                                                     const GraphicsRangeResource& range) noexcept
{
    const auto image = std::find_if(root.images().begin(), root.images().end(),
        [&range](const GraphicsImageResource& resource) {
            return !resource.descriptor.registeredResourceId.empty()
                && resource.descriptor.registeredResourceId == range.descriptor.id;
        });
    return image == root.images().end() ? nullptr : &*image;
}

/** An explicit registration target decides the cohort group; otherwise the image uses its own. */
std::string_view imageCohortGroup(const GraphicsFrame& root, const GraphicsImageResource& image) noexcept
{
    if (const auto* target = registeredRangeTarget(root, image)) return target->descriptor.groupId;
    return image.descriptor.groupId;
}

/**
 * True when the user closed this tab and the commit was admitted no later than that. Such a
 * commit was accepted before the close, so it must not bring the tab back (#844).
 */
bool isFenced(const SourceSlot& slot, const DataTabAnchorKind kind, const std::string& id,
              const std::uint64_t admissionSequence) noexcept
{
    return std::any_of(slot.closedIndependentRoles.begin(), slot.closedIndependentRoles.end(),
        [&](const auto& closed) {
            return closed.first.first == kindOf(kind) && closed.first.second == id
                && admissionSequence <= closed.second;
        });
}
} // namespace

PageEntry* findTabEntry(SourceSlot& slot, const QString& tabId) noexcept
{
    const auto found = std::find_if(slot.pages.begin(), slot.pages.end(),
                                    [&tabId](const PageEntry& entry) { return entry.pageId == tabId; });
    return found == slot.pages.end() ? nullptr : &*found;
}

const PageEntry* findTabEntry(const SourceSlot& slot, const QString& tabId) noexcept
{
    const auto found = std::find_if(slot.pages.begin(), slot.pages.end(),
                                    [&tabId](const PageEntry& entry) { return entry.pageId == tabId; });
    return found == slot.pages.end() ? nullptr : &*found;
}

QString pageIdOf(const SourceSlot& slot, QStringView resourceId)
{
    for (const PageEntry& page : slot.pages)
        if (resourceId.compare(QUtf8StringView(page.resourceId.data(), static_cast<qsizetype>(page.resourceId.size()))) == 0)
            return page.pageId;
    return {};
}

QString pageIdOf(const SourceSlot& slot, const std::string& resourceId)
{
    for (const PageEntry& page : slot.pages)
        if (page.resourceId == resourceId) return page.pageId;
    return {};
}

bool isImageOnlyRoot(const GraphicsFrame& root) noexcept
{
    return root.images().size() == 1 && root.ranges().empty()
        && root.pointClouds().empty() && root.surfaces().empty();
}

QString tabTitle(const SourceSlot& slot, const GraphicsFrame& root, const std::string& resourceId,
                 const std::string& displayName, const std::size_t registeredSources)
{
    // Labels are titles only; they never take part in identity.
    const QString name = QString::fromStdString(displayName.empty() ? resourceId : displayName);
    const bool singleResource = (root.images().size() + root.ranges().size()
        + root.pointClouds().size() + root.surfaces().size()) <= 1U;
    if (slot.dynamic)
    {
        return singleResource
            ? slot.title : slot.title + QStringLiteral(": ") + name;
    }
    if (slot.binding.slot == 0U)
    {
        if (!slot.title.isEmpty())
        {
            if (singleResource) return slot.title;
            return registeredSources > 0U
                ? slot.title + QStringLiteral(": ") + name : name;
        }
        return name;
    }
    if (isImageOnlyRoot(root)) return slot.title;
    return registeredSources > 1U
        ? slot.title + QStringLiteral(": ") + name : name;
}

TabCohort resolveTabCohort(const SourceSlot& slot, const PageEntry& tab)
{
    TabCohort cohort;
    if (slot.root == nullptr)
    {
        return cohort;
    }
    const GraphicsFrame& root = *slot.root;
    const auto findById = [&tab](const auto& resources)
        -> const typename std::decay_t<decltype(resources)>::value_type*
    {
        const auto it = std::find_if(resources.begin(), resources.end(),
                                     [&tab](const auto& resource) { return resource.descriptor.id == tab.resourceId; });
        return it == resources.end() ? nullptr : &*it;
    };
    const GraphicsImageResource* image = nullptr;
    const GraphicsRangeResource* range = nullptr;
    const GraphicsPointCloudResource* cloud = nullptr;
    const GraphicsSurfaceResource* surface = nullptr;
    std::string_view groupId;
    switch (tab.anchorKind)
    {
    case DataTabAnchorKind::Image:
        image = findById(root.images());
        if (image != nullptr)
        {
            if (const auto* target = registeredRangeTarget(root, *image))
            {
                range = target;
                groupId = target->descriptor.groupId;
            }
            else
            {
                groupId = image->descriptor.groupId;
            }
        }
        break;
    case DataTabAnchorKind::Range:
        range = findById(root.ranges());
        if (range != nullptr)
        {
            image = registeredImageForRange(root, *range);
            groupId = range->descriptor.groupId;
        }
        break;
    case DataTabAnchorKind::PointCloud:
        cloud = findById(root.pointClouds());
        if (cloud != nullptr) groupId = cloud->descriptor.groupId;
        break;
    case DataTabAnchorKind::Surface:
        surface = findById(root.surfaces());
        if (surface != nullptr) groupId = surface->descriptor.groupId;
        break;
    }
    const auto representative = [&slot, &groupId](DataTabAnchorKind kind) -> const std::string*
    {
        if (groupId.empty())
        {
            return nullptr;
        }
        for (const auto& [key, rep] : slot.cohortRepresentatives)
        {
            if (std::string_view(key.first) == groupId && key.second == static_cast<int>(kind))
            {
                return &rep;
            }
        }
        return nullptr;
    };
    const auto chooseGroup = [&root, &groupId](const auto& resources)
        -> const typename std::decay_t<decltype(resources)>::value_type*
    {
        if (groupId.empty())
        {
            return nullptr;
        }
        using Resource = typename std::decay_t<decltype(resources)>::value_type;
        for (const auto& resource : resources)
        {
            if constexpr (std::is_same_v<Resource, GraphicsImageResource>)
            {
                if (imageCohortGroup(root, resource) == groupId) return &resource;
            }
            else if (std::string_view(resource.descriptor.groupId) == groupId)
            {
                return &resource;
            }
        }
        return nullptr;
    };
    if (cloud == nullptr && tab.anchorKind != DataTabAnchorKind::PointCloud)
    {
        if (const std::string* rep = representative(DataTabAnchorKind::PointCloud))
        {
            const auto it = std::find_if(root.pointClouds().begin(), root.pointClouds().end(),
                                         [&rep](const auto& resource) { return resource.descriptor.id == *rep; });
            cloud = it == root.pointClouds().end() ? nullptr : &*it;
        }
    }
    if (surface == nullptr && tab.anchorKind != DataTabAnchorKind::Surface)
    {
        if (const std::string* rep = representative(DataTabAnchorKind::Surface))
        {
            const auto it = std::find_if(root.surfaces().begin(), root.surfaces().end(),
                                         [&rep](const auto& resource) { return resource.descriptor.id == *rep; });
            surface = it == root.surfaces().end() ? nullptr : &*it;
        }
    }
    if (image == nullptr) image = chooseGroup(root.images());
    if (range == nullptr) range = chooseGroup(root.ranges());
    if (cloud == nullptr) cloud = chooseGroup(root.pointClouds());
    if (surface == nullptr) surface = chooseGroup(root.surfaces());
    if (tab.anchorKind != DataTabAnchorKind::Range && image != nullptr)
    {
        if (const auto* target = registeredRangeTarget(root, *image)) range = target;
    }
    if (image != nullptr) cohort[0] = image->descriptor.id;
    if (range != nullptr) cohort[1] = range->descriptor.id;
    if (cloud != nullptr) cohort[2] = cloud->descriptor.id;
    if (surface != nullptr) cohort[3] = surface->descriptor.id;
    return cohort;
}

void bindTabCohort(const SourceSlot& slot, PageEntry& tab)
{
    TabCohort cohort = resolveTabCohort(slot, tab);
    // Snapshot the image anchor's explicit registration when resolving its cohort. This
    // also covers tab attachment and mirrored revisions; the warm comparison needs no copy.
    if (tab.anchorKind == DataTabAnchorKind::Image && slot.root != nullptr)
    {
        const auto images = slot.root->images();
        const auto image = std::find_if(images.begin(), images.end(), [&tab](const GraphicsImageResource& resource) {
            return resource.descriptor.id == tab.resourceId;
        });
        if (image != images.end()) tab.registeredResourceId = image->descriptor.registeredResourceId;
        else tab.registeredResourceId.clear();
    }
    else tab.registeredResourceId.clear();
    tab.imageResourceId = std::move(cohort[0]);
    tab.rangeResourceId = std::move(cohort[1]);
    tab.pointCloudResourceId = std::move(cohort[2]);
    tab.surfaceResourceId = std::move(cohort[3]);
}

std::pair<QString, QString> resolveTabForResource(const SourceSlot& slot, const QString& resourceId,
                                                  const QString& activeTabId)
{
    if (slot.root == nullptr || resourceId.isEmpty())
    {
        return {QString(), resourceId};
    }
    const auto sameId = [&resourceId](const std::string& candidateId) {
        return QStringView(resourceId).compare(QUtf8StringView(candidateId.data(), candidateId.size())) == 0;
    };
    for (const PageEntry& tab : slot.pages)
    {
        if (sameId(tab.resourceId))
        {
            return {tab.pageId, resourceId};
        }
    }
    int repKind = -1;
    for (const auto& [key, repId] : slot.cohortRepresentatives)
    {
        if (sameId(repId))
        {
            repKind = key.second;
            break;
        }
    }
    if (repKind < 0)
    {
        return {QString(), resourceId};
    }
    const auto binds = [&slot, &sameId](const PageEntry& tab)
    {
        const TabCohort cohort = resolveTabCohort(slot, tab);
        return std::any_of(cohort.begin(), cohort.end(), sameId);
    };
    if (!activeTabId.isEmpty())
    {
        if (const PageEntry* active = findTabEntry(slot, activeTabId))
        {
            if (binds(*active))
            {
                return {active->pageId, resourceId};
            }
        }
    }
    for (const DataTabAnchorKind preferred : {DataTabAnchorKind::Range, DataTabAnchorKind::Image})
    {
        for (const PageEntry& tab : slot.pages)
        {
            if (tab.anchorKind == preferred && binds(tab))
            {
                return {tab.pageId, resourceId};
            }
        }
    }
    for (const PageEntry& tab : slot.pages)
    {
        if (binds(tab))
        {
            return {tab.pageId, resourceId};
        }
    }
    return {QString(), resourceId};
}

bool tabsMatchRoot(const SourceSlot& slot, const std::uint64_t admissionSequence)
{
    if (std::any_of(slot.closedIndependentRoles.begin(), slot.closedIndependentRoles.end(),
                    [&](const auto& closed) { return admissionSequence > closed.second; }))
    {
        return false;
    }
    const GraphicsFrame& root = *slot.root;
    std::size_t index = 0;
    const auto matchesNextTab = [&](const DataTabAnchorKind kind, const auto& descriptor) {
        if (isFenced(slot, kind, descriptor.id, admissionSequence))
        {
            return true;
        }
        if (index >= slot.pages.size())
        {
            return false;
        }
        const PageEntry& page = slot.pages[index++];
        return page.anchorKind == kind && page.resourceId == descriptor.id
            && page.displayName == descriptor.displayName && page.groupId == descriptor.groupId
            && (kind != DataTabAnchorKind::Image || page.registeredResourceId == descriptor.registeredResourceId);
    };
    const auto matches3D = [&](const DataTabAnchorKind kind, const auto& descriptor) {
        if (index < slot.pages.size() && slot.pages[index].anchorKind == kind
            && slot.pages[index].resourceId == descriptor.id)
        {
            return matchesNextTab(kind, descriptor);
        }
        return isFenced(slot, kind, descriptor.id, admissionSequence)
            || (!descriptor.groupId.empty()
                && std::any_of(slot.cohortRepresentatives.begin(), slot.cohortRepresentatives.end(),
                    [&](const auto& representative) {
                        return representative.first.first == descriptor.groupId
                            && representative.first.second == kindOf(kind) && representative.second == descriptor.id;
                    }));
    };
    const auto all = [](const auto& resources, const DataTabAnchorKind kind, const auto& matches) {
        return std::all_of(resources.begin(), resources.end(),
                           [&](const auto& resource) { return matches(kind, resource.descriptor); });
    };
    return all(root.images(), DataTabAnchorKind::Image, matchesNextTab)
        && all(root.ranges(), DataTabAnchorKind::Range, matchesNextTab)
        && all(root.pointClouds(), DataTabAnchorKind::PointCloud, matches3D)
        && all(root.surfaces(), DataTabAnchorKind::Surface, matches3D)
        && index == slot.pages.size();
}

TabReconciliation reconcileTabs(SourceSlot& slot, const std::uint64_t admissionSequence,
                                const std::vector<TabHeldElsewhere>& heldElsewhere,
                                const std::size_t registeredSources, const TabFactory& factory)
{
    TabReconciliation result;
    const GraphicsFrame& root = *slot.root;
    std::vector<PageEntry> oldPages = std::move(slot.pages);
    slot.pages.clear();
    std::vector<bool> kept(oldPages.size(), false);
    const auto findOld = [&](DataTabAnchorKind kind, const std::string& id) -> std::size_t
    {
        for (std::size_t old = 0; old < oldPages.size(); ++old)
        {
            if (!kept[old] && oldPages[old].anchorKind == kind && oldPages[old].resourceId == id)
            {
                return old;
            }
        }
        return oldPages.size();
    };
    // A tab held elsewhere counts as a live tab: never demoted, never duplicated here (#854 F3).
    const auto heldTab = [&heldElsewhere](DataTabAnchorKind kind, const std::string& id) -> const TabHeldElsewhere* {
        const auto found = std::find_if(heldElsewhere.begin(), heldElsewhere.end(),
            [&](const TabHeldElsewhere& tab) { return tab.anchorKind == kind && tab.resourceId == id; });
        return found == heldElsewhere.end() ? nullptr : &*found;
    };
    std::set<QString> heldKept;
    // Group of a resource in the root, or null when the root does not hold it as this kind.
    const auto groupOf = [&root](DataTabAnchorKind kind, const std::string& id) -> const std::string*
    {
        const auto matches = [&id](const auto& resource) { return resource.descriptor.id == id; };
        switch (kind)
        {
        case DataTabAnchorKind::Image:
            for (const auto& resource : root.images())
            {
                if (!matches(resource)) continue;
                if (const auto* target = registeredRangeTarget(root, resource)) return &target->descriptor.groupId;
                return &resource.descriptor.groupId;
            }
            return nullptr;
        case DataTabAnchorKind::Range:
            for (const auto& resource : root.ranges()) if (matches(resource)) return &resource.descriptor.groupId;
            return nullptr;
        case DataTabAnchorKind::PointCloud:
            for (const auto& resource : root.pointClouds()) if (matches(resource)) return &resource.descriptor.groupId;
            return nullptr;
        case DataTabAnchorKind::Surface:
            for (const auto& resource : root.surfaces()) if (matches(resource)) return &resource.descriptor.groupId;
            return nullptr;
        }
        return nullptr;
    };

    std::set<std::string> groupsWith2D;
    for (const auto& resource : root.images())
    {
        const std::string_view group = imageCohortGroup(root, resource);
        if (!group.empty()) groupsWith2D.insert(std::string(group));
    }
    for (const auto& resource : root.ranges())
        if (!resource.descriptor.groupId.empty()) groupsWith2D.insert(resource.descriptor.groupId);
    std::map<std::pair<std::string, int>, std::size_t> kindCountInGroup;
    for (const auto& resource : root.pointClouds())
        ++kindCountInGroup[{resource.descriptor.groupId, kindOf(DataTabAnchorKind::PointCloud)}];
    for (const auto& resource : root.surfaces())
        ++kindCountInGroup[{resource.descriptor.groupId, kindOf(DataTabAnchorKind::Surface)}];

    // Step 1: surviving live 3D tabs stay; closed-independent roles are consumed by this
    // fresh accepted commit or invalidated by actual withdrawal / kind change. Fenced roles
    // (admission at or before close) survive this reconcile untouched: no recreation, no
    // consumption and no invalidation, so a later post-close admission still recreates.
    std::set<std::pair<int, std::string>> recreatedTabs;
    for (const auto& [role, admissionCutoff] : slot.closedIndependentRoles)
    {
        if (admissionSequence <= admissionCutoff)
        {
            continue;
        }
        const auto kind = static_cast<DataTabAnchorKind>(role.first);
        if (groupOf(kind, role.second) != nullptr)
        {
            recreatedTabs.insert(role);
        }
    }
    for (auto it = slot.closedIndependentRoles.begin(); it != slot.closedIndependentRoles.end();)
    {
        if (admissionSequence <= it->second)
        {
            ++it;
        }
        else
        {
            it = slot.closedIndependentRoles.erase(it);
        }
    }

    // Step 2: retain or revoke previously bound non-anchor cohort representatives.
    std::map<std::pair<std::string, int>, std::string> representatives;
    std::set<std::pair<int, std::string>> representativeResources;
    std::set<std::string> revokedGroups;
    for (const auto& [key, repId] : slot.cohortRepresentatives)
    {
        const std::string& groupId = key.first;
        const auto kind = static_cast<DataTabAnchorKind>(key.second);
        const std::string* group = groupOf(kind, repId);
        if (group != nullptr && *group == groupId && !groupId.empty()
            && groupsWith2D.count(groupId) != 0)
        {
            representatives[key] = repId;
            representativeResources.insert({key.second, repId});
        }
        else
        {
            revokedGroups.insert(groupId);
        }
    }

    // Step 3: classify every remaining unclassified 3D resource.
    enum class Decision { Live, Recreated, FreshTab, Representative };
    std::map<std::pair<int, std::string>, Decision> decisions;
    const auto classify = [&](DataTabAnchorKind kind, const std::string& id, const std::string& groupId) {
        const std::pair<int, std::string> identity{kindOf(kind), id};
        if (isFenced(slot, kind, id, admissionSequence))
        {
            // Live routes through adopt(), whose fenced guard suppresses creation here
            // while the role stays pending for a post-close admission.
            decisions[identity] = Decision::Live;
            return;
        }
        if (heldTab(kind, id) != nullptr)
        {
            decisions[identity] = Decision::Live;
            return;
        }
        if (findOld(kind, id) != oldPages.size())
        {
            decisions[identity] = Decision::Live;
            return;
        }
        if (recreatedTabs.count(identity) != 0)
        {
            decisions[identity] = Decision::Recreated;
            return;
        }
        if (representativeResources.count(identity) != 0)
        {
            decisions[identity] = Decision::Representative;
            return;
        }
        const bool soleInGroup = kindCountInGroup[{groupId, kindOf(kind)}] == 1U;
        if (!groupId.empty() && soleInGroup && groupsWith2D.count(groupId) != 0
            && representatives.count({groupId, kindOf(kind)}) == 0)
        {
            representatives[{groupId, kindOf(kind)}] = id;
            representativeResources.insert(identity);
            decisions[identity] = Decision::Representative;
            return;
        }
        decisions[identity] = Decision::FreshTab;
    };
    for (const auto& resource : root.pointClouds())
        classify(DataTabAnchorKind::PointCloud, resource.descriptor.id, resource.descriptor.groupId);
    for (const auto& resource : root.surfaces())
        classify(DataTabAnchorKind::Surface, resource.descriptor.id, resource.descriptor.groupId);

    std::vector<PageEntry> next;
    next.reserve(root.images().size() + root.ranges().size() + root.pointClouds().size() + root.surfaces().size());
    const auto freshEntry = [&](DataTabAnchorKind kind, const std::string& id,
                                const std::string& displayName, const std::string& groupId) {
        PageEntry entry;
        if (kind == DataTabAnchorKind::Image || kind == DataTabAnchorKind::Range)
        {
            entry.pageId = !slot.reservedPageId.isEmpty() ? std::exchange(slot.reservedPageId, QString{})
                                                          : factory.newPageId();
        }
        else
        {
            entry.pageId = factory.newPageId();
        }
        entry.resourceId = id;
        entry.displayName = displayName;
        entry.groupId = groupId;
        entry.anchorKind = kind;
        entry.range = kind == DataTabAnchorKind::Range;
        entry.targetFenceToken = factory.newTargetFence();
        factory.seed(entry);
        entry.title = tabTitle(slot, root, id, displayName, registeredSources);
        result.addedTabIds.push_back(entry.pageId);
        return entry;
    };
    const auto adopt = [&](DataTabAnchorKind kind, const std::string& id,
                           const std::string& displayName, const std::string& groupId) {
        if (isFenced(slot, kind, id, admissionSequence))
        {
            return;
        }
        if (const TabHeldElsewhere* const held = heldTab(kind, id); held != nullptr)
        {
            heldKept.insert(held->tabId);
            return;
        }
        PageEntry entry;
        const std::size_t old = findOld(kind, id);
        if (old != oldPages.size())
        {
            kept[old] = true;
            entry = std::move(oldPages[old]);
        }
        else
        {
            entry = freshEntry(kind, id, displayName, groupId);
        }
        entry.resourceId = id;
        entry.displayName = displayName;
        entry.groupId = groupId;
        entry.anchorKind = kind;
        entry.range = kind == DataTabAnchorKind::Range;
        entry.title = tabTitle(slot, root, id, displayName, registeredSources);
        next.push_back(std::move(entry));
    };
    for (const GraphicsImageResource& resource : root.images())
        adopt(DataTabAnchorKind::Image, resource.descriptor.id,
              resource.descriptor.displayName, resource.descriptor.groupId);
    for (const GraphicsRangeResource& resource : root.ranges())
        adopt(DataTabAnchorKind::Range, resource.descriptor.id,
              resource.descriptor.displayName, resource.descriptor.groupId);
    const auto adopt3D = [&](DataTabAnchorKind kind, const std::string& id,
                             const std::string& displayName, const std::string& groupId) {
        const Decision decision = decisions[{kindOf(kind), id}];
        if (decision == Decision::Representative)
        {
            return;
        }
        if (decision == Decision::Live)
        {
            adopt(kind, id, displayName, groupId);
        }
        else
        {
            next.push_back(freshEntry(kind, id, displayName, groupId));
        }
    };
    for (const GraphicsPointCloudResource& resource : root.pointClouds())
        adopt3D(DataTabAnchorKind::PointCloud, resource.descriptor.id,
                resource.descriptor.displayName, resource.descriptor.groupId);
    for (const GraphicsSurfaceResource& resource : root.surfaces())
        adopt3D(DataTabAnchorKind::Surface, resource.descriptor.id,
                resource.descriptor.displayName, resource.descriptor.groupId);

    if (!revokedGroups.empty())
    {
        for (PageEntry& entry : next)
        {
            if (revokedGroups.count(entry.groupId) != 0)
            {
                ++entry.tabGeneration;
                ++entry.geometryGeneration;
                entry.targetFenceToken = factory.newTargetFence();
            }
        }
    }
    for (std::size_t old = 0; old < oldPages.size(); ++old)
    {
        if (!kept[old]) result.withdrawnTabIds.push_back(oldPages[old].pageId);
    }
    for (const TabHeldElsewhere& tab : heldElsewhere)
    {
        if (heldKept.count(tab.tabId) == 0) result.withdrawnElsewhereTabIds.push_back(tab.tabId);
    }
    slot.cohortRepresentatives = std::move(representatives);
    slot.pages = std::move(next);
    for (PageEntry& entry : slot.pages)
    {
        bindTabCohort(slot, entry);
    }
    return result;
}

} // namespace graphics::source
