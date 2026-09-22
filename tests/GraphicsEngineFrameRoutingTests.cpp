#include "engine/GraphicsEngine.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/backends/MultiSourceImageBackend.h"
#include <QGraphicsView>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QTabBar>
#include <QToolBar>
#include <QtTest/QtTest>

#include <string>
#include <utility>

namespace
{
RangeFrame makeRange()
{
    RangeFrame frame;
    frame.width = 2;
    frame.height = 2;
    frame.zValues = {1.0F, 2.0F, 3.0F, 4.0F};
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
    void validatesExplicitSourceRegistry();
    void coalescesLatestFramesPerSource();
    void waitsForFullInputFpsWindowAndRestartsAfterPause();
    void analyzesRangeFrameFromSurfaceDisplay();
    void analyzesRangeFrameFromPointCloudDisplay();
    void rejectsStandaloneMeshAnalysis();
};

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
    QVERIFY(!engine.m_sceneState.rangeFrame.has_value());

    QVERIFY(engine.setActiveFrameResource(QStringLiteral("range.b")));
    QVERIFY(!engine.m_sceneState.nativeImage.has_value());
    QVERIFY(engine.m_sceneState.rangeFrame.has_value());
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
    QVERIFY(!engine.enqueuePresentation(std::move(unknown)));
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
        return engine.enqueuePresentation(std::move(presentation));
    };

    QVERIFY(submit("dma.0", 1U));
    QVERIFY(submit("dma.1", 2U));
    QVERIFY(submit("dma.0", 3U));
    QTRY_COMPARE(engine.m_sourceFrames.size(), 2);
    QCOMPARE(engine.m_sourceFrames.value(QStringLiteral("dma.0")).metadata.frameIndex, 3U);
    QCOMPARE(engine.m_sourceFrames.value(QStringLiteral("dma.1")).metadata.frameIndex, 2U);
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
