#include "engine/GraphicsEngine.h"
#include "engine/GraphicsImageQtAdapter.h"
#include <QGraphicsView>
#include <QImage>
#include <QLabel>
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
    if (hasComponent(mask, 1)) frame.setImage(graphicsImageFromQImage(source));
    if (hasComponent(mask, 2)) frame.setRange(makeRange());
    if (hasComponent(mask, 4)) frame.setPointCloud(makeCloud());
    if (hasComponent(mask, 8)) frame.setSurface(makeSurface());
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
    void fallbackUsesFirstAvailableComponent();
    void selectsFirstAvailableModeForAllCombinations_data();
    void selectsFirstAvailableModeForAllCombinations();
    void buildsThreeIndependentPreviewSources();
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
    frame.setImage(graphicsImageFromQImage(image));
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
}

void GraphicsEngineFrameRoutingTests::selectsImageModeForImageOnlyFrame()
{
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);
    GraphicsFrame frame;
    frame.setImage(graphicsImageFromQImage(source));

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasImage());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
}

void GraphicsEngineFrameRoutingTests::acceptsCompleteGraphicsFrame()
{
    GraphicsEngine engine;
    GraphicsFrame frame;
    frame.setRange(makeRange());
    frame.metadata.sourceName = "test";
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasRangeFrame());
    QCOMPARE(engine.currentFrame().metadata.sourceName, std::string("test"));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
}

void GraphicsEngineFrameRoutingTests::selectsPointCloudModeForPointCloudOnlyFrame()
{
    GraphicsFrame frame;
    frame.setPointCloud(makeCloud());

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasPointCloud());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
}

void GraphicsEngineFrameRoutingTests::selectsSurfaceModeForSurfaceOnlyFrame()
{
    GraphicsFrame frame;
    frame.setSurface(makeSurface());

    GraphicsEngine engine;
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasSurfaceMesh());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
}

void GraphicsEngineFrameRoutingTests::frameReplacementClearsMissingPayloads()
{
    GraphicsEngine engine;
    GraphicsFrame first;
    first.setRange(makeRange()).setPointCloud(makeCloud()).setSurface(makeSurface());
    engine.setFrame(std::move(first));
    QVERIFY(engine.currentFrame().hasPointCloud());
    QVERIFY(engine.currentFrame().hasSurfaceMesh());

    GraphicsFrame replacement;
    replacement.setRange(makeRange());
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
    frame.setImage(graphicsImageFromQImage(source))
        .setRange(makeRange())
        .setPointCloud(makeCloud())
        .setSurface(makeSurface());
    engine.setFrame(std::move(frame));

    QVERIFY(engine.currentFrame().hasImage());
    QVERIFY(engine.currentFrame().hasRangeFrame());
    QVERIFY(engine.currentFrame().hasPointCloud());
    QVERIFY(engine.currentFrame().hasSurfaceMesh());
}

void GraphicsEngineFrameRoutingTests::fallbackUsesFirstAvailableComponent()
{
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);
    GraphicsFrame complete;
    complete.setImage(graphicsImageFromQImage(source))
        .setRange(makeRange())
        .setPointCloud(makeCloud())
        .setSurface(makeSurface());

    GraphicsEngine engine;
    engine.setFrame(std::move(complete));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);

    GraphicsFrame replacement;
    replacement.setImage(graphicsImageFromQImage(source));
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
    for (int index = 0; index < 3; ++index)
    {
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(QColor::fromHsv(index * 80, 255, 255));
        GraphicsFrame frame;
        frame.setImage(graphicsImageFromQImage(image));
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
    const auto moveOverSource = [&engine](const QString& sourceId)
    {
        for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
        {
            if (page->property("graphicsSourceId").toString() == sourceId)
            {
                auto* imageView = page->findChild<QGraphicsView*>();
                QVERIFY(imageView);
                QTest::mouseMove(imageView->viewport(), imageView->viewport()->rect().center());
                QCoreApplication::processEvents();
                return;
            }
        }
        QFAIL("Named preview source page was not found");
    };
    moveOverSource(QStringLiteral("input-2"));
    const QString input2Hover = pointerStatus->text();
    QVERIFY2(!input2Hover.isEmpty(), "Grid hover must report the second source");
    moveOverSource(QStringLiteral("input-3"));
    QVERIFY2(!pointerStatus->text().isEmpty(), "Grid hover must report the third source");
    QVERIFY(pointerStatus->text() != input2Hover);
    QVERIFY2(pointerStatus->isVisible(), "Grid hover must remain visible at the default session width");

    auto* gridAction = engine.findChild<QAction*>(QStringLiteral("GraphicsSourceGridAction"));
    auto* toolBar = engine.findChild<QToolBar*>();
    QVERIFY(gridAction);
    QVERIFY(toolBar);
    gridAction->setChecked(false);
    const QList<QAction*> actionsBeforeTabChange = toolBar->actions();
    tabs->setCurrentIndex(2);
    QCOMPARE(toolBar->actions(), actionsBeforeTabChange);
}

void GraphicsEngineFrameRoutingTests::analyzesRangeFrameFromSurfaceDisplay()
{
    GraphicsEngine engine;
    GraphicsFrame frame;
    frame.setRange(makeRange());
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
    frame.setRange(makeRange());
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
    frame.setSurface(makeSurface());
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
