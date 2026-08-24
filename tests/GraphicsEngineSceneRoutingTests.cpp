#include "engine/GraphicsEngine.h"
#include "engine/chrome/GraphicsEngineChrome.h"

#include <QAction>
#include <QFile>
#include <QLabel>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QWidget>
#include <QtTest/QtTest>

#include <cstdint>
#include <limits>
#include <memory>

namespace
{
RangeFrame makeRangeFrame()
{
    RangeFrame frame;
    frame.width = 2;
    frame.height = 2;
    frame.zValues = {1.0F, 2.0F, 3.0F, 4.0F};
    return frame;
}

RangeFrame makeRange2DOnlyFrame()
{
    RangeFrame frame = makeRangeFrame();
    frame.xScale = std::numeric_limits<double>::quiet_NaN();
    return frame;
}

RangeFrame makeWideRange2DOnlyFrame()
{
    RangeFrame frame;
    frame.width = 3;
    frame.height = 1;
    frame.zValues = {5.0F, 6.0F, 7.0F};
    frame.xScale = std::numeric_limits<double>::quiet_NaN();
    return frame;
}

SurfaceMeshData makeSurfaceMesh()
{
    SurfaceMeshData mesh;
    mesh.xyz = {0.0F, 0.0F, 0.0F,
                1.0F, 0.0F, 0.0F,
                0.0F, 1.0F, 0.0F};
    mesh.triangles = {0U, 1U, 2U};
    return mesh;
}

PointCloudData makePointCloud()
{
    PointCloudData cloud;
    cloud.xyz = {0.0F, 0.0F, 0.0F,
                 1.0F, 0.0F, 0.0F,
                 0.0F, 1.0F, 0.0F};
    return cloud;
}

QImage makeColorImage()
{
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    return image;
}

GraphicsImage makeMono16Image()
{
    constexpr std::size_t kSize = 2U;
    GraphicsImage image;
    image.storage = std::shared_ptr<const std::uint8_t>(
        new std::uint8_t[kSize](),
        std::default_delete<std::uint8_t[]>());
    image.size = kSize;
    image.width = 1;
    image.height = 1;
    image.stride = 2;
    image.bitsPerPixel = 16;
    image.pixelFormat = GraphicsImagePixelFormat::Mono16;
    return image;
}

QAction* findSaveAction(GraphicsEngine& engine)
{
    for (QAction* action : engine.findChildren<QAction*>())
    {
        if (action->text() == QStringLiteral("Save"))
        {
            return action;
        }
    }
    return nullptr;
}
}

class GraphicsEngineSceneRoutingTests final : public QObject
{
    Q_OBJECT

private slots:
    void nativeTileStatusPropertyTracksChromeState()
    {
        QWidget host;
        GraphicsEngineChrome chrome(&host);
        auto* summary = chrome.statusBar()->findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);

        chrome.setNativeTileDisplayed(true);
        QCOMPARE(summary->property("performancePath").toString(), QStringLiteral("native-tile"));

        chrome.setNativeTileDisplayed(false);
        QVERIFY(!summary->property("performancePath").isValid());
    }

    void colorImageRemainsInitialImageViewWhenRangeArrives()
    {
        GraphicsEngine engine;
        GraphicsScene3D scene;
        scene.colorImage = makeColorImage();
        scene.rangeFrame = makeRangeFrame();

        engine.setScene3D(std::move(scene));

        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
        const auto* summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QTRY_COMPARE(summary->text(), QStringLiteral("2x2"));
    }

    void explicitRangeViewRemainsAvailable()
    {
        GraphicsEngine engine;
        GraphicsScene3D scene;
        scene.colorImage = makeColorImage();
        scene.rangeFrame = makeRangeFrame();
        engine.setScene3D(std::move(scene));

        engine.setDisplayMode(GraphicsDisplayMode::Range2D);

        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
        const auto* summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QCOMPARE(summary->text(), QStringLiteral("2x2"));
    }

    void surfaceSummaryContainsOnlyResolution()
    {
        GraphicsEngine engine;
        engine.setRangeFrame(makeRangeFrame());
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);

        const auto* summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QTRY_COMPARE(summary->text(), QStringLiteral("2x2"));
    }

    void pointCloudSummaryContainsOnlyPointCount()
    {
        GraphicsEngine engine;
        engine.setPointCloud(makePointCloud());

        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        const auto* summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QTRY_COMPARE(summary->text(), QStringLiteral("3 pts"));
    }

    void settingsPanelFollowsActiveDisplayMode()
    {
        GraphicsEngine engine;
        GraphicsScene3D scene;
        scene.colorImage = makeColorImage();
        scene.rangeFrame = makeRangeFrame();
        engine.setScene3D(std::move(scene));
        engine.setDisplayMode(GraphicsDisplayMode::Range2D);

        auto* tabs = engine.findChild<QTabWidget*>(QStringLiteral("GraphicsSettingsPanelTabs"));
        QVERIFY(tabs != nullptr);
        tabs->setCurrentIndex(2);

        QAction* settingsAction = nullptr;
        for (auto* action : engine.findChildren<QAction*>())
        {
            if (action->text() == QStringLiteral("Settings"))
            {
                settingsAction = action;
                break;
            }
        }
        QVERIFY(settingsAction != nullptr);
        settingsAction->trigger();
        auto* settingsPanel = engine.findChild<QWidget*>(QStringLiteral("GraphicsSettingsPanel"));
        QVERIFY(settingsPanel != nullptr);
        QVERIFY(!settingsPanel->isHidden());
        QCOMPARE(tabs->currentIndex(), 0);

        tabs->setCurrentIndex(2);
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);
        QCOMPARE(tabs->currentIndex(), 0);
    }

    void saveActionFollowsImageSetters()
    {
        GraphicsEngine engine;
        QAction* saveAction = findSaveAction(engine);
        QVERIFY(saveAction != nullptr);
        QVERIFY(!saveAction->isEnabled());

        engine.setImage(makeColorImage());
        QVERIFY(saveAction->isEnabled());

        engine.setImage(QImage());
        QVERIFY(!saveAction->isEnabled());

        engine.setImage(makeMono16Image());
        QVERIFY(saveAction->isEnabled());

        engine.setImage(GraphicsEngine::Image());
        QVERIFY(!saveAction->isEnabled());
    }

    void pointCloudPreferenceSurvivesSurfaceMeshSnapshot()
    {
        GraphicsEngine engine;

        GraphicsScene3D rangeScene;
        rangeScene.rangeFrame = makeRangeFrame();
        engine.setScene3D(std::move(rangeScene));
        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);

        GraphicsScene3D range2DScene;
        range2DScene.rangeFrame = makeRange2DOnlyFrame();
        engine.setScene3D(std::move(range2DScene));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);

        GraphicsScene3D meshScene;
        meshScene.surfaceMesh = makeSurfaceMesh();
        engine.setScene3D(std::move(meshScene));

        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    }

    void snapshotClearsResourceOmittedByNewFrame()
    {
        GraphicsEngine engine;
        GraphicsScene3D initial;
        initial.content = GraphicsScene3DContent::ColorImage | GraphicsScene3DContent::RangeFrame;
        initial.colorImage = makeColorImage();
        initial.rangeFrame = makeRangeFrame();
        engine.setScene3D(std::move(initial));

        GraphicsScene3D nextFrame;
        nextFrame.content = GraphicsScene3DContent::RangeFrame;
        nextFrame.rangeFrame = makeRange2DOnlyFrame();
        engine.setScene3D(std::move(nextFrame));

        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    }

    void patchKeepsResourceOutsideSetAndClearMasks()
    {
        GraphicsEngine engine;
        GraphicsScene3D initial;
        initial.content = GraphicsScene3DContent::ColorImage | GraphicsScene3DContent::RangeFrame;
        initial.colorImage = makeColorImage();
        initial.rangeFrame = makeRange2DOnlyFrame();
        engine.setScene3D(std::move(initial));

        GraphicsScene3D patch;
        patch.updateMode = GraphicsScene3DUpdateMode::Patch;
        patch.content = GraphicsScene3DContent::RangeFrame;
        patch.rangeFrame = makeRangeFrame();
        engine.setScene3D(std::move(patch));

        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    }

    void patchClearExplicitlyRemovesResource()
    {
        GraphicsEngine engine;
        GraphicsScene3D initial;
        initial.content = GraphicsScene3DContent::ColorImage | GraphicsScene3DContent::RangeFrame;
        initial.colorImage = makeColorImage();
        initial.rangeFrame = makeRange2DOnlyFrame();
        engine.setScene3D(std::move(initial));

        GraphicsScene3D patch;
        patch.updateMode = GraphicsScene3DUpdateMode::Patch;
        patch.clearContent = GraphicsScene3DContent::ColorImage;
        patch.colorImage = makeColorImage();
        engine.setScene3D(std::move(patch));

        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    }

    void mixedPatchSetsKeepsAndClearsResources()
    {
        GraphicsEngine engine;
        GraphicsScene3D initial;
        initial.content = GraphicsScene3DContent::ColorImage | GraphicsScene3DContent::PointCloud;
        initial.colorImage = makeColorImage();
        initial.pointCloud = makePointCloud();
        engine.setScene3D(std::move(initial));

        // A scene that provides only a point cloud starts in the 3D mode so
        // the payload is immediately visible. The retained color image can
        // still be selected explicitly before the mixed patch is applied.
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);

        GraphicsScene3D patch;
        patch.updateMode = GraphicsScene3DUpdateMode::Patch;
        patch.content = GraphicsScene3DContent::RangeFrame;
        patch.clearContent = GraphicsScene3DContent::PointCloud;
        patch.rangeFrame = makeWideRange2DOnlyFrame();
        engine.setScene3D(std::move(patch));

        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
        engine.setDisplayMode(GraphicsDisplayMode::Range2D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
        const auto* const summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QTRY_COMPARE(summary->text(), QStringLiteral("3x1"));

        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    }

    void stalePatchIdentityIsIgnored()
    {
        GraphicsEngine engine;
        GraphicsScene3D initial;
        initial.content = GraphicsScene3DContent::ColorImage | GraphicsScene3DContent::RangeFrame;
        initial.colorImage = makeColorImage();
        initial.rangeFrame = makeRangeFrame();
        initial.meta.sourceName = "Camera";
        initial.meta.cohortId = "capture";
        initial.meta.frameId = "frame-10";
        initial.meta.frameIndex = 10;
        engine.setScene3D(std::move(initial));

        RangeFrame staleFrame;
        staleFrame.width = 3;
        staleFrame.height = 1;
        staleFrame.zValues = {5.0F, 6.0F, 7.0F};
        GraphicsScene3D stalePatch;
        stalePatch.updateMode = GraphicsScene3DUpdateMode::Patch;
        stalePatch.content = GraphicsScene3DContent::RangeFrame;
        stalePatch.rangeFrame = staleFrame;
        stalePatch.meta.sourceName = "Camera";
        stalePatch.meta.cohortId = "capture";
        stalePatch.meta.frameId = "frame-10";
        stalePatch.meta.frameIndex = 9;
        engine.setScene3D(std::move(stalePatch));

        engine.setDisplayMode(GraphicsDisplayMode::Range2D);
        const auto* summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QCOMPARE(summary->text(), QStringLiteral("2x2"));
    }

    void geometryLoadCancellationCompletesItsOwnOperationOnce()
    {
        QTemporaryDir temporaryDir;
        QVERIFY(temporaryDir.isValid());

        const QString path = temporaryDir.filePath(QStringLiteral("cancelled.ply"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("not a valid ply") > 0);
        file.close();

        GraphicsEngine engine;
        QSignalSpy started(&engine, &GraphicsEngine::longTaskStarted);
        QSignalSpy finished(&engine, &GraphicsEngine::longTaskFinished);

        engine.loadFile(path);
        QTRY_COMPARE(started.count(), 1);

        engine.clearData();
        QTRY_COMPARE(finished.count(), 1);
        QTest::qWait(100);
        QCOMPARE(finished.count(), 1);
    }

    void geometryLoadFailureCompletesItsOwnOperationOnce()
    {
        QTemporaryDir temporaryDir;
        QVERIFY(temporaryDir.isValid());

        const QString path = temporaryDir.filePath(QStringLiteral("failed.ply"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("not a valid ply") > 0);
        file.close();

        GraphicsEngine engine;
        QSignalSpy started(&engine, &GraphicsEngine::longTaskStarted);
        QSignalSpy finished(&engine, &GraphicsEngine::longTaskFinished);

        engine.loadFile(path);
        QTRY_COMPARE(started.count(), 1);
        QTRY_COMPARE(finished.count(), 1);
        QTest::qWait(100);
        QCOMPARE(finished.count(), 1);
    }

    void geometryLoadSuccessCompletesBeforeRenderSignal()
    {
        QTemporaryDir temporaryDir;
        QVERIFY(temporaryDir.isValid());

        const QString path = temporaryDir.filePath(QStringLiteral("triangle.ply"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray ply =
            "ply\n"
            "format ascii 1.0\n"
            "element vertex 3\n"
            "property float x\n"
            "property float y\n"
            "property float z\n"
            "element face 1\n"
            "property list uchar int vertex_indices\n"
            "end_header\n"
            "0 0 0\n"
            "1 0 0\n"
            "0 1 0\n"
            "3 0 1 2\n";
        QVERIFY(file.write(ply) == ply.size());
        file.close();

        GraphicsEngine engine;
        QSignalSpy started(&engine, &GraphicsEngine::longTaskStarted);
        QSignalSpy finished(&engine, &GraphicsEngine::longTaskFinished);

        engine.loadFile(path);
        QTRY_COMPARE(started.count(), 1);
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
        QTest::qWait(100);
        QCOMPARE(finished.count(), 1);
    }
};

QTEST_MAIN(GraphicsEngineSceneRoutingTests)

#include "GraphicsEngineSceneRoutingTests.moc"
