#include "engine/GraphicsEngine.h"
#include "engine/GraphicsImageQtAdapter.h"

#include <QImage>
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
};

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

QTEST_MAIN(GraphicsEngineFrameRoutingTests)

#include "GraphicsEngineFrameRoutingTests.moc"
