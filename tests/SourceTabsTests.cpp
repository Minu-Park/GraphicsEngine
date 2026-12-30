#include "GraphicsImageFixture.h"
#include "GraphicsResourceFixture.h"
#include "engine/source/SourceTabs.h"
#include "engine/source/TabLayout.h"

#include "engine/GraphicsFrameInternals.h"

#include <QtTest/QtTest>

#include <memory>
#include <string>
#include <vector>

using namespace graphics::source;

namespace
{
struct Resource
{
    DataTabAnchorKind kind;
    std::string id;
    std::string group;
    std::string registeredTo;
};

constexpr auto kImage = DataTabAnchorKind::Image;
constexpr auto kRange = DataTabAnchorKind::Range;
constexpr auto kCloud = DataTabAnchorKind::PointCloud;
constexpr auto kSurface = DataTabAnchorKind::Surface;

/** A frame whose resources differ only in kind, ID and group; the tab rules read nothing else. */
std::shared_ptr<const GraphicsFrame> makeRoot(const std::vector<Resource>& resources)
{
    GraphicsFrameAssembler builder;
    for (const Resource& resource : resources)
    {
        switch (resource.kind)
        {
        case kImage:
        {
            ImageSamples samples;
            samples.width = 1;
            samples.height = 1;
            samples.format = GraphicsPixelFormat::Mono8;
            samples.bytes = {0};
            samples.addTo(builder, resource.id, {}, resource.group);
            break;
        }
        case kRange:
        {
            RangeSamples range;
            range.width = range.height = 1;
            range.lengthUnit = GraphicsLengthUnit::Millimeter;
            range.zValues = {1.F};
            range.addTo(builder, resource.id, {}, resource.group);
            break;
        }
        case kCloud:
        {
            CloudSamples cloud;
            cloud.xyz = {0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 1.F, 0.F};
            cloud.addTo(builder, resource.id, {}, resource.group);
            break;
        }
        case kSurface:
        {
            SurfaceSamples mesh;
            mesh.xyz = {0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 1.F, 0.F};
            mesh.triangles = {0U, 1U, 2U};
            mesh.addTo(builder, resource.id, {}, resource.group);
            break;
        }
        }
    }
    for (const Resource& resource : resources)
    {
        if (resource.kind != kImage || resource.registeredTo.empty()) continue;
        for (auto& image : builder.content().images)
        {
            if (image.descriptor.id != resource.id) continue;
            image.descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
            image.descriptor.registeredResourceId = resource.registeredTo;
        }
    }
    auto frame = std::move(builder).publish();
    return frame ? std::make_shared<const GraphicsFrame>(std::move(frame).value()) : nullptr;
}

/** One source slot with a host that only counts tab IDs and fence tokens. */
struct Source
{
    SourceSlot slot;
    std::vector<TabHeldElsewhere> heldElsewhere;
    int tabSerial = 0;
    std::uint64_t fence = 0;

    TabReconciliation commit(const std::vector<Resource>& resources, const std::uint64_t admission = 1)
    {
        slot.root = makeRoot(resources);
        return reconcileTabs(slot, admission, heldElsewhere, 1,
            {[this] { return QStringLiteral("tab%1").arg(++tabSerial); }, [this] { return ++fence; },
             [](PageEntry& tab) { tab.surfaceAppearance.opacity = 0.25F; }});
    }

    /** Resource IDs of the tabs, in tab order. */
    [[nodiscard]] std::vector<std::string> tabs() const
    {
        std::vector<std::string> ids;
        for (const PageEntry& tab : slot.pages) ids.push_back(tab.resourceId);
        return ids;
    }

    [[nodiscard]] QString tabOf(const std::string& resourceId) const { return pageIdOf(slot, resourceId); }
};

/** One committed source per frame, bound to consecutive slots. */
std::vector<SourceSlot> makeSlots(const std::vector<std::vector<Resource>>& frames)
{
    std::vector<SourceSlot> sources;
    for (const std::vector<Resource>& frame : frames)
    {
        Source source;
        source.slot.binding = {static_cast<std::uint32_t>(sources.size()), 1};
        source.tabSerial = static_cast<int>(sources.size()) * 10;
        source.commit(frame);
        sources.push_back(std::move(source.slot));
    }
    return sources;
}

/** Claimed resource IDs by tab in strip order, for example "tab1=image". */
QStringList claimsOf(const TabLayout& layout)
{
    QStringList claims;
    for (const GridClaim& claim : layout.claims())
        claims.push_back(claim.tabId + QLatin1Char('=') + QString::fromStdString(claim.target.resourceId));
    return claims;
}

using Ids = std::vector<std::string>;
using TabIds = std::vector<QString>;
} // namespace

class SourceTabsTests final : public QObject
{
    Q_OBJECT

private slots:
    void opensOneTabPerResourceButNotForACohortMember()
    {
        Source source;
        const TabReconciliation change = source.commit({{kCloud, "cloud", "g"}, {kImage, "image", "g"},
                                                        {kRange, "range", "g"}, {kSurface, "alone", ""}});

        QCOMPARE(source.tabs(), (Ids{"image", "range", "alone"}));
        QCOMPARE(change.addedTabIds.size(), std::size_t{3});
        QVERIFY(change.withdrawnTabIds.empty());
        const PageEntry& image = source.slot.pages.front();
        QCOMPARE(image.rangeResourceId, std::string("range"));
        QCOMPARE(image.pointCloudResourceId, std::string("cloud"));
        QVERIFY(image.surfaceResourceId.empty());
        QCOMPARE(image.surfaceAppearance.opacity, 0.25F);
        QVERIFY(image.targetFenceToken != source.slot.pages.back().targetFenceToken);
    }

    void severalPointCloudsOfOneGroupEachGetATab()
    {
        Source source;
        source.commit({{kImage, "image", "g"}, {kCloud, "a", "g"}, {kCloud, "b", "g"}});
        QCOMPARE(source.tabs(), (Ids{"image", "a", "b"}));
        QVERIFY(source.slot.cohortRepresentatives.empty());
    }

    void survivingResourcesKeepTheirTabInAnyOrder()
    {
        Source source;
        source.commit({{kImage, "a", ""}, {kImage, "b", ""}});
        const QString a = source.tabOf("a");
        const QString b = source.tabOf("b");
        source.slot.pages.front().presentationCustomized = true;

        const TabReconciliation change = source.commit({{kImage, "b", ""}, {kImage, "c", ""}, {kImage, "a", ""}});
        QCOMPARE(source.tabs(), (Ids{"b", "c", "a"}));
        QCOMPARE(source.tabOf("a"), a);
        QCOMPARE(source.tabOf("b"), b);
        QVERIFY(source.slot.pages.back().presentationCustomized);
        QCOMPARE(change.addedTabIds, TabIds{source.tabOf("c")});

        const TabReconciliation removal = source.commit({{kImage, "c", ""}});
        QCOMPARE(removal.withdrawnTabIds, (TabIds{b, a}));
    }

    void reusedIdOfAnotherKindGetsANewTab()
    {
        Source source;
        source.commit({{kCloud, "x", ""}});
        const QString cloudTab = source.tabOf("x");
        const TabReconciliation change = source.commit({{kSurface, "x", ""}});
        QCOMPARE(change.withdrawnTabIds, TabIds{cloudTab});
        QCOMPARE(source.slot.pages.front().anchorKind, kSurface);
        QVERIFY(source.tabOf("x") != cloudTab);
    }

    void reservedTabGoesToTheFirst2DResourceOnly()
    {
        Source source;
        source.slot.reservedPageId = QStringLiteral("reserved");
        source.commit({{kCloud, "cloud", ""}});
        QCOMPARE(source.slot.reservedPageId, QStringLiteral("reserved"));
        source.commit({{kCloud, "cloud", ""}, {kImage, "a", ""}, {kImage, "b", ""}});
        QCOMPARE(source.tabOf("a"), QStringLiteral("reserved"));
        QVERIFY(source.tabOf("b") != QStringLiteral("reserved"));
        QVERIFY(source.slot.reservedPageId.isEmpty());
    }

    void registrationTargetGroupDecidesTheCohort()
    {
        Source source;
        source.commit({{kImage, "image.a", "a", "range.b"}, {kRange, "range.b", "b"},
                       {kCloud, "cloud.a", "a"}, {kCloud, "cloud.b", "b"},
                       {kSurface, "surface.a", "a"}, {kSurface, "surface.b", "b"}});
        const auto cohortOf = [&source](const std::string& id) {
            const PageEntry* tab = nullptr;
            for (const PageEntry& entry : source.slot.pages)
                if (entry.resourceId == id) tab = &entry;
            return tab == nullptr ? TabCohort{} : resolveTabCohort(source.slot, *tab);
        };
        const TabCohort imageCohort = cohortOf("image.a");
        QCOMPARE(imageCohort[0], std::string("image.a"));
        QCOMPARE(imageCohort[1], std::string("range.b"));
        QCOMPARE(imageCohort[2], std::string("cloud.b"));
        QCOMPARE(imageCohort[3], std::string("surface.b"));
        const TabCohort rangeCohort = cohortOf("range.b");
        QCOMPARE(rangeCohort[0], std::string("image.a"));
        QCOMPARE(rangeCohort[1], std::string("range.b"));
        QCOMPARE(rangeCohort[2], std::string("cloud.b"));
        QCOMPARE(rangeCohort[3], std::string("surface.b"));
        // Group A geometry is unrelated to the registered cohort and keeps its own tabs.
        QCOMPARE(source.tabs(), (Ids{"image.a", "range.b", "cloud.a", "surface.a"}));

        // An image without a registration target keeps its own group.
        Source own;
        own.commit({{kImage, "image.a", "a"}, {kRange, "range.b", "b"},
                    {kCloud, "cloud.a", "a"}, {kCloud, "cloud.b", "b"},
                    {kSurface, "surface.a", "a"}, {kSurface, "surface.b", "b"}});
        const PageEntry& ownImageTab = own.slot.pages.front();
        QCOMPARE(ownImageTab.resourceId, std::string("image.a"));
        const TabCohort ownCohort = resolveTabCohort(own.slot, ownImageTab);
        QCOMPARE(ownCohort[0], std::string("image.a"));
        QVERIFY(ownCohort[1].empty());
        QCOMPARE(ownCohort[2], std::string("cloud.a"));
        QCOMPARE(ownCohort[3], std::string("surface.a"));
    }

    void a3DResourceKeepsItsEarlierRole()
    {
        // A tab stays a tab although an image of its group appears later.
        Source tabFirst;
        tabFirst.commit({{kCloud, "cloud", "g"}});
        const QString cloudTab = tabFirst.tabOf("cloud");
        tabFirst.commit({{kImage, "image", "g"}, {kCloud, "cloud", "g"}});
        QCOMPARE(tabFirst.tabOf("cloud"), cloudTab);

        // A representative stays one although a second cloud of its group appears later.
        Source representativeFirst;
        representativeFirst.commit({{kImage, "image", "g"}, {kCloud, "cloud", "g"}});
        representativeFirst.commit({{kImage, "image", "g"}, {kCloud, "other", "g"}, {kCloud, "cloud", "g"}});
        QCOMPARE(representativeFirst.tabs(), (Ids{"image", "other"}));
        QCOMPARE(representativeFirst.slot.pages.front().pointCloudResourceId, std::string("cloud"));
    }

    void lostRepresentativeFencesTheTabsOfItsGroup()
    {
        Source source;
        source.commit({{kImage, "image", "g"}, {kImage, "apart", ""}, {kCloud, "cloud", "g"}});
        const std::uint64_t fence = source.slot.pages[0].targetFenceToken;
        const std::uint64_t apartFence = source.slot.pages[1].targetFenceToken;
        source.commit({{kImage, "image", "g"}, {kImage, "apart", ""}});
        QVERIFY(source.slot.pages[0].targetFenceToken > fence);
        QCOMPARE(source.slot.pages[0].geometryGeneration, std::uint64_t{1});
        QVERIFY(source.slot.pages[0].pointCloudResourceId.empty());
        QCOMPARE(source.slot.pages[1].targetFenceToken, apartFence);
    }

    void closedTabReturnsOnlyForALaterAdmission()
    {
        const std::vector<Resource> frame{{kImage, "image", "g"}, {kCloud, "a", "g"}, {kCloud, "b", "g"}};
        Source source;
        source.commit(frame, 5);
        source.slot.pages.erase(source.slot.pages.begin() + 1);
        source.slot.closedIndependentRoles[{static_cast<int>(kCloud), "a"}] = 7;

        QVERIFY(tabsMatchRoot(source.slot, 7));
        source.commit(frame, 7);
        QCOMPARE(source.tabs(), (Ids{"image", "b"}));
        QCOMPARE(source.slot.closedIndependentRoles.size(), std::size_t{1});

        QVERIFY(!tabsMatchRoot(source.slot, 8));
        source.commit(frame, 8);
        QCOMPARE(source.tabs(), (Ids{"image", "a", "b"}));
        QVERIFY(source.slot.closedIndependentRoles.empty());
    }

    void closedTabIsForgottenOnceItsResourceIsGone()
    {
        const std::vector<Resource> frame{{kImage, "image", ""}};
        Source source;
        source.commit(frame);
        source.slot.closedIndependentRoles[{static_cast<int>(kCloud), "cloud"}] = 3;
        QVERIFY(tabsMatchRoot(source.slot, 3));
        QVERIFY(!tabsMatchRoot(source.slot, 4));
        source.commit(frame, 4);
        QVERIFY(source.slot.closedIndependentRoles.empty());
        QVERIFY(tabsMatchRoot(source.slot, 5));
    }

    void closedTabComesBackAsATabNotAsARepresentative()
    {
        Source source;
        source.commit({{kCloud, "cloud", "g"}});
        source.slot.pages.clear();
        source.slot.closedIndependentRoles[{static_cast<int>(kCloud), "cloud"}] = 3;
        source.commit({{kImage, "image", "g"}, {kCloud, "cloud", "g"}}, 4);
        QCOMPARE(source.tabs(), (Ids{"image", "cloud"}));
    }

    void tabHeldElsewhereIsNeitherDuplicatedNorKeptPastItsResource()
    {
        Source source;
        source.heldElsewhere = {{QStringLiteral("held"), kCloud, "cloud"}};
        TabReconciliation change = source.commit({{kImage, "image", "g"}, {kCloud, "cloud", "g"}});
        QCOMPARE(source.tabs(), (Ids{"image"}));
        QVERIFY(change.withdrawnElsewhereTabIds.empty());
        QVERIFY(source.slot.cohortRepresentatives.empty());

        change = source.commit({{kImage, "image", "g"}, {kSurface, "cloud", ""}});
        QCOMPARE(change.withdrawnElsewhereTabIds, TabIds{QStringLiteral("held")});
        QCOMPARE(source.tabs(), (Ids{"image", "cloud"}));
    }

    void unchangedRootMatchesItsTabs()
    {
        const std::vector<Resource> frame{{kImage, "image", "g"}, {kCloud, "cloud", "g"}, {kSurface, "alone", ""}};
        Source source;
        source.commit(frame);
        const auto matches = [&source](const std::vector<Resource>& resources) {
            source.slot.root = makeRoot(resources);
            return tabsMatchRoot(source.slot, 1);
        };
        QVERIFY(matches(frame));
        QVERIFY(!matches({{kImage, "image", "g"}, {kCloud, "cloud", "g"}}));
        QVERIFY(!matches({{kImage, "image", "other"}, {kCloud, "cloud", "g"}, {kSurface, "alone", ""}}));
        QVERIFY(!matches({{kImage, "image", "g"}, {kCloud, "new", "g"}, {kSurface, "alone", ""}}));
        QVERIFY(!matches({{kImage, "image", "g"}, {kCloud, "cloud", "g"}, {kSurface, "alone", ""}, {kSurface, "more", ""}}));
    }

    void representativeSelectsTheActiveTabThatShowsIt()
    {
        Source source;
        source.commit({{kImage, "image", "g"}, {kRange, "range", "g"}, {kCloud, "cloud", "g"}});
        const QString cloud = QStringLiteral("cloud");
        const auto tabFor = [&](const QString& activeTab) {
            return resolveTabForResource(source.slot, cloud, activeTab);
        };
        QCOMPARE(tabFor(source.tabOf("image")), std::make_pair(source.tabOf("image"), cloud));
        // Without an active tab of this source the range tab comes first.
        QCOMPARE(tabFor({}), std::make_pair(source.tabOf("range"), cloud));
        QCOMPARE(resolveTabForResource(source.slot, QStringLiteral("range"), source.tabOf("image")).first,
                 source.tabOf("range"));
        QVERIFY(resolveTabForResource(source.slot, QStringLiteral("missing"), {}).first.isEmpty());
    }

    void titlesNameTheResourceOnlyWhenNeeded()
    {
        SourceSlot slot;
        slot.binding.slot = 1;
        slot.title = QStringLiteral("Camera");
        const auto single = makeRoot({{kImage, "image", ""}});
        const auto pair = makeRoot({{kImage, "image", ""}, {kRange, "range", ""}});
        QCOMPARE(tabTitle(slot, *single, "image", {}, 2), QStringLiteral("Camera"));
        QCOMPARE(tabTitle(slot, *pair, "range", "Depth", 1), QStringLiteral("Depth"));
        QCOMPARE(tabTitle(slot, *pair, "range", "Depth", 2), QStringLiteral("Camera: Depth"));
        slot.binding.slot = 0;
        slot.title.clear();
        QCOMPARE(tabTitle(slot, *single, "image", {}, 0), QStringLiteral("image"));
    }

    void userOrderComesFirstAndLeavesWithItsTab()
    {
        std::vector<SourceSlot> sources = makeSlots({{{kImage, "a", ""}, {kImage, "b", ""}}, {{kImage, "c", ""}}});
        TabLayout layout;
        QCOMPARE(layout.orderedTabIds(sources), QStringList({"tab1", "tab2", "tab11"}));
        QVERIFY(!layout.reorder(sources, {"tab1", "gone", "tab2", "tab11"}));
        QVERIFY(layout.reorder(sources, {"tab11", "gone", "tab1", "tab11"}));
        QCOMPARE(layout.orderedTabIds(sources), QStringList({"tab11", "tab1", "tab2"}));

        // An inactive source shows no tabs. Once pruned, its tab returns at the end.
        sources[1].active = false;
        QCOMPARE(layout.orderedTabIds(sources), QStringList({"tab1", "tab2"}));
        layout.pruneUserOrder(sources);
        sources[1].active = true;
        QCOMPARE(layout.orderedTabIds(sources), QStringList({"tab1", "tab2", "tab11"}));

        layout.setUserOrder({"tab2", "tab1"});
        layout.forget(QStringLiteral("tab2"));
        QCOMPARE(layout.orderedTabIds(sources), QStringList({"tab1", "tab2", "tab11"}));
    }

    void gridClaimsServe2DTabsFirstThen3DTabsInStripOrder()
    {
        // The clouds compete for the image and range once those tabs are attached elsewhere.
        std::vector<SourceSlot> sources = makeSlots({{{kImage, "image", "g"}, {kRange, "range", "g"},
            {kCloud, "c1", "g"}, {kCloud, "c2", "g"}, {kCloud, "c3", "g"}, {kSurface, "alone", ""}}});
        TabLayout layout;
        layout.recomputeClaims(sources);
        QCOMPARE(claimsOf(layout), QStringList({"tab1=image", "tab2=range"}));
        QCOMPARE(layout.claimForTab(QStringLiteral("tab2"))->mode(), GraphicsDisplayMode::Range2D);
        QVERIFY(layout.claimForTab(QStringLiteral("tab3")) == nullptr);

        sources[0].pages.erase(sources[0].pages.begin(), sources[0].pages.begin() + 2);
        layout.recomputeClaims(sources);
        QCOMPARE(claimsOf(layout), QStringList({"tab3=image", "tab4=range"}));
        QVERIFY(layout.reorder(sources, {"tab5", "tab6", "tab4", "tab3"}));
        layout.recomputeClaims(sources);
        QCOMPARE(claimsOf(layout), QStringList({"tab5=image", "tab4=range"}));
    }

    void equalResourceIdsOfTwoSourcesAreTwoCells()
    {
        TabLayout layout;
        layout.recomputeClaims(makeSlots({{{kImage, "x", ""}}, {{kImage, "x", ""}}}));
        QCOMPARE(claimsOf(layout), QStringList({"tab1=x", "tab11=x"}));
        QVERIFY(!(layout.claims()[0].target == layout.claims()[1].target));
    }

    void displacedTabIsReplacedByTheTabThatTookItsCell()
    {
        std::vector<SourceSlot> sources = makeSlots(
            {{{kImage, "other", ""}, {kImage, "image", "g"}, {kCloud, "c1", "g"}, {kCloud, "c2", "g"}}});
        TabLayout layout;
        const PageEntry imageTab = sources[0].pages[1];
        sources[0].pages.erase(sources[0].pages.begin() + 1);
        layout.recomputeClaims(sources);
        QCOMPARE(claimsOf(layout), QStringList({"tab1=other", "tab3=image"}));
        QVERIFY(layout.takeClaimsChanged());
        QVERIFY(!layout.takeClaimsChanged());
        QVERIFY(layout.replacementFor(QStringLiteral("tab3")) == nullptr);

        sources[0].pages.push_back(imageTab);
        layout.recomputeClaims(sources);
        QCOMPARE(layout.replacementFor(QStringLiteral("tab3"))->tabId, QStringLiteral("tab2"));
        QVERIFY(layout.replacementFor(QStringLiteral("tab4")) == nullptr);
        QVERIFY(layout.replacementFor(QStringLiteral("tab1")) == nullptr);
        QVERIFY(layout.takeClaimsChanged());

        // Nobody takes the cell: the first one replaces it.
        sources[0].pages.pop_back();
        sources[0].pages.erase(sources[0].pages.begin() + 1, sources[0].pages.end());
        layout.recomputeClaims(sources);
        QCOMPARE(layout.replacementFor(QStringLiteral("tab2"))->tabId, QStringLiteral("tab1"));
        layout.recomputeClaims(sources);
        QVERIFY(!layout.takeClaimsChanged());
        QVERIFY(layout.replacementFor(QStringLiteral("tab2")) == nullptr);
    }

    void gridNeedsTwoCellsAndASelectionThatFits()
    {
        TabLayout layout;
        layout.setPreference(GraphicsSourceLayout::Grid);
        layout.recomputeClaims(makeSlots({{{kImage, "a", ""}}}));
        layout.updateEffective();
        QVERIFY(!layout.isGrid());
        layout.recomputeClaims(makeSlots({{{kImage, "a", ""}, {kImage, "b", ""}}}));
        QVERIFY(!layout.isGrid());
        layout.updateEffective();
        QVERIFY(layout.isGrid());
        layout.setSelectionFitsGrid(false);
        layout.updateEffective();
        QCOMPARE(layout.effective(), GraphicsSourceLayout::Tabs);
        QCOMPARE(layout.preference(), GraphicsSourceLayout::Grid);
        layout.setSelectionFitsGrid(true);
        layout.setPreference(GraphicsSourceLayout::Tabs);
        layout.updateEffective();
        QVERIFY(!layout.isGrid());
    }
};

QTEST_GUILESS_MAIN(SourceTabsTests)
#include "SourceTabsTests.moc"
