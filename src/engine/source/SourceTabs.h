#pragma once

/**
 * @file SourceTabs.h
 * @brief Logical data tabs of one source and the rules that derive them from its frame.
 *
 * A source shows one tab per image and range resource, and one per 3D resource
 * that is not already represented by a 2D tab of the same group. This file owns
 * the tab and source-slot records and the rules on them: which resources belong
 * together, which tab shows a resource, and which tabs a newly committed frame
 * keeps, adds or withdraws.
 *
 * It is internal and knows no widgets, hosts or presentation work. The functions
 * only read and write the given slot and run no callbacks other than those of
 * `TabFactory`.
 */

#include "engine/GraphicsPresentation.h"
#include "engine/GraphicsSceneTypes.h"
#include "engine/GraphicsViewerTypes.h"
#include <GraphicsEngine/GraphicsFrame.h>
#include "graphics/data/GraphicsRenderOptions.h"
#include "graphics/data/GraphicsViewportState.h"
#include "graphics/data/ScreenProjection.h"

#include <QString>
#include <QStringView>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class GraphicsFrame;

namespace graphics::source
{

/** Anchor kind of one logical data tab; identity is (binding, anchorKind, resourceId). */
enum class DataTabAnchorKind
{
    Image,
    Range,
    PointCloud,
    Surface
};

/**
 * One materialized logical data tab of one source. The page ID is the opaque tab ID
 * (`page.<slot>.<serial>`), created once when the tab first appears and never reused;
 * it never encodes the resource ID or the shape of the source, so it survives every
 * revision of that resource. Image/Range tabs also own a 2D backend page; 3D tabs
 * carry saved 3D presentation state and bind to the host's single 3D backend.
 */
struct PageEntry
{
    QString pageId;
    QString title;
    std::string resourceId;
    std::string displayName;
    std::string groupId;
    /** Explicit image registration target when this anchor was reconciled. */
    std::string registeredResourceId;
    DataTabAnchorKind anchorKind = DataTabAnchorKind::Image;
    bool range = false;
    /** Authoritative source revision forwarded to this page by its latest commit. */
    std::uint64_t committedRevision = 0;
    std::uint64_t tabGeneration = 0;
    /** Fences derived 3D builds; unlike tabGeneration, a view reset or unit change keeps it. */
    std::uint64_t geometryGeneration = 0;
    std::uint64_t hostBindingGeneration = 0;
    /** Viewer-local monotonic fence mirrored into GraphicsPresentationTarget::m_viewGeneration. */
    std::uint64_t targetFenceToken = 0;
    GraphicsDisplayMode displayMode = GraphicsDisplayMode::Image2D;
    std::optional<GraphicsDisplayMode> tabModePreference;
    RangeFrameChannel activeChannel = RangeFrameChannel::Range;
    /** True once a settings edit targeted this tab; uncustomized tabs follow the host seed. */
    bool presentationCustomized = false;
    GraphicsDisplayOptions visualOptions;
    RangeImageDisplayOptions rangeDisplayOptions;
    SurfaceAppearance surfaceAppearance;
    PointCloudAppearance pointCloudAppearance;
    std::optional<GraphicsCameraState> saved3DCamera;
    std::optional<InitialView3D> saved3DInitialView;
    std::optional<GraphicsScreenProjection::Transform> saved3DScreenProjection;
    /** Resolved cohort binding of this tab inside its source root. */
    std::string imageResourceId;
    std::string rangeResourceId;
    std::string pointCloudResourceId;
    std::string surfaceResourceId;
};

/** One GUI-owned source: binding, descriptor, committed root and installed pages. Slot 0 is the implicit source. */
struct SourceSlot
{
    GraphicsSourceBinding binding;
    GraphicsSourceDescriptor descriptor;
    QString id;
    QString title;
    /** False for a retired dynamic slot kept as an inactive placeholder. */
    bool active = true;
    /** True for a source added and retired through addSource()/removeSource(). */
    bool dynamic = false;
    std::uint64_t revision = 0;
    /** Admission sequence of the most recent applied frame or document commit for this source. */
    std::uint64_t committedAdmissionSequence = 0;
    std::shared_ptr<const GraphicsFrame> root;
    std::size_t producerSlot = static_cast<std::size_t>(-1);
    /** Tabs of this source's current root, in image, range, point-cloud, surface order. */
    std::vector<PageEntry> pages;
    /**
     * Retained non-anchor cohort representatives keyed by (groupId, anchor-kind value):
     * sole-of-kind 3D resources bound into a 2D tab's cohort without their own tab.
     */
    std::map<std::pair<std::string, int>, std::string> cohortRepresentatives;
    /** (anchor-kind value, resourceId) roles of independently materialized tabs closed by the user,
     *  mapped to the latest scheduler admission sequence at close time: only a commit whose
     *  admission sequence is newer may recreate the tab (#844 close/commit ordering fence). */
    std::map<std::pair<int, std::string>, std::uint64_t> closedIndependentRoles;
    /** Tab pre-registered by the topology for the source's first page; consumed when that page appears. */
    QString reservedPageId;
};

/** Finds a tab entry by opaque tab ID inside one slot, or null. */
[[nodiscard]] PageEntry* findTabEntry(SourceSlot& slot, const QString& tabId) noexcept;
[[nodiscard]] const PageEntry* findTabEntry(const SourceSlot& slot, const QString& tabId) noexcept;

/** Page ID of one resource of one source, or empty when no page is installed; never allocates. */
[[nodiscard]] QString pageIdOf(const SourceSlot& slot, QStringView resourceId);
[[nodiscard]] QString pageIdOf(const SourceSlot& slot, const std::string& resourceId);

/** True for a root holding exactly one image and nothing else: it is shown as one named page. */
[[nodiscard]] bool isImageOnlyRoot(const GraphicsFrame& root) noexcept;

/**
 * @brief Display title of one tab.
 * @param registeredSources Active registered sources of the host, excluding the implicit one.
 */
[[nodiscard]] QString tabTitle(const SourceSlot& slot, const GraphicsFrame& root, const std::string& resourceId,
                               const std::string& displayName, std::size_t registeredSources);

/** Resource IDs of one tab's cohort: image, range, point cloud, surface. Empty when it has none. */
using TabCohort = std::array<std::string, 4>;

/** Resolves one tab's cohort inside its slot root (anchor-pinned, representative-aware). */
[[nodiscard]] TabCohort resolveTabCohort(const SourceSlot& slot, const PageEntry& tab);
/** Resolves the cohort of `tab` and stores it in the tab. */
void bindTabCohort(const SourceSlot& slot, PageEntry& tab);

/**
 * Resolves the tab owning a resource selection: the exact anchor tab, or for a
 * non-anchor cohort representative the tab whose resolved cohort binds it. Among
 * several, `activeTabId` wins.
 * Returns the tab ID (empty when none) and the effective resource ID to activate.
 */
[[nodiscard]] std::pair<QString, QString> resolveTabForResource(const SourceSlot& slot, const QString& resourceId,
                                                                const QString& activeTabId);

/**
 * @brief True when the slot root needs no tab change for a commit of this admission sequence.
 * @details The same resources in the same order with the same groups and image registrations reuse every tab. A closed
 *          tab that this commit may recreate needs `reconcileTabs()`. Allocates nothing.
 */
[[nodiscard]] bool tabsMatchRoot(const SourceSlot& slot, std::uint64_t admissionSequence);

/** A tab of this source that another host shows, or that is moving between hosts. */
struct TabHeldElsewhere
{
    QString tabId;
    DataTabAnchorKind anchorKind = DataTabAnchorKind::Image;
    std::string resourceId;
};

/** Host-owned values of a new tab. */
struct TabFactory
{
    /** Next never-reused page ID of the source. */
    std::function<QString()> newPageId;
    /** Next presentation-target fence token. */
    std::function<std::uint64_t()> newTargetFence;
    /** Seeds the presentation state from the host defaults; the anchor kind is already set. */
    std::function<void(PageEntry&)> seed;
};

struct TabReconciliation
{
    /** New tabs of `slot.pages`. */
    std::vector<QString> addedTabIds;
    /** Tabs that `slot.pages` no longer holds. */
    std::vector<QString> withdrawnTabIds;
    /** Tabs held elsewhere whose resource is no longer in the root. */
    std::vector<QString> withdrawnElsewhereTabIds;
};

/**
 * @brief Rebuilds the tabs of a slot for its current root.
 * @details Independent of resource order: a surviving resource keeps its tab, and a 3D resource
 *          keeps its earlier role as a tab or as a representative. A closed tab returns only for
 *          a commit admitted after it was closed; an older one neither recreates nor forgets it.
 */
[[nodiscard]] TabReconciliation reconcileTabs(SourceSlot& slot, std::uint64_t admissionSequence,
                                              const std::vector<TabHeldElsewhere>& heldElsewhere,
                                              std::size_t registeredSources, const TabFactory& factory);

} // namespace graphics::source
