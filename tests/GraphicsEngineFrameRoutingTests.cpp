#include "engine/GraphicsEngine.h"
#include "engine/io/GraphicsInputFileLoader.h"
#include "engine/GraphicsImageScalar.h"
#include <limits>
#include "engine/GraphicsFrameStorage.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/backends/MultiSourceImageBackend.h"
#include <QElapsedTimer>
#include <QGraphicsView>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QTabBar>
#include <QToolBar>
#include <QtTest/QtTest>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <utility>
#include <mutex>
#include <QScopeGuard>

namespace
{
std::mutex dropLogMutex;
QStringList dropLogs;
RangeFrame makeRange()
{
    RangeFrame frame;
    frame.width = 2;
    frame.height = 2;
    frame.zValues = {1.0F, 2.0F, 3.0F, 4.0F};
    return frame;
}

/** Organized range whose Z starts at zBase; large sizes keep a derived build in flight. */
RangeFrame makeRangeGrid(const int width, const int height, const float zBase)
{
    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.xScale = 0.1;
    frame.yScale = 0.1;
    frame.zValues.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    for (std::size_t index = 0; index < frame.zValues.size(); ++index)
    {
        frame.zValues[index] = zBase + static_cast<float>(index % 97U) * 0.01F;
    }
    return frame;
}

GraphicsFrame rangeFrameWith(RangeFrame range)
{
    GraphicsFrame frame;
    frame.addRange("range", std::move(range), "Range");
    return frame;
}

PointCloudData makeCloud()
{
    PointCloudData cloud;
    cloud.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    return cloud;
}

SurfaceMeshData makeSurface()
{
    SurfaceMeshData mesh;
    mesh.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    mesh.triangles = {0U, 1U, 2U};
    return mesh;
}

bool hasComponent(const int mask, const int bit)
{
    return (mask & bit) != 0;
}

GraphicsDisplayMode expectedMode(const int mask)
{
    if (hasComponent(mask, 1)) return GraphicsDisplayMode::Image2D;
    if (hasComponent(mask, 2)) return GraphicsDisplayMode::Range2D;
    if (hasComponent(mask, 4)) return GraphicsDisplayMode::PointCloud3D;
    return GraphicsDisplayMode::Surface3D;
}

GraphicsFrame frameForMask(const int mask)
{
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);
    GraphicsFrame frame;
    if (hasComponent(mask, 1)) frame.addImage("image", graphicsImageFromQImage(source), "Image");
    if (hasComponent(mask, 2)) frame.addRange("range", makeRange(), "Range");
    if (hasComponent(mask, 4)) frame.addPointCloud("point-cloud", makeCloud(), "Point Cloud");
    if (hasComponent(mask, 8)) frame.addSurface("surface", makeSurface(), "Surface");
    return frame;
}
}

class GraphicsEngineFrameRoutingTests final : public QObject
{
    Q_OBJECT

private slots:
    void separatesImageTabsFromRangeModes();
    void retainsPerImageMonoWindow();
    void selectsImageModeForImageOnlyFrame();
    void acceptsCompleteGraphicsFrame();
    void selectsPointCloudModeForPointCloudOnlyFrame();
    void selectsSurfaceModeForSurfaceOnlyFrame();
    void frameReplacementClearsMissingPayloads();
    void preservesAllFrameAssets();
    void selectsStrictResourceCohorts();
    void excludesResourcesFromOtherGroups();
    void preservesResourceLocalViewsInSaveSnapshot();
    void reusesSourceBackendsAcrossFrameRevisions();
    void defaultsMultipleSourcesToTabsAndPreservesGridChoice();
    void advancesInactiveSourceGenerations();
    void emitsDisplayModeChangesForSourceSelection();
    void liveFramesKeepStationaryHoverStatus();
    void fallbackUsesFirstAvailableComponent();
    void selectsFirstAvailableModeForAllCombinations_data();
    void selectsFirstAvailableModeForAllCombinations();
    void buildsThreeIndependentPreviewSources();
    void presentsMixedSourceFrames();
    void logsEveryPresentationDrop();
    void validatesExplicitSourceRegistry();
    void coalescesLatestFramesPerSource();
    void waitsForFullInputFpsWindowAndRestartsAfterPause();
    void reportsInputFpsForNamedRangeResource();
    void analyzesRangeFrameFromSurfaceDisplay();
    void analyzesRangeFrameFromPointCloudDisplay();
    void derivedPointCloudBuildsOffGuiThread();
    void derivedPointCloudUsesRangeViewHint();
    void strictPresentationWaitsForDerivedPointCloud();
    void derivedPointCloudBuildSurvivesClearAndDestruction();
    void rejectsStandaloneMeshAnalysis();
    void activeResourcesAliasCurrentFrame();
    void sharedCurrentFrameSurvivesReplacementAndDestruction();
    void declaredStorageAccountsCapacityAndOverflow();
    void sourceSnapshotsPreserveInactiveDataAndSourceLocalIdentity();
    void sourceReregistrationAndImageOnlyTransitionDiscardOldGeometry();
    void publicPageStateAndCommandsFollowModeFilter();
    void nativeFloatStackKeepsIndependentPagesAndSourceValues();
    void destroyingEngineReleasesBlockedProducers_data();
    void destroyingEngineReleasesBlockedProducers();
    void latestOnlyWorkerStressAccountsEveryInput();
    void latestOnlyPresentsWaitingSourcesInArrivalOrder();
    void presentationStatsAccountForEveryOutcome();
    void guiOrderedSubmissionKeepsFifoOrder();
    void workerSettersUseBoundedIngress();
};

// GE-30: a worker floods LatestOnly while the GUI thread drains. Under TSan
// this exercises the re-post decision; every build checks the counters.
void GraphicsEngineFrameRoutingTests::sharedCurrentFrameSurvivesReplacementAndDestruction()
{
    std::shared_ptr<const GraphicsFrame> retained;
    {
        GraphicsEngine engine;
        auto frame = frameForMask(15);
        frame.metadata.frameId = "retained";
        engine.setFrame(std::move(frame));
        retained = engine.currentFrameSnapshot();
        QCOMPARE(retained.get(), &engine.currentFrame());
        QCOMPARE(engine.currentFrameSnapshot().get(), retained.get());
        const auto* z = retained->ranges.front().payload.zValues.data();
        engine.setFrame(frameForMask(1));
        QVERIFY(engine.currentFrameSnapshot().get() != retained.get());
        QCOMPARE(retained->ranges.front().payload.zValues.data(), z);
        engine.clearData();
        QVERIFY(!engine.currentFrameSnapshot()->isValid());
        QVERIFY(retained->isValid());
    }
    QCOMPARE(retained->metadata.frameId, std::string("retained"));
    QCOMPARE(retained->ranges.front().payload.zValues.front(), 1.0F);
    QVERIFY(retained->images.front().payload.isValid());
}

void GraphicsEngineFrameRoutingTests::sourceReregistrationAndImageOnlyTransitionDiscardOldGeometry()
{
    GraphicsEngine engine;
    QVERIFY(engine.setSources({{0U, "a", "A"}}));
    QVERIFY(engine.setSourceFrame("a", "A", frameForMask(2)));
    const auto retained = engine.sourceFrameSnapshot("a");
    QVERIFY(engine.m_sceneState.hasValidRangeFrame());
    QVERIFY(engine.setSourceFrame("a", "A", frameForMask(1)));
    QVERIFY(!engine.currentFrame().hasRangeFrame());
    QVERIFY(!engine.m_sceneState.hasValidRangeFrame());
    QVERIFY(!engine.hasPointCloudData());
    QVERIFY(!engine.hasSurfaceMeshPayload());
    engine.setDisplayMode(GraphicsDisplayMode::Range2D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QVERIFY(retained->hasRangeFrame());
    QVERIFY(engine.setSourceFrame("a", "A", frameForMask(2)));
    QVERIFY(engine.m_sceneState.hasValidRangeFrame());
    QVERIFY(engine.setSources({{0U, "new", "New"}}));
    QVERIFY(!engine.m_sceneState.hasValidRangeFrame());
    QVERIFY(!engine.hasPointCloudData());
    QVERIFY(!engine.hasSurfaceMeshPayload());
    QVERIFY(!engine.m_sceneState.hasValidImage());
    QVERIFY(retained->isValid());
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    QVERIFY(engine.setSourceFrame("b", "B", frameForMask(1)));
    const auto unchanged = engine.sourceFrameSnapshot("b");
    QVERIFY(engine.setSourceFrame("a", "A", frameForMask(2)));
    QVERIFY(engine.setActiveFrameResource("source.1:a/range"));
    QSignalSpy modes(&engine, &GraphicsEngine::displayModeChanged);
    QVERIFY(engine.setSourceFrame("a", "A", frameForMask(1)));
    QCOMPARE(engine.sourceFrameSnapshot("b").get(), unchanged.get());
    QVERIFY(!engine.m_sceneState.hasValidRangeFrame());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QVERIFY(!modes.isEmpty());
}

void GraphicsEngineFrameRoutingTests::publicPageStateAndCommandsFollowModeFilter()
{
    GraphicsEngine engine;
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}, {2U, "pending", "Pending"}}));
    QVERIFY(engine.viewState().pages.empty());
    QVERIFY(!engine.setSourceLayout(GraphicsSourceLayout::Grid));
    QVERIFY(engine.setSourceFrame("a", "A", frameForMask(1)));
    QVERIFY(engine.setSourceFrame("b", "B", frameForMask(1)));
    const auto state = engine.viewState();
    QCOMPARE(state.pages.size(), std::size_t(2));
    QCOMPARE(state.pages.front().id, std::string("a")); QCOMPARE(state.pages.back().id, std::string("b"));
    QVERIFY(state.sourceLayoutAvailable);
    QVERIFY(!engine.setActive2DSource("pending"));
    QVERIFY(engine.setActive2DSource("b"));
    QCOMPARE(engine.viewState().active2DSourceId, std::string("b"));
    const auto root = engine.currentFrameSnapshot();
    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QCOMPARE(engine.currentFrameSnapshot().get(), root.get());
    QVERIFY(!engine.setSourceLayout(static_cast<GraphicsSourceLayout>(42)));
    engine.setFrame(frameForMask(2));
    QCOMPARE(engine.viewState().pages.size(), std::size_t(1));
    QCOMPARE(engine.viewState().pages.front().id, std::string("range"));
    QVERIFY(engine.viewState().pages.front().range);
    QVERIFY(!engine.setActive2DSource("a"));
    QVERIFY(!engine.setSourceLayout(GraphicsSourceLayout::Tabs));
    engine.setFrame(frameForMask(4));
    QVERIFY(engine.viewState().pages.empty());
    QVERIFY(!engine.setActive2DSource("range"));
}

void GraphicsEngineFrameRoutingTests::sourceSnapshotsPreserveInactiveDataAndSourceLocalIdentity()
{
    GraphicsEngine engine;
    QVERIFY(engine.setSources({{0U, "a", "First"}, {1U, "b", "Second"}}));
    QCOMPARE(engine.sources().size(), std::size_t(2));
    QVERIFY(!engine.sourceFrameSnapshot("a"));
    auto first = frameForMask(1);
    first.metadata.frameId = "first";
    QVERIFY(engine.setSourceFrame("a", "First", first));
    const auto retained = engine.sourceFrameSnapshot("a");
    QVERIFY(retained);
    QCOMPARE(retained->images.front().descriptor.id, std::string("image"));
    QCOMPARE(engine.sourceFrameSnapshot("a").get(), retained.get());
    auto second = frameForMask(3);
    second.metadata.frameId = "second";
    QVERIFY(engine.setSourceFrame("b", "Second", second));
    const auto mixed = engine.sourceFrameSnapshot("b");
    QVERIFY(mixed);
    QCOMPARE(mixed->ranges.front().descriptor.id, std::string("range"));
    QCOMPARE(mixed->metadata.frameId, std::string("second"));
    QCOMPARE(engine.sourceFrameSnapshot("a").get(), retained.get());
    first.metadata.frameId = "replacement";
    QVERIFY(engine.setSourceFrame("a", "First", first));
    QVERIFY(engine.sourceFrameSnapshot("a").get() != retained.get());
    QCOMPARE(retained->metadata.frameId, std::string("first"));
    // Weak observations must notice replacements even when unpinned vector capacities are reused.
    std::weak_ptr<const GraphicsFrame> observed;
    const float* reusable = nullptr;
    {
        const auto unpinned = engine.sourceFrameSnapshot("b");
        observed = unpinned;
        // The earlier mixed pin still owns B; replacement first detaches it.
        QVERIFY(engine.setSourceFrame("b", "Second", second));
    }
    {
        const auto unpinned = engine.sourceFrameSnapshot("b");
        observed = unpinned;
        reusable = unpinned->ranges.front().payload.zValues.data();
    }
    second.ranges.front().payload.zValues.front() = 42.0F;
    QVERIFY(engine.setSourceFrame("b", "Second", second));
    {
        const auto replaced = engine.sourceFrameSnapshot("b");
        QVERIFY(observed.owner_before(replaced) || replaced.owner_before(observed));
        QCOMPARE(replaced->ranges.front().payload.zValues.data(), reusable);
        QCOMPARE(replaced->ranges.front().payload.zValues.front(), 42.0F);
    }
    const GraphicsFrame* borrowed = engine.sourceFrameSnapshot("b").get();
    QVERIFY(engine.setSourceFrame("b", "Second", *borrowed));
    QCOMPARE(engine.sourceFrameSnapshot("b")->ranges.front().payload.zValues.front(), 42.0F);
    QCOMPARE(mixed->ranges.front().payload.zValues.front(), 1.0F);
    engine.clearData();
    QVERIFY(!engine.sourceFrameSnapshot("b"));
    QCOMPARE(mixed->ranges.front().payload.zValues.front(), 1.0F);
    QVERIFY(engine.setSources({{0U, "a", "New registration"}}));
    QVERIFY(!engine.sourceFrameSnapshot("a"));
    QVERIFY(!engine.sourceFrameSnapshot("unknown"));
}

void GraphicsEngineFrameRoutingTests::declaredStorageAccountsCapacityAndOverflow()
{
    auto frame = frameForMask(15);
    auto baseline = GraphicsFrameStorage::declaredRetainedBytes(frame);
    QVERIFY(baseline);
    auto& range = frame.ranges.front().payload;
    const auto oldCapacity = range.zValues.capacity();
    range.zValues.reserve(1000);
    QCOMPARE(*GraphicsFrameStorage::declaredRetainedBytes(frame),
        *baseline + (range.zValues.capacity() - oldCapacity) * sizeof(float));
    baseline = GraphicsFrameStorage::declaredRetainedBytes(frame);
    range.intensityValidMask.reserve(1000);
    QCOMPARE(*GraphicsFrameStorage::declaredRetainedBytes(frame), *baseline + range.intensityValidMask.capacity());
    frame.images.front().payload.size = (std::numeric_limits<std::size_t>::max)();
    QVERIFY(!GraphicsFrameStorage::declaredRetainedBytes(frame));
}

void GraphicsEngineFrameRoutingTests::retainsPerImageMonoWindow()
{
    GraphicsEngine engine;
    QImage pixels(4, 4, QImage::Format_Grayscale16);
    pixels.fill(0x1234);
    GraphicsFrame frame;
    frame.addImage("a", graphicsImageFromQImage(pixels), "A");
    frame.addImage("b", graphicsImageFromQImage(pixels), "B");
    engine.setFrame(frame);
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend);
    QVERIFY(engine.setActiveFrameResource("a"));
    auto view = backend->colorView();
    view.monoShift = 2;
    engine.setColorView(view);
    QVERIFY(engine.viewState().imageColorView);
    QVERIFY(engine.viewState().imageColorControlsAvailable);
    QCOMPARE(engine.viewState().imageColorView->monoShift, quint8(2));
    QVERIFY(engine.setActiveFrameResource("b"));
    view = backend->colorView();
    view.monoShift = 5;
    engine.setColorView(view);
    QCOMPARE(engine.viewState().imageColorView->monoShift, quint8(5));
    QVERIFY(engine.setActiveFrameResource("a"));
    QCOMPARE(backend->colorView().monoShift, quint8(2));
    QVERIFY(engine.setActiveFrameResource("b"));
    QCOMPARE(backend->colorView().monoShift, quint8(5));
    engine.setFrame(frame);
    QVERIFY(engine.setActiveFrameResource("a"));
    QCOMPARE(backend->colorView().monoShift, quint8(2));
    backend->setSourceLayout(GraphicsSourceLayout::Grid);
    backend->setSourceLayout(GraphicsSourceLayout::Tabs);
    QVERIFY(engine.setActiveFrameResource("b"));
    QCOMPARE(backend->colorView().monoShift, quint8(5));
}

void GraphicsEngineFrameRoutingTests::separatesImageTabsFromRangeModes()
{
    const auto frame = [] {
        GraphicsFrame result;
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(Qt::red);
        result.addImage("image.a", graphicsImageFromQImage(image), "A", "camera")
            .addImage("image.b", graphicsImageFromQImage(image), "B", "camera")
            .addImage("image.c", graphicsImageFromQImage(image), "C", "camera")
            .addRange("range", makeRange(), "Range", "camera");
        return result;
    };
    GraphicsEngine engine;
    engine.setFrame(frame());
    auto* tabs = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(tabs != nullptr);
    QCOMPARE(tabs->count(), 3);
    for (int i = 0; i < tabs->count(); ++i) QVERIFY(tabs->tabData(i).toString() != "range");
    tabs->setCurrentIndex(1);
    QCOMPARE(engine.activeFrameResource(), QStringLiteral("image.b"));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
    for (int i = 0; i < 3; ++i) {
        engine.setFrame(frame());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
    }
    engine.setDisplayMode(GraphicsDisplayMode::Range2D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    QCOMPARE(tabs->count(), 1);
    QCOMPARE(tabs->tabData(0).toString(), QStringLiteral("range"));
    engine.setFrame(frame());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    engine.setDisplayMode(GraphicsDisplayMode::Image2D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QCOMPARE(tabs->count(), 3);
    QCOMPARE(engine.activeFrameResource(), QStringLiteral("image.b"));
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);
    backend->setSourceLayout(GraphicsSourceLayout::Grid);
    engine.setDisplayMode(GraphicsDisplayMode::Range2D);
    engine.setFrame(frame());
    QCOMPARE(tabs->count(), 1);
    engine.setDisplayMode(GraphicsDisplayMode::Image2D);
    QCOMPARE(backend->sourceLayout(), GraphicsSourceLayout::Grid);
    QCOMPARE(tabs->count(), 3);
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    GraphicsFrame imagesOnly = frame();
    imagesOnly.ranges.clear();
    engine.setFrame(std::move(imagesOnly));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    engine.setFrame(frame());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
}


void GraphicsEngineFrameRoutingTests::latestOnlyWorkerStressAccountsEveryInput()
{
    GraphicsEngine engine;
    engine.resize(160, 120);
    engine.show();
    std::atomic<bool> stop{false};
    std::thread producer([&engine, &stop]()
    {
        while (!stop.load())
        {
            GraphicsPresentationFrame frame;
            frame.payload = frameForMask(1);
            (void)engine.submitPresentation(
                std::move(frame), GraphicsPresentationPolicy::LatestOnly);
        }
    });

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 500)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    stop.store(true);
    producer.join();
    // Drain the last pending frame.
    QTRY_COMPARE(engine.presentationStats().queueDepth, std::uint64_t(0U));

    const GraphicsPresentationStats stats = engine.presentationStats();
    QVERIFY(stats.presented > 0U);
    QCOMPARE(stats.input,
             stats.presented + stats.skipped + stats.coalesced
                 + stats.staleDiscarded + stats.cancelled);
}

namespace
{
GraphicsPresentationFrame sourceFrame(const char* sourceId, std::function<void()> onApplied = {})
{
    GraphicsPresentationFrame frame;
    frame.payload = frameForMask(1);
    frame.sourceId = sourceId;
    frame.onApplied = std::move(onApplied);
    return frame;
}

bool accountsEveryInput(const GraphicsPresentationStats& stats)
{
    return stats.input == stats.presented + stats.skipped + stats.coalesced
        + stats.staleDiscarded + stats.cancelled + stats.queueDepth;
}
}

// GE-31: a source that refills after every presentation cannot starve a
// source that was already waiting. Both key orders are checked because the
// previous map-order drain favored whichever key the hash placed first.
void GraphicsEngineFrameRoutingTests::latestOnlyPresentsWaitingSourcesInArrivalOrder()
{
    for (const auto& order : {std::pair{"a", "b"}, std::pair{"b", "a"}})
    {
        // Plain locals: C++17 lambdas cannot capture structured bindings.
        const char* const fast = order.first;
        const char* const slow = order.second;
        GraphicsEngine engine;
        QVERIFY(engine.setSources({{0U, fast, fast}, {1U, slow, slow}}));
        int fastApplied = 0;
        int fastAppliedWhenSlowPresented = -1;
        std::function<void()> submitFast;
        submitFast = [&]()
        {
            (void)engine.submitPresentation(
                sourceFrame(fast, [&]()
                {
                    ++fastApplied;
                    if (fastApplied < 50)
                    {
                        submitFast();
                    }
                }),
                GraphicsPresentationPolicy::LatestOnly);
        };
        QVERIFY(engine.submitPresentation(
            sourceFrame(slow, [&]() { fastAppliedWhenSlowPresented = fastApplied; }),
            GraphicsPresentationPolicy::LatestOnly));
        submitFast();

        QTRY_COMPARE(fastApplied, 50);
        // The slow source was pending first, so it is presented first.
        QCOMPARE(fastAppliedWhenSlowPresented, 0);
        QVERIFY(accountsEveryInput(engine.presentationStats()));
    }
}

// GE-38: frames dropped by source re-registration and clear are counted as
// cancelled, frames for a hidden engine as skipped, and no dropped frame is
// counted as stale.
void GraphicsEngineFrameRoutingTests::presentationStatsAccountForEveryOutcome()
{
    GraphicsEngine engine; // Never shown: applied frames are skipped.
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    QVERIFY(engine.submitPresentation(sourceFrame("a"), GraphicsPresentationPolicy::LatestOnly));
    QVERIFY(engine.submitPresentation(sourceFrame("b"), GraphicsPresentationPolicy::LatestOnly));
    QVERIFY(engine.submitPresentation(sourceFrame("a"), GraphicsPresentationPolicy::LatestOnly));
    GraphicsPresentationStats stats = engine.presentationStats();
    QCOMPARE(stats.input, std::uint64_t(3U));
    QCOMPARE(stats.coalesced, std::uint64_t(1U));
    QCOMPARE(stats.queueDepth, std::uint64_t(2U));

    // Re-registration drops both pending frames.
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    stats = engine.presentationStats();
    QCOMPARE(stats.cancelled, std::uint64_t(2U));
    QCOMPARE(stats.queueDepth, std::uint64_t(0U));

    // Clear drops a pending frame the same way.
    QVERIFY(engine.submitPresentation(sourceFrame("b"), GraphicsPresentationPolicy::LatestOnly));
    engine.enqueuePresentationClear();
    QCOMPARE(engine.presentationStats().cancelled, std::uint64_t(3U));

    // A frame that reaches the hidden engine is skipped, not presented.
    QVERIFY(engine.submitPresentation(sourceFrame("a"), GraphicsPresentationPolicy::LatestOnly));
    QTRY_COMPARE(engine.presentationStats().skipped, std::uint64_t(1U));
    QCoreApplication::processEvents();

    stats = engine.presentationStats();
    QCOMPARE(stats.presented, std::uint64_t(0U));
    QCOMPARE(stats.staleDiscarded, std::uint64_t(0U));
    QCOMPARE(stats.queueDepth, std::uint64_t(0U));
    QVERIFY(accountsEveryInput(stats));
}

// GE-38: a GUI-thread Ordered submission applies frames that workers queued
// earlier before its own frame.
void GraphicsEngineFrameRoutingTests::guiOrderedSubmissionKeepsFifoOrder()
{
    GraphicsEngine engine;
    engine.resize(160, 120);
    engine.show();
    QStringList order;
    const auto frameNamed = [&order](const QString& name)
    {
        GraphicsPresentationFrame frame;
        frame.payload = frameForMask(1);
        frame.onApplied = [&order, name]() { order.push_back(name); };
        return frame;
    };

    // Queue one frame from a worker without letting the GUI drain it.
    std::thread producer([&engine, &frameNamed]()
    {
        (void)engine.submitPresentation(frameNamed(QStringLiteral("worker")),
                                        GraphicsPresentationPolicy::Ordered);
    });
    producer.join();
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));

    QVERIFY(engine.submitPresentation(frameNamed(QStringLiteral("gui")),
                                      GraphicsPresentationPolicy::Ordered));
    QCOMPARE(order, (QStringList{QStringLiteral("worker"), QStringLiteral("gui")}));
    QCoreApplication::processEvents(); // The stale wake event finds an empty queue.
    QCOMPARE(order.size(), 2);
    QVERIFY(accountsEveryInput(engine.presentationStats()));
}

// GE-32: worker setFrame()/clearData() use bounded ingress. A worker
// setFrame() is released by shutdown instead of blocking forever on a GUI
// thread that is not processing events, and clearData() only schedules.
void GraphicsEngineFrameRoutingTests::workerSettersUseBoundedIngress()
{
    GraphicsEngine engine;
    std::atomic<bool> cleared{false};
    std::thread clearer([&engine, &cleared]()
    {
        engine.clearData();
        cleared.store(true);
    });
    clearer.join();
    QVERIFY(cleared.load());

    std::atomic<bool> returned{false};
    std::thread producer([&engine, &returned]()
    {
        engine.setFrame(frameForMask(1));
        returned.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool blockedUntilShutdown = !returned.load();
    engine.beginPresentationShutdown();
    producer.join();
    QVERIFY(blockedUntilShutdown);
    QVERIFY(returned.load());
    // The released Strict frame is counted when its queued event is handled.
    QCoreApplication::processEvents();
    QCOMPARE(engine.presentationStats().cancelled, std::uint64_t(1U));
}

void GraphicsEngineFrameRoutingTests::destroyingEngineReleasesBlockedProducers_data()
{
    QTest::addColumn<int>("policy");
    QTest::newRow("strict") << static_cast<int>(GraphicsPresentationPolicy::Strict);
    QTest::newRow("ordered") << static_cast<int>(GraphicsPresentationPolicy::Ordered);
}

// GE-27: destroying the engine must wait for worker calls that entered its
// ingress. Before the drain, a released Strict producer re-locked the
// destroyed ingress mutex and terminated with std::system_error.
void GraphicsEngineFrameRoutingTests::destroyingEngineReleasesBlockedProducers()
{
    QFETCH(int, policy);
    const auto presentationPolicy = static_cast<GraphicsPresentationPolicy>(policy);

    for (int iteration = 0; iteration < 25; ++iteration)
    {
        auto* engine = new GraphicsEngine();
        std::atomic<bool> entered{false};
        std::atomic<bool> returned{false};
        std::atomic<bool> accepted{true};
        std::thread producer([engine, presentationPolicy, &entered, &returned, &accepted]()
        {
            if (presentationPolicy == GraphicsPresentationPolicy::Ordered)
            {
                // Fill the one-slot Ordered queue; the GUI thread does not
                // drain it, so the next submission applies backpressure.
                GraphicsPresentationFrame first;
                first.payload = frameForMask(1);
                (void)engine->submitPresentation(std::move(first), presentationPolicy);
            }
            entered.store(true);
            GraphicsPresentationFrame frame;
            frame.payload = frameForMask(1);
            accepted.store(engine->submitPresentation(std::move(frame), presentationPolicy));
            returned.store(true);
        });

        while (!entered.load())
        {
            std::this_thread::yield();
        }
        // No event processing: the producer stays blocked in admission.
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const bool blockedBeforeDestruction = !returned.load();

        delete engine;
        // Join before any QVERIFY so a failure cannot abandon a joinable thread.
        producer.join();
        QVERIFY(blockedBeforeDestruction);
        QVERIFY(!accepted.load());
    }
}

void GraphicsEngineFrameRoutingTests::waitsForFullInputFpsWindowAndRestartsAfterPause()
{
    GraphicsEngine engine;
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    GraphicsFrame frame;
    frame.addImage("image", graphicsImageFromQImage(image), "Image");
    engine.setFrame(std::move(frame));
    QVERIFY(!engine.m_viewRateSamples.isEmpty());
    const auto source = engine.m_viewRateSamples.begin().key();
    const auto now = engine.m_frameRateTimer.elapsed();
    auto& samples = engine.m_viewRateSamples[source];
    samples = {{now - 14}, {now}};
    engine.m_viewRateStartedMs[source] = now - 14;
    engine.m_lastFpsRefreshMs = -1;
    QVERIFY(engine.fpsText().isEmpty());
    samples.clear();
    for (int index = 0; index <= 68; ++index)
        samples.push_back({now - 1000 + qRound(index * 1000.0 / 68.0)});
    engine.m_viewRateStartedMs[source] = now - 1000;
    QCOMPARE(engine.fpsText(), QStringLiteral("FPS 68.0"));
    samples.back().timeMs = engine.m_frameRateTimer.elapsed() - 1001;
    engine.noteViewInput(source);
    QCOMPARE(samples.size(), std::size_t{1});
    QVERIFY(engine.fpsText().isEmpty());

    GraphicsEngine namedEngine;
    QVERIFY(namedEngine.setSources({
        {0U, "first", "First"},
        {1U, "second", "Second"}}));
    GraphicsFrame namedFrame;
    namedFrame.addImage("image", graphicsImageFromQImage(image), "Image");
    QVERIFY(namedEngine.setPreviewSourceFrame(
        QStringLiteral("first"), QStringLiteral("First"), namedFrame));
    QVERIFY(namedEngine.m_viewRateSamples.contains(QStringLiteral("first")));
    QVERIFY(!namedEngine.m_viewRateSamples.contains(QString()));
}

void GraphicsEngineFrameRoutingTests::reportsInputFpsForNamedRangeResource()
{
    GraphicsEngine engine;
    for (int index = 0; index < 2; ++index)
    {
        GraphicsFrame frame;
        frame.addRange("range.live", makeRange(), "Range");
        engine.setFrame(std::move(frame));
    }
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    const QString source = engine.m_imageBackend->activeSource();
    QVERIFY(!source.isEmpty());
    QVERIFY(engine.m_viewRateSamples.contains(source));

    // fpsText() must read the same per-resource key that applyFrame() records.
    const auto now = engine.m_frameRateTimer.elapsed();
    auto& samples = engine.m_viewRateSamples[source];
    samples.clear();
    for (int index = 0; index <= 30; ++index)
        samples.push_back({now - 1000 + qRound(index * 1000.0 / 30.0)});
    engine.m_viewRateStartedMs[source] = now - 1000;
    engine.m_lastFpsRefreshMs = -1;
    QCOMPARE(engine.fpsText(), QStringLiteral("FPS 30.0"));
}

void GraphicsEngineFrameRoutingTests::selectsImageModeForImageOnlyFrame()
{
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);
    GraphicsFrame frame;
    frame.addImage("image", graphicsImageFromQImage(source), "Image");

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasImage());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
}

void GraphicsEngineFrameRoutingTests::acceptsCompleteGraphicsFrame()
{
    GraphicsEngine engine;
    GraphicsFrame frame;
    frame.addRange("range", makeRange(), "Range");
    frame.metadata.sourceName = "test";
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasRangeFrame());
    QCOMPARE(engine.currentFrame().metadata.sourceName, std::string("test"));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
}

void GraphicsEngineFrameRoutingTests::selectsPointCloudModeForPointCloudOnlyFrame()
{
    GraphicsFrame frame;
    frame.addPointCloud("point-cloud", makeCloud(), "Point Cloud");

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasPointCloud());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
}

void GraphicsEngineFrameRoutingTests::selectsSurfaceModeForSurfaceOnlyFrame()
{
    GraphicsFrame frame;
    frame.addSurface("surface", makeSurface(), "Surface");

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasSurfaceMesh());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
}

void GraphicsEngineFrameRoutingTests::frameReplacementClearsMissingPayloads()
{
    GraphicsEngine engine;
    GraphicsFrame first;
    first.addRange("range", makeRange(), "Range")
        .addPointCloud("point-cloud", makeCloud(), "Point Cloud")
        .addSurface("surface", makeSurface(), "Surface");
    engine.setFrame(std::move(first));
    QVERIFY(engine.currentFrame().hasPointCloud());
    QVERIFY(engine.currentFrame().hasSurfaceMesh());

    GraphicsFrame replacement;
    replacement.addRange("range", makeRange(), "Range");
    engine.setFrame(std::move(replacement));

    QVERIFY(engine.currentFrame().hasRangeFrame());
    QVERIFY(!engine.currentFrame().hasPointCloud());
    QVERIFY(!engine.currentFrame().hasSurfaceMesh());
}

void GraphicsEngineFrameRoutingTests::preservesAllFrameAssets()
{
    GraphicsEngine engine;
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);
    GraphicsFrame frame;
    frame.addImage("image", graphicsImageFromQImage(source), "Image")
        .addRange("range", makeRange(), "Range")
        .addPointCloud("point-cloud", makeCloud(), "Point Cloud")
        .addSurface("surface", makeSurface(), "Surface");
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasImage());
    QVERIFY(engine.currentFrame().hasRangeFrame());
    QVERIFY(engine.currentFrame().hasPointCloud());
    QVERIFY(engine.currentFrame().hasSurfaceMesh());
}

void GraphicsEngineFrameRoutingTests::selectsStrictResourceCohorts()
{
    QImage imageA(2, 2, QImage::Format_RGB888);
    QImage imageB(2, 2, QImage::Format_RGB888);
    imageA.fill(Qt::red);
    imageB.fill(Qt::blue);
    GraphicsFrame frame;
    frame.addImage("image.a", graphicsImageFromQImage(imageA), "Image A", "a")
        .addRange("range.a", makeRange(), "Range A", "a")
        .addImage("image.b", graphicsImageFromQImage(imageB), "Image B", "b")
        .addRange("range.b", makeRange(), "Range B", "b");

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));
    QVERIFY(engine.setActiveFrameResource(QStringLiteral("range.b")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    QCOMPARE(engine.activeFrameResource(), QStringLiteral("range.b"));
    QCOMPARE(engine.m_activeImageResourceId, QStringLiteral("image.b"));
    QCOMPARE(engine.m_activeRangeResourceId, QStringLiteral("range.b"));

    engine.setDisplayMode(GraphicsDisplayMode::Image2D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QCOMPARE(engine.activeFrameResource(), QStringLiteral("image.b"));
    QCOMPARE(engine.m_activeRangeResourceId, QStringLiteral("range.b"));
}

void GraphicsEngineFrameRoutingTests::excludesResourcesFromOtherGroups()
{
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    GraphicsFrame frame;
    frame.addImage("image.a", graphicsImageFromQImage(image), "Image A", "a")
        .addRange("range.b", makeRange(), "Range B", "b");

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));
    QVERIFY(engine.m_sceneState.nativeImage.has_value());
    QVERIFY(engine.m_sceneState.rangeFrame == nullptr);

    QVERIFY(engine.setActiveFrameResource(QStringLiteral("range.b")));
    QVERIFY(!engine.m_sceneState.nativeImage.has_value());
    QVERIFY(engine.m_sceneState.rangeFrame != nullptr);
    // GE-37: the scene mirror aliases the frame's resource instead of copying it.
    QCOMPARE(engine.m_sceneState.rangeFrame.get(), &engine.currentFrame().ranges.front().payload);
}

// GE-37: active resources are shared with the current frame, and a view keeps
// its aliased payload alive after the next frame replaces the current frame.
void GraphicsEngineFrameRoutingTests::activeResourcesAliasCurrentFrame()
{
    GraphicsFrame frame;
    frame.addRange("range", makeRange(), "Range")
        .addPointCloud("cloud", makeCloud(), "Cloud")
        .addSurface("surface", makeSurface(), "Surface");
    GraphicsEngine engine;
    engine.setFrame(std::move(frame));
    QVERIFY(engine.setActiveFrameResource(QStringLiteral("cloud")));
    QCOMPARE(engine.m_pointCloudData.get(), &engine.currentFrame().pointClouds.front().payload);
    QVERIFY(engine.setActiveFrameResource(QStringLiteral("surface")));
    QCOMPARE(engine.m_surfaceMeshData.get(), &engine.currentFrame().surfaces.front().payload);
    QVERIFY(engine.setActiveFrameResource(QStringLiteral("range")));
    const std::shared_ptr<const RangeFrame> retained = engine.m_sceneState.rangeFrame;
    QCOMPARE(retained.get(), &engine.currentFrame().ranges.front().payload);

    GraphicsFrame next;
    next.addRange("range", makeRange(), "Range");
    engine.setFrame(std::move(next));
    QVERIFY(retained.get() != engine.m_sceneState.rangeFrame.get());
    QCOMPARE(retained->width, 2); // still readable: shared ownership of the old frame
}

void GraphicsEngineFrameRoutingTests::preservesResourceLocalViewsInSaveSnapshot()
{
    InitialView3D rangeView;
    rangeView.distanceScale = 1.25;
    InitialView3D surfaceView;
    surfaceView.distanceScale = 2.5;
    GraphicsFrame frame;
    frame.addRange("range", makeRange(), "Range", "primary")
        .addSurface("surface", makeSurface(), "Surface", "primary", surfaceView);
    frame.ranges.front().initialView = rangeView;

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));
    const GraphicsFrame saved = engine.frameSnapshotForSave();
    QVERIFY(saved.ranges.front().initialView.has_value());
    QVERIFY(saved.surfaces.front().initialView.has_value());
    QCOMPARE(saved.ranges.front().initialView->distanceScale, 1.25);
    QCOMPARE(saved.surfaces.front().initialView->distanceScale, 2.5);
}

void GraphicsEngineFrameRoutingTests::reusesSourceBackendsAcrossFrameRevisions()
{
    const auto makeFrame = []()
    {
        QImage first(2, 2, QImage::Format_RGB888);
        QImage second(2, 2, QImage::Format_RGB888);
        first.fill(Qt::red);
        second.fill(Qt::blue);
        GraphicsFrame frame;
        frame.addImage("image.a", graphicsImageFromQImage(first), "Image A", "a")
            .addImage("image.b", graphicsImageFromQImage(second), "Image B", "b");
        return frame;
    };
    const auto sourcePage = [](GraphicsEngine& engine, const QString& id) -> QWidget*
    {
        for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
        {
            if (page->property("graphicsSourceId").toString() == id) return page;
        }
        return nullptr;
    };

    GraphicsEngine engine;
    engine.setFrame(makeFrame());
    QVERIFY(engine.setActiveFrameResource(QStringLiteral("image.b")));
    QWidget* const firstPage = sourcePage(engine, QStringLiteral("image.b"));
    QVERIFY(firstPage != nullptr);

    engine.setFrame(makeFrame());
    QCOMPARE(sourcePage(engine, QStringLiteral("image.b")), firstPage);
    QCOMPARE(engine.activeFrameResource(), QStringLiteral("image.b"));
}

void GraphicsEngineFrameRoutingTests::defaultsMultipleSourcesToTabsAndPreservesGridChoice()
{
    const auto makeFrame = [](const int count)
    {
        GraphicsFrame frame;
        for (int index = 0; index < count; ++index)
        {
            QImage image(2, 2, QImage::Format_RGB888);
            image.fill(QColor::fromHsv(index * 80, 255, 255));
            const std::string id = "image." + std::to_string(index);
            frame.addImage(id, graphicsImageFromQImage(image), id);
        }
        return frame;
    };

    GraphicsEngine engine;
    engine.setFrame(makeFrame(2));
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);
    QCOMPARE(backend->sourceLayout(), GraphicsSourceLayout::Tabs);

    backend->setSourceLayout(GraphicsSourceLayout::Grid);
    engine.setFrame(makeFrame(1));
    engine.setFrame(makeFrame(3));
    QCOMPARE(backend->sourceLayout(), GraphicsSourceLayout::Grid);
}

void GraphicsEngineFrameRoutingTests::advancesInactiveSourceGenerations()
{
    const auto makeFrame = []()
    {
        QImage first(2, 2, QImage::Format_RGB888);
        QImage second(2, 2, QImage::Format_RGB888);
        first.fill(Qt::red);
        second.fill(Qt::blue);
        GraphicsFrame frame;
        frame.addImage("image.a", graphicsImageFromQImage(first), "Image A", "a")
            .addImage("image.b", graphicsImageFromQImage(second), "Image B", "b");
        return frame;
    };

    GraphicsEngine engine;
    engine.setFrame(makeFrame());
    const std::uint64_t firstGeneration =
        engine.measurementGeneration(QStringLiteral("image.b"));
    QVERIFY(firstGeneration > 0U);
    QVERIFY(engine.setActiveFrameResource(QStringLiteral("image.a")));
    engine.setFrame(makeFrame());
    QVERIFY(engine.measurementGeneration(QStringLiteral("image.b")) > firstGeneration);
}

void GraphicsEngineFrameRoutingTests::emitsDisplayModeChangesForSourceSelection()
{
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    GraphicsFrame frame;
    frame.addImage("image", graphicsImageFromQImage(image), "Image", "image")
        .addRange("range", makeRange(), "Range", "range");

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));
    QSignalSpy modeSpy(&engine, &GraphicsEngine::displayModeChanged);
    QVERIFY(engine.setActiveFrameResource(QStringLiteral("range")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    QCOMPARE(modeSpy.size(), 1);

    QVERIFY(engine.setActiveFrameResource(QStringLiteral("image")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QCOMPARE(modeSpy.size(), 2);
}

void GraphicsEngineFrameRoutingTests::liveFramesKeepStationaryHoverStatus()
{
    const auto makeLiveFrame = [](const int seed)
    {
        QImage image(64, 48, QImage::Format_RGB888);
        image.fill(QColor::fromHsv(seed % 360, 200, 200));
        GraphicsFrame frame;
        frame.addImage("dma.0", graphicsImageFromQImage(image), "DMA 0", "dma.0");
        frame.metadata.frameIndex = static_cast<std::uint64_t>(seed) + 1U;
        return frame;
    };

    GraphicsEngine engine;
    engine.resize(420, 320);
    engine.show();
    engine.setFrame(makeLiveFrame(0));
    QCoreApplication::processEvents();

    auto* pointerStatus = engine.findChild<QLabel*>(QStringLiteral("EngineStatusPointer"));
    QVERIFY(pointerStatus != nullptr);
    QGraphicsView* view = nullptr;
    for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
    {
        if (page->property("graphicsSourceId").toString() == QStringLiteral("dma.0"))
        {
            view = page->findChild<QGraphicsView*>();
            break;
        }
    }
    QVERIFY(view != nullptr);

    QMouseEvent move(
        QEvent::MouseMove,
        QPointF(view->viewport()->rect().center()),
        view->viewport()->mapToGlobal(view->viewport()->rect().center()),
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier);
    QCoreApplication::sendEvent(view->viewport(), &move);
    QVERIFY2(!pointerStatus->text().isEmpty(), "Initial hover must report the pointed sample");

    // The pointer stays still while a live source keeps replacing frames.
    for (int frame = 1; frame <= 5; ++frame)
    {
        engine.setFrame(makeLiveFrame(frame));
        QTest::qWait(150);
        QCoreApplication::processEvents();
        QVERIFY2(!pointerStatus->text().isEmpty(),
                 "A live frame must not clear the stationary hover readout");
    }
}

void GraphicsEngineFrameRoutingTests::fallbackUsesFirstAvailableComponent()
{
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);
    GraphicsFrame complete;
    complete.addImage("image", graphicsImageFromQImage(source), "Image")
        .addRange("range", makeRange(), "Range")
        .addPointCloud("point-cloud", makeCloud(), "Point Cloud")
        .addSurface("surface", makeSurface(), "Surface");

    GraphicsEngine engine;
    engine.setFrame(std::move(complete));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);

    GraphicsFrame replacement;
    replacement.addImage("image", graphicsImageFromQImage(source), "Image");
    engine.setFrame(std::move(replacement));

    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QVERIFY(engine.currentFrame().hasImage());
    QVERIFY(!engine.currentFrame().hasRangeFrame());
}

void GraphicsEngineFrameRoutingTests::selectsFirstAvailableModeForAllCombinations_data()
{
    QTest::addColumn<int>("componentMask");
    for (int mask = 1; mask <= 15; ++mask)
    {
        QTest::newRow(qPrintable(QStringLiteral("mask-%1").arg(mask))) << mask;
    }
}

void GraphicsEngineFrameRoutingTests::selectsFirstAvailableModeForAllCombinations()
{
    QFETCH(int, componentMask);
    GraphicsEngine engine;
    engine.setFrame(frameForMask(componentMask));
    QCOMPARE(engine.displayMode(), expectedMode(componentMask));
}

void GraphicsEngineFrameRoutingTests::logsEveryPresentationDrop()
{
    dropLogs.clear();
    const auto previous = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& text) {
        std::lock_guard lock(dropLogMutex);
        dropLogs.push_back(text);
    });
    const auto restore = qScopeGuard([previous] { qInstallMessageHandler(previous); });
    const auto logged = [](const QString& reason) {
        std::lock_guard lock(dropLogMutex);
        return std::any_of(dropLogs.cbegin(), dropLogs.cend(), [&](const auto& text) { return text.contains(reason); });
    };
    GraphicsEngine engine;
    QVERIFY(engine.setSources({{0, "heli", "Heli"}}));
    for (int i = 0; i < 2; ++i) {
        auto unknown = sourceFrame("unknown");
        unknown.frameSequence = 42 + i;
        QVERIFY(!engine.submitPresentation(std::move(unknown), GraphicsPresentationPolicy::Strict));
    }
    QVERIFY(logged("source-not-registered"));
    QVERIFY(logged("sequence=42"));
    QVERIFY(logged("sequence=43"));
    QVERIFY(engine.submitPresentation(sourceFrame("heli"), GraphicsPresentationPolicy::Strict));
    QVERIFY(logged("reason=target-hidden"));
    engine.show();
    auto invalid = sourceFrame("heli");
    invalid.payload = {};
    QVERIFY(engine.submitPresentation(std::move(invalid), GraphicsPresentationPolicy::Strict));
    QVERIFY(logged("reason=invalid-graphics-frame"));
    QVERIFY(logged("frame has no resources"));
    auto route = std::make_shared<GraphicsPresentationRouteState>();
    const auto generation = route->advanceGeneration();
    route->advanceGeneration();
    for (const auto policy : {GraphicsPresentationPolicy::Strict, GraphicsPresentationPolicy::Ordered,
                              GraphicsPresentationPolicy::LatestOnly}) {
        auto stale = sourceFrame("heli");
        stale.routeToken = GraphicsPresentationRouteToken{route, generation};
        QVERIFY(!engine.submitPresentation(std::move(stale), policy));
    }
    QVERIFY(logged("outcome=stale-discarded"));
    QVERIFY(engine.submitPresentation(sourceFrame("heli"), GraphicsPresentationPolicy::LatestOnly));
    QVERIFY(engine.submitPresentation(sourceFrame("heli"), GraphicsPresentationPolicy::LatestOnly));
    QVERIFY(logged("latest-only-replaced-by-newer-frame"));
    engine.enqueuePresentationClear();
    QVERIFY(logged("outcome=cancelled reason=clear"));
    QVERIFY(engine.submitPresentation(sourceFrame("heli"), GraphicsPresentationPolicy::LatestOnly));
    QVERIFY(engine.setSources({{0, "heli", "Heli"}}));
    QVERIFY(logged("outcome=cancelled reason=source-reregistration"));
    QVERIFY(engine.submitPresentation(sourceFrame("heli"), GraphicsPresentationPolicy::LatestOnly));
    engine.beginPresentationShutdown();
    QVERIFY(logged("outcome=cancelled reason=shutdown"));
    QVERIFY(!engine.submitPresentation(sourceFrame("heli"), GraphicsPresentationPolicy::Strict));
    QVERIFY(logged("outcome=rejected reason=strict-shutdown"));

    auto duplicate = frameForMask(3);
    duplicate.ranges.front().descriptor.id = duplicate.images.front().descriptor.id;
    QVERIFY(!duplicate.isValid());
    QVERIFY(duplicate.validationFailureReason().find("duplicate resource id") != std::string::npos);
    auto registration = frameForMask(3);
    registration.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    registration.images.front().descriptor.registeredResourceId = "missing";
    QVERIFY(!registration.isValid());
    QVERIFY(registration.validationFailureReason().find("target not found=missing") != std::string::npos);
}

void GraphicsEngineFrameRoutingTests::presentsMixedSourceFrames()
{
    GraphicsEngine engine;
    engine.resize(700, 600);
    engine.show();
    QVERIFY(engine.setSources({{0U, "heli", "Heli"}}));
    auto mixed = frameForMask(3);
    mixed.addImage("image.second", mixed.images.front().payload, "Second")
        .addImage("image.third", mixed.images.front().payload, "Third");
    mixed.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    mixed.images.front().descriptor.registeredResourceId = "range";
    GraphicsPresentationFrame input;
    input.sourceId = "heli";
    input.payload = mixed;
    QVERIFY(engine.submitPresentation(std::move(input), GraphicsPresentationPolicy::Strict));
    QCOMPARE(engine.presentationStats().skipped, std::uint64_t{0});
    QCOMPARE(engine.presentationStats().presented, std::uint64_t{1});
    QCOMPARE(engine.currentFrame().images.size(), std::size_t{3});
    QCOMPARE(engine.currentFrame().ranges.size(), std::size_t{1});
    QVERIFY(engine.setActiveFrameResource(QStringLiteral("range")));
    for (const int mask : {2, 4, 8, 15}) {
        GraphicsPresentationFrame next;
        next.sourceId = "heli";
        next.payload = frameForMask(mask);
        QVERIFY(engine.submitPresentation(std::move(next), GraphicsPresentationPolicy::Strict));
        QCOMPARE(engine.presentationStats().skipped, std::uint64_t{0});
        QCOMPARE(engine.currentFrame().images.size(), std::size_t{(mask & 1) ? 1U : 0U});
        QCOMPARE(engine.currentFrame().ranges.size(), std::size_t{(mask & 2) ? 1U : 0U});
        QCOMPARE(engine.currentFrame().pointClouds.size(), std::size_t{(mask & 4) ? 1U : 0U});
        QCOMPARE(engine.currentFrame().surfaces.size(), std::size_t{(mask & 8) ? 1U : 0U});
    }

    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    QVERIFY(engine.setSourceFrame("a", "A", mixed));
    QVERIFY(engine.setSourceFrame("b", "B", mixed));
    QCOMPARE(engine.currentFrame().images.size(), std::size_t{6});
    QCOMPARE(engine.currentFrame().ranges.size(), std::size_t{2});
    QVERIFY(engine.currentFrame().isValid());
    QCOMPARE(engine.currentFrame().images.front().descriptor.registeredResourceId,
             engine.currentFrame().ranges.front().descriptor.id);
    QVERIFY(engine.currentFrame().ranges[0].descriptor.id != engine.currentFrame().ranges[1].descriptor.id);
    QVERIFY(engine.setSourceFrame("a", "A", frameForMask(1)));
    QCOMPARE(engine.currentFrame().images.size(), std::size_t{4});
    QCOMPARE(engine.currentFrame().ranges.size(), std::size_t{1});
    QVERIFY(!engine.setSourceFrame("unknown", "Unknown", mixed));
    QVERIFY(!engine.setSourceFrame("a", "A", GraphicsFrame{}));
    engine.clearData();
    QVERIFY(engine.setSourceFrame("a", "A", mixed));
    QCOMPARE(engine.currentFrame().ranges.size(), std::size_t{1});
    QVERIFY(engine.setSourceFrame("b", "B", frameForMask(1)));
    QVERIFY(engine.setSourceFrame("a", "A", frameForMask(1)));
    QCOMPARE(engine.m_sourceFrames.size(), 2);
    QVERIFY(engine.m_namedImagePreviewActive);
    QVERIFY(engine.currentFrame().ranges.empty());
    QVERIFY(engine.setSources({{0U, "z", "First"}, {1U, "a", "Second"}}));
    QVERIFY(engine.setSourceFrame("z", "First", mixed));
    QVERIFY(engine.setSourceFrame("a", "Second", mixed));
    QVERIFY(engine.currentFrame().ranges.front().descriptor.id.find("source.1:z/") == 0);
    QVERIFY(engine.setSourceFrame("z", "First", frameForMask(1)));
    QVERIFY(engine.setSourceFrame("a", "Second", frameForMask(1)));
    const auto* tabs = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(tabs);
    QCOMPARE(tabs->tabText(0), QStringLiteral("First"));
    QCOMPARE(tabs->tabText(1), QStringLiteral("Second"));
}

void GraphicsEngineFrameRoutingTests::buildsThreeIndependentPreviewSources()
{
    GraphicsEngine engine;
    QVERIFY(engine.setSources({
        {0U, "input-1", "Input 1"},
        {1U, "input-2", "Input 2"},
        {2U, "input-3", "Input 3"}}));
    for (const int index : {2, 0, 1})
    {
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(QColor::fromHsv(index * 80, 255, 255));
        GraphicsFrame frame;
        frame.addImage("image", graphicsImageFromQImage(image), "Image");
        QVERIFY(engine.setPreviewSourceFrame(
            QStringLiteral("input-%1").arg(index + 1),
            QStringLiteral("Input %1").arg(index + 1),
            frame));
    }

    auto* tabs = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 3);
    QCOMPARE(tabs->tabText(0), QStringLiteral("Input 1"));
    QCOMPARE(tabs->tabText(2), QStringLiteral("Input 3"));

    auto* pointerStatus = engine.findChild<QLabel*>(QStringLiteral("EngineStatusPointer"));
    QVERIFY(pointerStatus);
    engine.resize(700, 600);
    engine.show();
    QTest::qWait(50);
    const auto moveOverSource = [&engine, tabs](const QString& sourceId)
    {
        for (int index = 0; index < tabs->count(); ++index)
        {
            if (tabs->tabData(index).toString() == sourceId)
            {
                tabs->setCurrentIndex(index);
                QCoreApplication::processEvents();
                break;
            }
        }
        for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
        {
            if (page->property("graphicsSourceId").toString() == sourceId)
            {
                auto* imageView = page->findChild<QGraphicsView*>();
                QVERIFY(imageView);
                QTest::mouseMove(imageView->viewport(), QPoint(1, 1));
                QTest::mouseMove(imageView->viewport(), imageView->viewport()->rect().center());
                QTest::qWait(120);
                QCoreApplication::processEvents();
                return;
            }
        }
        QFAIL("Named preview source page was not found");
    };
    moveOverSource(QStringLiteral("input-2"));
    const QString input2Hover = pointerStatus->text();
    QVERIFY2(!input2Hover.isEmpty(), "Tab hover must report the second source");
    moveOverSource(QStringLiteral("input-3"));
    QVERIFY2(!pointerStatus->text().isEmpty(), "Tab hover must report the third source");
    QVERIFY(pointerStatus->text() != input2Hover);
    QVERIFY2(pointerStatus->isVisible(), "Tab hover must remain visible at the default session width");

    auto* gridAction = engine.findChild<QAction*>(QStringLiteral("GraphicsSourceGridAction"));
    auto* toolBar = engine.findChild<QToolBar*>();
    QVERIFY(gridAction);
    QVERIFY(toolBar);
    QVERIFY(!gridAction->isChecked());
    gridAction->setChecked(true);
    QVERIFY(gridAction->isChecked());
    const QList<QAction*> actionsBeforeTabChange = toolBar->actions();
    tabs->setCurrentIndex(2);
    QCOMPARE(toolBar->actions(), actionsBeforeTabChange);
}

void GraphicsEngineFrameRoutingTests::validatesExplicitSourceRegistry()
{
    GraphicsEngine engine;
    QVERIFY(!engine.setSources({}));
    QVERIFY(!engine.setSources({{0U, "same", "A"}, {1U, "same", "B"}}));
    QVERIFY(!engine.setSources({{0U, "a", "A"}, {0U, "b", "B"}}));
    QVERIFY(!engine.setSources({{0U, "", "Empty"}}));
    QVERIFY(engine.setSources({{0U, "dma.0", "DMA 0"}}));

    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    GraphicsPresentationFrame unknown;
    unknown.payload.addImage("image", graphicsImageFromQImage(image), "Image");
    unknown.sourceId = "dma.1";
    QVERIFY(!engine.submitPresentation(std::move(unknown), GraphicsPresentationPolicy::LatestOnly));
}

void GraphicsEngineFrameRoutingTests::coalescesLatestFramesPerSource()
{
    GraphicsEngine engine;
    engine.resize(640, 480);
    engine.show();
    QVERIFY(engine.setSources({{0U, "dma.0", "DMA 0"}, {1U, "dma.1", "DMA 1"}}));
    const auto submit = [&engine](const char* sourceId, const std::uint64_t sequence)
    {
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(sequence % 2U == 0U ? Qt::red : Qt::blue);
        GraphicsPresentationFrame presentation;
        presentation.payload.addImage("image", graphicsImageFromQImage(image), "Image");
        presentation.payload.metadata.frameIndex = sequence;
        presentation.sourceId = sourceId;
        return engine.submitPresentation(std::move(presentation), GraphicsPresentationPolicy::LatestOnly);
    };

    QVERIFY(submit("dma.0", 1U));
    QVERIFY(submit("dma.1", 2U));
    QVERIFY(submit("dma.0", 3U));
    QTRY_COMPARE(engine.m_sourceFrames.size(), 2);
    QCOMPARE(engine.sourceFrameSnapshot(QStringLiteral("dma.0"))->metadata.frameIndex, 3U);
    QCOMPARE(engine.sourceFrameSnapshot(QStringLiteral("dma.1"))->metadata.frameIndex, 2U);
    QCOMPARE(engine.presentationStats().coalesced, 1U);
}

void GraphicsEngineFrameRoutingTests::analyzesRangeFrameFromSurfaceDisplay()
{
    GraphicsEngine engine;
    GraphicsFrame frame;
    frame.addRange("range", makeRange(), "Range");
    engine.setFrame(std::move(frame));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);

    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    engine.showAnalysisFromRequest(request);

    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    const AnalysisResultPtr result = engine.m_analysisResultStore.results().front();
    QVERIFY(result != nullptr);
    QCOMPARE(result->state, AnalysisResultState::Ready);
    QCOMPARE(result->source.kind, AnalysisSourceKind::RangeFrame);
    QCOMPARE(result->errorCode, AnalysisErrorCode::None);
}

void GraphicsEngineFrameRoutingTests::analyzesRangeFrameFromPointCloudDisplay()
{
    GraphicsEngine engine;
    GraphicsFrame frame;
    frame.addRange("range", makeRange(), "Range");
    engine.setFrame(std::move(frame));
    engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);

    AnalysisRequest request;
    request.mode = AnalysisMode::Measure;
    request.region.shape = AnalysisRegionShape::Rectangle;
    engine.showAnalysisFromRequest(request);

    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    const AnalysisResultPtr result = engine.m_analysisResultStore.results().front();
    QVERIFY(result != nullptr);
    QCOMPARE(result->state, AnalysisResultState::Ready);
    QCOMPARE(result->source.kind, AnalysisSourceKind::RangeFrame);
}

// GE-39/D4: the derived cloud is built off the GUI thread, the previous cloud
// stays visible meanwhile, and a superseded build is never shown.
void GraphicsEngineFrameRoutingTests::derivedPointCloudBuildsOffGuiThread()
{
    GraphicsEngine engine;
    engine.resize(640, 480);
    engine.show();
    engine.setFrame(rangeFrameWith(makeRangeGrid(64, 48, 0.0F)));
    QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::PointCloud3D, true));
    QVERIFY(engine.pointCloudBuildInFlight());
    QTRY_VERIFY(!engine.pointCloudBuildInFlight());
    const RangeFrame* const first = &engine.currentFrame().ranges.front().payload;
    QCOMPARE(engine.m_displayedPointCloudSource.get(), first);

    // Large frames keep the next build running while a newer frame arrives.
    engine.setFrame(rangeFrameWith(makeRangeGrid(2000, 1500, 10.0F)));
    const RangeFrame* const superseded = &engine.currentFrame().ranges.front().payload;
    QCOMPARE(engine.m_displayedPointCloudSource.get(), first);
    QVERIFY(engine.m_pointCloudBuildRunning);
    engine.setFrame(rangeFrameWith(makeRangeGrid(2000, 1500, 20.0F)));
    const RangeFrame* const latest = &engine.currentFrame().ranges.front().payload;
    QVERIFY(engine.m_pendingPointCloudBuild.has_value());
    QCOMPARE(engine.m_displayedPointCloudSource.get(), first);

    QElapsedTimer timeout;
    timeout.start();
    while (engine.pointCloudBuildInFlight() && timeout.elapsed() < 10000)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QVERIFY(engine.m_displayedPointCloudSource.get() != superseded);
    }
    QVERIFY(!engine.pointCloudBuildInFlight());
    QCOMPARE(engine.m_displayedPointCloudSource.get(), latest);
    QCOMPARE(engine.statusSummaryText(), QStringLiteral("3000000 pts"));
}

// GE-46: a range-derived cloud uses the range resource's view hint.
void GraphicsEngineFrameRoutingTests::derivedPointCloudUsesRangeViewHint()
{
    GraphicsEngine engine;
    InitialView3D view;
    view.parallelProjection = true;
    view.lookDirection = {0.0, -1.0, 0.0};
    GraphicsFrame frame;
    frame.addRange("range", makeRangeGrid(8, 8, 0.0F), "Range");
    frame.ranges.front().initialView = view;
    engine.setFrame(std::move(frame));
    QCOMPARE(engine.m_pointCloudInitialView, std::optional<InitialView3D>(view));
}

// GE-39/D4: a Strict producer returns only after its derived cloud is shown.
void GraphicsEngineFrameRoutingTests::strictPresentationWaitsForDerivedPointCloud()
{
    GraphicsEngine engine;
    engine.resize(640, 480);
    engine.show();
    engine.setFrame(rangeFrameWith(makeRangeGrid(64, 48, 0.0F)));
    QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::PointCloud3D, true));
    QTRY_VERIFY(!engine.pointCloudBuildInFlight());

    std::atomic<bool> done{false};
    std::atomic<bool> presented{false};
    std::thread producer([&engine, &done, &presented]()
    {
        GraphicsPresentationFrame frame;
        frame.payload = rangeFrameWith(makeRangeGrid(2000, 1500, 5.0F));
        presented = engine.submitPresentation(std::move(frame), GraphicsPresentationPolicy::Strict);
        done = true;
    });
    QElapsedTimer timeout;
    timeout.start();
    while (!done.load() && timeout.elapsed() < 10000)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    producer.join();
    QVERIFY(done.load());
    QVERIFY(presented.load());
    // The producer was released only after this frame's derived cloud was applied.
    QCOMPARE(engine.m_displayedPointCloudSource.get(), &engine.currentFrame().ranges.front().payload);
    QVERIFY(!engine.pointCloudBuildInFlight());
}

// GE-39/D4: clearing or destroying the engine with a build in flight is safe
// and never shows the stale result.
void GraphicsEngineFrameRoutingTests::derivedPointCloudBuildSurvivesClearAndDestruction()
{
    {
        GraphicsEngine engine;
        engine.setFrame(rangeFrameWith(makeRangeGrid(2000, 1500, 0.0F)));
        QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::PointCloud3D, true));
        QVERIFY(engine.pointCloudBuildInFlight());
        engine.clearData();
        QTRY_VERIFY(!engine.pointCloudBuildInFlight());
        QVERIFY(engine.m_displayedPointCloudSource == nullptr);
        QCOMPARE(engine.m_longTaskDepth, 0);
    }
    {
        GraphicsEngine engine;
        engine.setFrame(rangeFrameWith(makeRangeGrid(2000, 1500, 0.0F)));
        QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::PointCloud3D, true));
        QVERIFY(engine.pointCloudBuildInFlight());
    } // Destroyed while the worker still builds.
}

void GraphicsEngineFrameRoutingTests::rejectsStandaloneMeshAnalysis()
{
    GraphicsEngine engine;
    GraphicsFrame frame;
    frame.addSurface("surface", makeSurface(), "Surface");
    engine.setFrame(std::move(frame));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);

    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    engine.showAnalysisFromRequest(request);

    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    const AnalysisResultPtr result = engine.m_analysisResultStore.results().front();
    QVERIFY(result != nullptr);
    QCOMPARE(result->state, AnalysisResultState::Error);
    QCOMPARE(result->errorCode, AnalysisErrorCode::UnsupportedSource);
}

QTEST_MAIN(GraphicsEngineFrameRoutingTests)

#include "GraphicsEngineFrameRoutingTests.moc"

void GraphicsEngineFrameRoutingTests::nativeFloatStackKeepsIndependentPagesAndSourceValues()
{
    GraphicsFrame frame;
    const QString file=qEnvironmentVariable("GRAPHICSENGINE_TEST_TIFF");
    if(!file.isEmpty()) {
        const auto loaded=GraphicsInputFileLoader::loadFrame(file);
        QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic)); frame=loaded.frame;
    } else {
        for(int index=0;index<2;++index) {
            auto values=std::make_shared<std::vector<float>>(std::initializer_list<float>{-10.0F,0.0F,10.0F,std::numeric_limits<float>::quiet_NaN()});
            GraphicsImage image; image.storage={values,reinterpret_cast<const std::uint8_t*>(values->data())};
            image.size=16; image.width=4;image.height=1;image.stride=16;image.bitsPerPixel=32;image.pixelFormat=GraphicsImagePixelFormat::Mono32Float;
            frame.addImage("image."+std::to_string(index),image,"Image "+std::to_string(index+1),"stack");
        }
    }
    QCOMPARE(frame.images.size(),std::size_t(2)); QVERIFY(frame.ranges.empty());
    GraphicsEngine engine; engine.resize(900,700); engine.show(); engine.setFrame(frame);
    const auto retained=engine.currentFrameSnapshot();
    QCOMPARE(engine.viewState().pages.size(),std::size_t(2));
    QCOMPARE(engine.viewState().sourceLayout,GraphicsSourceLayout::Tabs);
    const auto originalValue=graphicsImageScalarAt(frame.images[0].payload,0,0);
    auto options=engine.viewState().displayOptions; options.imageScalarAutoRange=false;
    options.imageScalarMinimum=-200;options.imageScalarMaximum=500;engine.setDisplayOptions(options);
    QVERIFY(engine.setActive2DSource("image.1"));
    QCOMPARE(engine.viewState().active2DSourceId,QString("image.1"));
    QVERIFY(!engine.viewState().displayOptions.imageScalarAutoRange);
    QCOMPARE(engine.currentFrameSnapshot().get(),retained.get());
    options.imageScalarAutoRange=true; engine.setDisplayOptions(options);
    const QString output=qEnvironmentVariable("GRAPHICSENGINE_TEST_CAPTURE_PREFIX");
    for(int index=0;index<2;++index) {
        QVERIFY(engine.setActive2DSource("image."+QString::number(index)));
        QVERIFY(engine.set2DFit(true)); QTest::qWait(50);
        if(!output.isEmpty()) QVERIFY(engine.grab().save(output+QString::number(index+1)+".png"));
    }
    if(std::isfinite(originalValue)) QCOMPARE(graphicsImageScalarAt(engine.currentFrameSnapshot()->images[0].payload,0,0),originalValue);
    else QVERIFY(!std::isfinite(graphicsImageScalarAt(engine.currentFrameSnapshot()->images[0].payload,0,0)));
    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
    QCOMPARE(engine.viewState().sourceLayout,GraphicsSourceLayout::Grid);
    QCOMPARE(engine.currentFrameSnapshot().get(),retained.get());
}
