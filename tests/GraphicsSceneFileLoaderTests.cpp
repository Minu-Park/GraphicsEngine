#include "engine/GraphicsImageQtAdapter.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/io/GraphicsSceneFileLoader.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <optional>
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

PointCloudData makePointCloud()
{
    PointCloudData cloud;
    cloud.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
    return cloud;
}

QImage makeImage()
{
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    return image;
}

bool hasComponent(const int mask, const int bit)
{
    return (mask & bit) != 0;
}

GraphicsDisplayMode displayModeForMask(const int mask)
{
    if (hasComponent(mask, 8))
    {
        return GraphicsDisplayMode::Surface3D;
    }
    if (hasComponent(mask, 4))
    {
        return GraphicsDisplayMode::PointCloud3D;
    }
    if (hasComponent(mask, 2))
    {
        return GraphicsDisplayMode::Range2D;
    }
    return GraphicsDisplayMode::Image2D;
}

SurfaceMeshData makeSurface()
{
    SurfaceMeshData mesh;
    mesh.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    mesh.triangles = {0U, 1U, 2U};
    return mesh;
}
}

class GraphicsSceneFileLoaderTests final : public QObject
{
    Q_OBJECT

private slots:
    void loadsPointOnlyObj();
    void loadsTrianglePly();
    void roundTripsGraphicsFrame();
    void roundTripsGraphicsFrameCombinations_data();
    void roundTripsGraphicsFrameCombinations();
    void derivesSelectedRangeGeometry();
    void rejectsUnsupportedFile();
};

void GraphicsSceneFileLoaderTests::loadsPointOnlyObj()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("points.obj"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(file.write("v 1 2 3\nv 4 5 6\n") > 0);
    file.close();

    const GraphicsFrameFileLoadResult result = GraphicsSceneFileLoader::load(path);
    QVERIFY(result.succeeded());
    QCOMPARE(result.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(result.frame.hasPointCloud());
    QCOMPARE(result.frame.pointCloud->xyz.size(), std::size_t(6));
}

void GraphicsSceneFileLoaderTests::loadsTrianglePly()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("triangle.ply"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    const QByteArray ply =
        "ply\nformat ascii 1.0\nelement vertex 3\n"
        "property float x\nproperty float y\nproperty float z\n"
        "element face 1\nproperty list uchar int vertex_indices\nend_header\n"
        "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n";
    QVERIFY(file.write(ply) == ply.size());
    file.close();

    const GraphicsFrameFileLoadResult result = GraphicsSceneFileLoader::load(path);
    QVERIFY(result.succeeded());
    QCOMPARE(result.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(result.frame.hasSurfaceMesh());
    QCOMPARE(result.frame.surfaceMesh->triangles.size(), std::size_t(3));
}

void GraphicsSceneFileLoaderTests::roundTripsGraphicsFrame()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrame frame;
    frame.setRange(makeRange()).setSurface(makeSurface());
    frame.metadata.sourceName = "test-source";
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    frame.setImage(graphicsImageFromQImage(image));

    const auto saved = GraphicsSceneFileIO::savePG3D(
        frame, image, directory.filePath(QStringLiteral("frame.pg3d")), GraphicsDisplayMode::Surface3D);
    QVERIFY(saved.success);

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath);
    QVERIFY(loaded.succeeded());
    QVERIFY(loaded.frame.hasImage());
    QVERIFY(loaded.frame.hasRangeFrame());
    QVERIFY(loaded.frame.hasSurfaceMesh());
    QCOMPARE(loaded.frame.metadata.sourceName, std::string("test-source"));
    QCOMPARE(loaded.suggestedDisplayMode, std::optional<GraphicsDisplayMode>(GraphicsDisplayMode::Surface3D));
}

void GraphicsSceneFileLoaderTests::roundTripsGraphicsFrameCombinations_data()
{
    QTest::addColumn<int>("componentMask");
    for (int mask = 1; mask <= 15; ++mask)
    {
        QTest::newRow(qPrintable(QStringLiteral("mask-%1").arg(mask))) << mask;
    }
}

void GraphicsSceneFileLoaderTests::roundTripsGraphicsFrameCombinations()
{
    QFETCH(int, componentMask);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsFrame frame;
    QImage image;
    if (hasComponent(componentMask, 1))
    {
        image = makeImage();
        frame.setImage(graphicsImageFromQImage(image));
    }
    if (hasComponent(componentMask, 2))
    {
        frame.setRange(makeRange());
    }
    if (hasComponent(componentMask, 4))
    {
        frame.setPointCloud(makePointCloud());
    }
    if (hasComponent(componentMask, 8))
    {
        frame.setSurface(makeSurface());
    }
    frame.metadata.sourceName = "combination";

    const QString path = directory.filePath(QStringLiteral("frame-%1.pg3d").arg(componentMask));
    const GraphicsDisplayMode mode = displayModeForMask(componentMask);
    const auto saved = GraphicsSceneFileIO::savePG3D(frame, image, path, mode);
    QVERIFY2(saved.success, qPrintable(saved.error));

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath);
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.suggestedDisplayMode, std::optional<GraphicsDisplayMode>(mode));
    QCOMPARE(loaded.frame.hasImage(), hasComponent(componentMask, 1));
    QCOMPARE(loaded.frame.hasRangeFrame(), hasComponent(componentMask, 2));
    QCOMPARE(loaded.frame.hasPointCloud(), hasComponent(componentMask, 4));
    QCOMPARE(loaded.frame.hasSurfaceMesh(), hasComponent(componentMask, 8));
    QCOMPARE(loaded.frame.metadata.sourceName, std::string("combination"));
}

void GraphicsSceneFileLoaderTests::derivesSelectedRangeGeometry()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrame frame;
    frame.setRange(makeRange());

    const auto pointCloudPath = directory.filePath(QStringLiteral("derived-cloud.pg3d"));
    const auto savedCloud = GraphicsSceneFileIO::savePG3D(
        frame, QImage(), pointCloudPath, GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(savedCloud.success, qPrintable(savedCloud.error));
    const auto loadedCloud = GraphicsSceneFileLoader::load(savedCloud.filePath);
    QVERIFY(loadedCloud.succeeded());
    QVERIFY(loadedCloud.frame.hasRangeFrame());
    QVERIFY(loadedCloud.frame.hasPointCloud());
    QVERIFY(!loadedCloud.frame.hasSurfaceMesh());

    const auto surfacePath = directory.filePath(QStringLiteral("derived-surface.pg3d"));
    const auto savedSurface = GraphicsSceneFileIO::savePG3D(
        frame, QImage(), surfacePath, GraphicsDisplayMode::Surface3D);
    QVERIFY2(savedSurface.success, qPrintable(savedSurface.error));
    const auto loadedSurface = GraphicsSceneFileLoader::load(savedSurface.filePath);
    QVERIFY(loadedSurface.succeeded());
    QVERIFY(loadedSurface.frame.hasRangeFrame());
    QVERIFY(loadedSurface.frame.hasSurfaceMesh());
    QVERIFY(!loadedSurface.frame.hasPointCloud());
}

void GraphicsSceneFileLoaderTests::rejectsUnsupportedFile()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("unknown.xyz"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("unknown");
    file.close();

    const GraphicsFrameFileLoadResult result = GraphicsSceneFileLoader::load(path);
    QVERIFY(!result.succeeded());
    QCOMPARE(result.error, GraphicsSceneFileError::UnsupportedExtension);
}

QTEST_MAIN(GraphicsSceneFileLoaderTests)

#include "GraphicsSceneFileLoaderTests.moc"
