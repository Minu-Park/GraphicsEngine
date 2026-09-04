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
}

class GraphicsEngineFrameRoutingTests final : public QObject
{
    Q_OBJECT

private slots:
    void acceptsCompleteGraphicsFrame();
    void frameReplacementClearsMissingPayloads();
    void preservesAllFrameAssets();
};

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

QTEST_MAIN(GraphicsEngineFrameRoutingTests)

#include "GraphicsEngineFrameRoutingTests.moc"
