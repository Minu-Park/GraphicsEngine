#include "engine/GraphicsEngine.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/io/GraphicsSceneFileIO.h"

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

void setFullRectangle(AnalysisRegion& region, const int width, const int height)
{
    region.shape = AnalysisRegionShape::Rectangle;
    region.center = QPointF((static_cast<double>(width) - 1.0) / 2.0,
                            (static_cast<double>(height) - 1.0) / 2.0);
    region.width = static_cast<double>(width);
    region.height = static_cast<double>(height);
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

        engine.setPointCloud(makePointCloud());
        QVERIFY(saveAction->isEnabled());

        engine.clearData();
        QVERIFY(!saveAction->isEnabled());

        engine.setRangeFrame(makeRangeFrame());
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QVERIFY(saveAction->isEnabled());
    }

    void loadsPG3DThroughEngine()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        GraphicsScene3D scene;
        scene.rangeFrame = makeRangeFrame();
        scene.colorImage = makeColorImage();
        scene.meta.savedDisplayMode = GraphicsDisplayMode::PointCloud3D;
        const QString path = directory.filePath(QStringLiteral("scene.pg3d"));
        const GraphicsSceneFileIO::SaveResult saved = GraphicsSceneFileIO::savePG3D(
            scene,
            *scene.colorImage,
            path);
        QVERIFY2(saved.success, qPrintable(saved.error));

        GraphicsEngine engine;
        QSignalSpy finished(&engine, &GraphicsEngine::longTaskFinished);
        engine.loadFile(saved.filePath);
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(engine.has2DData());
        QVERIFY(engine.has3DData());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        engine.setDisplayMode(GraphicsDisplayMode::Range2D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    }

    void loadsVtiThroughEngine()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        GraphicsScene3D scene;
        scene.rangeFrame = makeRangeFrame();
        const GraphicsSceneFileIO::SaveResult saved = GraphicsSceneFileIO::saveVti(
            scene, directory.filePath(QStringLiteral("range.vti")));
        QVERIFY2(saved.success, qPrintable(saved.error));

        GraphicsEngine engine;
        QSignalSpy finished(&engine, &GraphicsEngine::longTaskFinished);
        engine.loadFile(saved.filePath);
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(engine.has3DData());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
    }

    void snapshotsLoadedVtpAttributes()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        PointCloudData cloud;
        cloud.xyz = {4.0F, 5.0F, 6.0F, 7.0F, 8.0F, 9.0F};
        cloud.rgb = {10U, 20U, 30U, 40U, 50U, 60U};
        cloud.scalarFields.push_back({"confidence", {0.25F, 0.75F},
                                      {"confidence", "Confidence", "",
                                       MeasurementValueDomain::Native,
                                       MeasurementSampleKind::Point, 16U}});
        GraphicsScene3D cloudScene;
        cloudScene.pointCloud = cloud;
        const GraphicsSceneFileIO::SaveResult savedCloud = GraphicsSceneFileIO::saveVtp(
            cloudScene, directory.filePath(QStringLiteral("cloud.vtp")),
            GraphicsDisplayMode::PointCloud3D);
        QVERIFY2(savedCloud.success, qPrintable(savedCloud.error));

        GraphicsEngine engine;
        QSignalSpy finished(&engine, &GraphicsEngine::longTaskFinished);
        engine.loadFile(savedCloud.filePath);
        QTRY_COMPARE(finished.count(), 1);
        const GraphicsScene3D snapshot = engine.sceneSnapshotForSave();
        QVERIFY(snapshot.pointCloud.has_value());
        QCOMPARE(snapshot.pointCloud->xyz, cloud.xyz);
        QCOMPARE(snapshot.pointCloud->rgb, cloud.rgb);
        QCOMPARE(snapshot.pointCloud->scalarFields.size(), std::size_t(1));
        QCOMPARE(snapshot.pointCloud->scalarFields[0].values,
                 cloud.scalarFields[0].values);

        PointCloudData uncoloredCloud;
        uncoloredCloud.xyz = cloud.xyz;
        GraphicsScene3D uncoloredScene;
        uncoloredScene.pointCloud = uncoloredCloud;
        const GraphicsSceneFileIO::SaveResult savedUncolored = GraphicsSceneFileIO::saveVtp(
            uncoloredScene, directory.filePath(QStringLiteral("uncolored.vtp")),
            GraphicsDisplayMode::PointCloud3D);
        QVERIFY2(savedUncolored.success, qPrintable(savedUncolored.error));

        GraphicsEngine uncoloredEngine;
        QSignalSpy uncoloredFinished(&uncoloredEngine, &GraphicsEngine::longTaskFinished);
        uncoloredEngine.loadFile(savedUncolored.filePath);
        QTRY_COMPARE(uncoloredFinished.count(), 1);
        const GraphicsScene3D uncoloredSnapshot = uncoloredEngine.sceneSnapshotForSave();
        QVERIFY(uncoloredSnapshot.pointCloud.has_value());
        QVERIFY(uncoloredSnapshot.pointCloud->scalarFields.empty());

        SurfaceMeshData mesh;
        mesh.xyz = {0.0F, 0.0F, 1.0F, 1.0F, 0.0F, 2.0F, 0.0F, 1.0F, 3.0F};
        mesh.triangles = {0U, 1U, 2U};
        mesh.rgb = {255U, 0U, 0U, 0U, 255U, 0U, 0U, 0U, 255U};
        mesh.scalars = {1.0F, 2.0F, 3.0F};
        GraphicsScene3D meshScene;
        meshScene.surfaceMesh = mesh;
        const GraphicsSceneFileIO::SaveResult savedMesh = GraphicsSceneFileIO::saveVtp(
            meshScene, directory.filePath(QStringLiteral("mesh.vtp")),
            GraphicsDisplayMode::Surface3D);
        QVERIFY2(savedMesh.success, qPrintable(savedMesh.error));

        GraphicsEngine meshEngine;
        QSignalSpy meshFinished(&meshEngine, &GraphicsEngine::longTaskFinished);
        meshEngine.loadFile(savedMesh.filePath);
        QTRY_COMPARE(meshFinished.count(), 1);
        const GraphicsScene3D meshSnapshot = meshEngine.sceneSnapshotForSave();
        QVERIFY(meshSnapshot.surfaceMesh.has_value());
        QCOMPARE(meshSnapshot.surfaceMesh->xyz, mesh.xyz);
        QCOMPARE(meshSnapshot.surfaceMesh->triangles, mesh.triangles);
        QCOMPARE(meshSnapshot.surfaceMesh->rgb, mesh.rgb);
        QCOMPARE(meshSnapshot.surfaceMesh->scalars, mesh.scalars);
        QVERIFY(meshSnapshot.surfaceMesh->scalarFields.empty());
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

    void mixedSceneAnalysisUsesOnlyTheDisplayedPayload()
    {
        GraphicsEngine engine;
        GraphicsScene3D scene;
        scene.content = GraphicsScene3DContent::ColorImage | GraphicsScene3DContent::RangeFrame;
        scene.colorImage = makeColorImage();
        scene.rangeFrame = makeRangeFrame();
        engine.setScene3D(std::move(scene));

        AnalysisRequest imageRequest;
        imageRequest.mode = AnalysisMode::Measure;
        imageRequest.sourceKind = AnalysisSourceKind::Image;
        imageRequest.colorView.model = ColorLayerModel::RGB;
        imageRequest.colorView.mask = 0x07U;
        setFullRectangle(imageRequest.region, 2, 2);
        QTRY_VERIFY_WITH_TIMEOUT(engine.captureAnalysisSnapshot(imageRequest).has_value(), 1000);
        const std::optional<MeasurementSnapshot> imageSnapshot =
            engine.captureAnalysisSnapshot(imageRequest);
        QVERIFY(imageSnapshot.has_value());
        QCOMPARE(imageSnapshot->kind, AnalysisSourceKind::Image);
        QVERIFY(imageSnapshot->image.has_value());
        QVERIFY(!imageSnapshot->rangeFrame.has_value());
        AnalysisData imageData = engine.calculateAnalysisData(*imageSnapshot, imageRequest);
        QCOMPARE(imageData.statistics.size(), 3);
        QCOMPARE(imageData.statistics.front().field.id, std::string("image.r"));
        QCOMPARE(imageData.statistics.front().mean, 255.0);

        AnalysisRequest wrongRangeRequest = imageRequest;
        wrongRangeRequest.sourceKind = AnalysisSourceKind::RangeFrame;
        wrongRangeRequest.rangeChannel = RangeFrameChannel::Range;
        QVERIFY(!engine.captureAnalysisSnapshot(wrongRangeRequest).has_value());

        engine.setDisplayMode(GraphicsDisplayMode::Range2D);
        AnalysisRequest rangeRequest;
        rangeRequest.mode = AnalysisMode::Measure;
        rangeRequest.sourceKind = AnalysisSourceKind::RangeFrame;
        rangeRequest.rangeChannel = RangeFrameChannel::Range;
        setFullRectangle(rangeRequest.region, 2, 2);
        QTRY_VERIFY_WITH_TIMEOUT(engine.captureAnalysisSnapshot(rangeRequest).has_value(), 1000);
        const std::optional<MeasurementSnapshot> rangeSnapshot =
            engine.captureAnalysisSnapshot(rangeRequest);
        QVERIFY(rangeSnapshot.has_value());
        QCOMPARE(rangeSnapshot->kind, AnalysisSourceKind::RangeFrame);
        QCOMPARE(rangeSnapshot->rangeChannel,
                 std::optional<RangeFrameChannel>(RangeFrameChannel::Range));
        QVERIFY(rangeSnapshot->rangeFrame.has_value());
        QVERIFY(!rangeSnapshot->image.has_value());
        AnalysisData rangeData = engine.calculateAnalysisData(*rangeSnapshot, rangeRequest);
        QCOMPARE(rangeData.statistics.size(), 1);
        QCOMPARE(rangeData.statistics.front().field.id, std::string("range"));
        QCOMPARE(rangeData.statistics.front().mean, 2.5);

        AnalysisRequest wrongImageRequest = rangeRequest;
        wrongImageRequest.sourceKind = AnalysisSourceKind::Image;
        wrongImageRequest.rangeChannel.reset();
        QVERIFY(!engine.captureAnalysisSnapshot(wrongImageRequest).has_value());
    }

    void histogramRecalculationRejectsChangedFrameAndField()
    {
        GraphicsEngine engine;
        engine.setImage(makeColorImage());

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.sourceKind = AnalysisSourceKind::Image;
        request.colorView.model = ColorLayerModel::RGB;
        request.colorView.mask = 0x07U;
        setFullRectangle(request.region, 2, 2);
        QTRY_VERIFY_WITH_TIMEOUT(engine.captureAnalysisSnapshot(request).has_value(), 1000);
        engine.showAnalysisFromRequest(request);
        QCOMPARE(engine.m_analysisResultStore.size(), 1);
        const AnalysisResultPtr original = engine.m_analysisResultStore.results().front();
        QVERIFY(original != nullptr);
        QCOMPARE(original->state, AnalysisResultState::Ready);

        AnalysisRequest changedField = request;
        changedField.colorView.mask = 0x01U;
        engine.recalculateHistogramFromPlot(original->resultId, changedField);
        QCOMPARE(engine.m_analysisResultStore.size(), 2);
        const AnalysisResultPtr fieldError = engine.m_analysisResultStore.results().back();
        QCOMPARE(fieldError->state, AnalysisResultState::Error);
        QCOMPARE(fieldError->errorCode, AnalysisErrorCode::UnsupportedSource);
        QCOMPARE(fieldError->parentResultId, std::optional<QUuid>(original->resultId));
        QVERIFY(fieldError->diagnostic.contains(QStringLiteral("source field changed")));

        QImage nextImage = makeColorImage();
        nextImage.fill(Qt::green);
        engine.setImage(nextImage);
        engine.recalculateHistogramFromPlot(original->resultId, request);
        QCOMPARE(engine.m_analysisResultStore.size(), 3);
        const AnalysisResultPtr frameError = engine.m_analysisResultStore.results().back();
        QCOMPARE(frameError->state, AnalysisResultState::Error);
        QCOMPARE(frameError->errorCode, AnalysisErrorCode::UnsupportedSource);
        QCOMPARE(frameError->parentResultId, std::optional<QUuid>(original->resultId));
        QVERIFY(frameError->diagnostic.contains(QStringLiteral("source frame changed")));
    }

    void unsupportedShapeAndStandalone3dRequestsPublishTerminalErrors()
    {
        GraphicsEngine engine;
        engine.setImage(makeColorImage());

        AnalysisRequest polygonRequest;
        polygonRequest.mode = AnalysisMode::Measure;
        polygonRequest.sourceKind = AnalysisSourceKind::Image;
        polygonRequest.region.shape = AnalysisRegionShape::Polygon;
        QTRY_VERIFY_WITH_TIMEOUT(engine.captureAnalysisSnapshot(polygonRequest).has_value(), 1000);
        engine.showAnalysisFromRequest(polygonRequest);
        QCOMPARE(engine.m_analysisResultStore.size(), 1);
        const AnalysisResultPtr shapeError = engine.m_analysisResultStore.results().back();
        QCOMPARE(shapeError->state, AnalysisResultState::Error);
        QCOMPARE(shapeError->errorCode, AnalysisErrorCode::InvalidRequest);
        QVERIFY(shapeError->diagnostic.contains(QStringLiteral("Polygon")));

        GraphicsScene3D scene;
        scene.content = GraphicsScene3DContent::PointCloud;
        scene.pointCloud = makePointCloud();
        engine.setScene3D(std::move(scene));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);

        AnalysisRequest pointCloudRequest;
        pointCloudRequest.mode = AnalysisMode::Measure;
        pointCloudRequest.region.shape = AnalysisRegionShape::Rectangle;
        engine.showAnalysisFromRequest(pointCloudRequest);
        QCOMPARE(engine.m_analysisResultStore.size(), 2);
        const AnalysisResultPtr sourceError = engine.m_analysisResultStore.results().back();
        QCOMPARE(sourceError->state, AnalysisResultState::Error);
        QCOMPARE(sourceError->errorCode, AnalysisErrorCode::UnsupportedSource);
        QVERIFY(sourceError->diagnostic.contains(QStringLiteral("PointCloud")));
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
