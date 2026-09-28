#include "engine/GraphicsImageQtAdapter.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/thirdparty/GraphicsThirdPartyRangeCsvAdapter.h"

#include <QDataStream>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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
    void roundTripsNativeMono16Image();
    void keepsRangeWithoutDerivedGeometry();
    void rejectsOlderGraphicsFrameVersion();
    void rejectsPg3dExtension();
    void exportsSupportedDerivedFormats();
    void rejectsUnsupportedFile();
    void downsampledRangeCsvKeepsUniformGrid();
    void rejectsTruncatedGraphicsFrame();
};

// GE-36: every retained sample must sit on the uniform offset/scale grid.
void GraphicsSceneFileLoaderTests::downsampledRangeCsvKeepsUniformGrid()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("range.csv"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    QByteArray csv = "Part\nFrame\n7\nY\\X,0,1,2,3,4,5\n";
    for (int y = 0; y < 6; ++y)
    {
        csv += QByteArray::number(y);
        for (int x = 0; x < 6; ++x)
        {
            csv += ',' + QByteArray::number(y * 10 + x);
        }
        csv += '\n';
    }
    csv += "End\n";
    QVERIFY(file.write(csv) == csv.size());
    file.close();

    const std::optional<RangeFrame> frame = GraphicsThirdPartyRangeCsvAdapter::load(path, 16U);
    QVERIFY(frame.has_value());
    QCOMPARE(frame->xScale, 2.0);
    QCOMPARE(frame->yScale, 2.0);
    for (int row = 0; row < frame->height; ++row)
    {
        for (int column = 0; column < frame->width; ++column)
        {
            const double x = frame->xOffset + frame->xScale * column;
            const double y = frame->yOffset + frame->yScale * row;
            const std::size_t index = static_cast<std::size_t>(row * frame->width + column);
            QCOMPARE(static_cast<double>(frame->zValues[index]), y * 10.0 + x);
        }
    }
}

// GE-45: a truncated file fails cleanly instead of allocating from its counts.
void GraphicsSceneFileLoaderTests::rejectsTruncatedGraphicsFrame()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrame frame;
    frame.addRange("range", makeRange(), "Range");
    frame.addPointCloud("cloud", makePointCloud(), "Cloud");
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
        frame, directory.filePath(QStringLiteral("frame.gfd")));
    QVERIFY(saved.success);

    QFile file(saved.filePath);
    const qint64 fullSize = file.size();
    QVERIFY(fullSize > 16);
    for (const qint64 size : {fullSize - 1, fullSize / 2, qint64(16)})
    {
        QVERIFY(file.resize(size));
        const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath);
        QVERIFY2(!loaded.succeeded(), qPrintable(QStringLiteral("size %1").arg(size)));
    }
}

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
    QCOMPARE(result.frame.pointClouds.front().payload.xyz.size(), std::size_t(6));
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
    QCOMPARE(result.frame.surfaces.front().payload.triangles.size(), std::size_t(3));
}

void GraphicsSceneFileLoaderTests::roundTripsGraphicsFrame()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrame frame;
    frame.addRange("range.a", makeRange(), "Range A", "a")
        .addRange("range.b", makeRange(), "Range B", "b")
        .addSurface("surface.a", makeSurface(), "Surface A", "a");
    InitialView3D view;
    view.distanceScale = 2.5;
    frame.surfaces.front().initialView = view;
    frame.metadata.sourceName = "test-source";
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    frame.addImage("image.a", graphicsImageFromQImage(image), "Image A", "a");
    frame.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    frame.images.front().descriptor.registeredResourceId = "range.a";

    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
        frame, directory.filePath(QStringLiteral("frame.gfd")));
    QVERIFY(saved.success);

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath);
    QVERIFY(loaded.succeeded());
    QCOMPARE(loaded.kind, GraphicsSceneFileKind::GraphicsFrameFile);
    QVERIFY(loaded.frame.hasImage());
    QVERIFY(loaded.frame.hasRangeFrame());
    QVERIFY(loaded.frame.hasSurfaceMesh());
    QCOMPARE(loaded.frame.images.size(), std::size_t(1));
    QCOMPARE(loaded.frame.ranges.size(), std::size_t(2));
    QCOMPARE(loaded.frame.images.front().descriptor.id, std::string("image.a"));
    QCOMPARE(loaded.frame.images.front().descriptor.groupId, std::string("a"));
    QCOMPARE(loaded.frame.images.front().descriptor.registeredResourceId, std::string("range.a"));
    QCOMPARE(loaded.frame.images.front().descriptor.registration,
             GraphicsImageRegistration::RegisteredToRange);
    QCOMPARE(loaded.frame.ranges.back().descriptor.id, std::string("range.b"));
    QVERIFY(loaded.frame.surfaces.front().initialView.has_value());
    QCOMPARE(loaded.frame.surfaces.front().initialView->distanceScale, 2.5);
    QCOMPARE(loaded.frame.metadata.sourceName, std::string("test-source"));
    QVERIFY(!loaded.suggestedDisplayMode.has_value());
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
    if (hasComponent(componentMask, 1))
    {
        frame.addImage("image", graphicsImageFromQImage(makeImage()), "Image");
    }
    if (hasComponent(componentMask, 2))
    {
        frame.addRange("range", makeRange(), "Range");
    }
    if (hasComponent(componentMask, 4))
    {
        frame.addPointCloud("point-cloud", makePointCloud(), "Point Cloud");
    }
    if (hasComponent(componentMask, 8))
    {
        frame.addSurface("surface", makeSurface(), "Surface");
    }
    frame.metadata.sourceName = "combination";

    const QString path = directory.filePath(QStringLiteral("frame-%1.gfd").arg(componentMask));
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, path);
    QVERIFY2(saved.success, qPrintable(saved.error));

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath);
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QVERIFY(!loaded.suggestedDisplayMode.has_value());
    QCOMPARE(loaded.frame.hasImage(), hasComponent(componentMask, 1));
    QCOMPARE(loaded.frame.hasRangeFrame(), hasComponent(componentMask, 2));
    QCOMPARE(loaded.frame.hasPointCloud(), hasComponent(componentMask, 4));
    QCOMPARE(loaded.frame.hasSurfaceMesh(), hasComponent(componentMask, 8));
    QCOMPARE(loaded.frame.metadata.sourceName, std::string("combination"));
    if (frame.hasImage())
    {
        QVERIFY(loaded.frame.hasImage());
        QCOMPARE(loaded.frame.images.front().payload.width, frame.images.front().payload.width);
        QCOMPARE(loaded.frame.images.front().payload.height, frame.images.front().payload.height);
        QVERIFY(loaded.frame.images.front().payload.isValid());
    }
    if (frame.hasRangeFrame())
    {
        QCOMPARE(loaded.frame.ranges.front().payload.width, frame.ranges.front().payload.width);
        QCOMPARE(loaded.frame.ranges.front().payload.height, frame.ranges.front().payload.height);
        QCOMPARE(loaded.frame.ranges.front().payload.lengthUnit, frame.ranges.front().payload.lengthUnit);
        QVERIFY(loaded.frame.ranges.front().payload.zValues == frame.ranges.front().payload.zValues);
    }
    if (frame.hasPointCloud())
    {
        QCOMPARE(loaded.frame.pointClouds.front().payload.coordinateUnit, frame.pointClouds.front().payload.coordinateUnit);
        QVERIFY(loaded.frame.pointClouds.front().payload.xyz == frame.pointClouds.front().payload.xyz);
    }
    if (frame.hasSurfaceMesh())
    {
        QCOMPARE(loaded.frame.surfaces.front().payload.coordinateUnit, frame.surfaces.front().payload.coordinateUnit);
        QVERIFY(loaded.frame.surfaces.front().payload.xyz == frame.surfaces.front().payload.xyz);
        QVERIFY(loaded.frame.surfaces.front().payload.triangles == frame.surfaces.front().payload.triangles);
    }
}

void GraphicsSceneFileLoaderTests::roundTripsNativeMono16Image()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    auto bytes = std::make_shared<std::vector<std::uint8_t>>(8U);
    auto* samples = reinterpret_cast<std::uint16_t*>(bytes->data());
    samples[0] = 16U;
    samples[1] = 32U;
    samples[2] = 48U;
    samples[3] = 64U;

    GraphicsImage image;
    image.storage = std::shared_ptr<const std::uint8_t>(bytes, bytes->data());
    image.size = bytes->size();
    image.width = 2;
    image.height = 2;
    image.stride = 4;
    image.bitsPerPixel = 16;
    image.declaredMonoSourceBits = 12;
    image.pixelFormat = GraphicsImagePixelFormat::Mono16;
    image.frameSequence = 7U;

    GraphicsFrame frame;
    frame.addImage("image", std::move(image), "Image");
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
        frame, directory.filePath(QStringLiteral("mono16.gfd")));
    QVERIFY2(saved.success, qPrintable(saved.error));

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath);
    QVERIFY(loaded.succeeded());
    QVERIFY(loaded.frame.hasImage());
    QCOMPARE(loaded.frame.images.front().payload.pixelFormat, GraphicsImagePixelFormat::Mono16);
    QCOMPARE(loaded.frame.images.front().payload.declaredMonoSourceBits, std::uint8_t(12));
    QCOMPARE(loaded.frame.images.front().payload.frameSequence, std::uint64_t(7));
    QCOMPARE(loaded.frame.images.front().payload.stride, 4);
    const auto* loadedSamples = reinterpret_cast<const std::uint16_t*>(loaded.frame.images.front().payload.data());
    QCOMPARE(loadedSamples[0], std::uint16_t(16));
    QCOMPARE(loadedSamples[3], std::uint16_t(64));
}

void GraphicsSceneFileLoaderTests::keepsRangeWithoutDerivedGeometry()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrame frame;
    frame.addRange("range", makeRange(), "Range");

    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
        frame, directory.filePath(QStringLiteral("range-only.gfd")));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath);
    QVERIFY(loaded.succeeded());
    QVERIFY(loaded.frame.hasRangeFrame());
    QVERIFY(!loaded.frame.hasPointCloud());
    QVERIFY(!loaded.frame.hasSurfaceMesh());
    QVERIFY(!loaded.frame.hasImage());
}

void GraphicsSceneFileLoaderTests::rejectsOlderGraphicsFrameVersion()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("old.gfd"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QDataStream stream(&file);
    stream.setVersion(QDataStream::Qt_6_4);
    stream.setByteOrder(QDataStream::LittleEndian);
    const char magic[] = {'G', 'F', 'R', 'M', '\0'};
    stream.writeRawData(magic, 5);
    stream << quint16(2) << quint8(0);
    file.close();

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(path);
    QVERIFY(!loaded.succeeded());
    QCOMPARE(loaded.error, GraphicsSceneFileError::DecodeFailed);
}

void GraphicsSceneFileLoaderTests::rejectsPg3dExtension()
{
    QVERIFY(!GraphicsSceneFileLoader::supportsFile(QStringLiteral("legacy.pg3d")));
}

void GraphicsSceneFileLoaderTests::exportsSupportedDerivedFormats()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsFrame rangeFrame;
    rangeFrame.addRange("range", makeRange(), "Range");
    const auto vti = GraphicsSceneFileIO::saveVti(
        rangeFrame, directory.filePath(QStringLiteral("range.vti")));
    QVERIFY2(vti.success, qPrintable(vti.error));
    const auto loadedVti = GraphicsSceneFileLoader::load(vti.filePath);
    QVERIFY(loadedVti.succeeded());
    QCOMPARE(loadedVti.kind, GraphicsSceneFileKind::DepthRaster);
    QVERIFY(loadedVti.frame.hasRangeFrame());
    QVERIFY(loadedVti.frame.ranges.front().payload.zValues == rangeFrame.ranges.front().payload.zValues);

    const auto vts = GraphicsSceneFileIO::saveVts(
        rangeFrame, directory.filePath(QStringLiteral("range.vts")));
    QVERIFY2(vts.success, qPrintable(vts.error));
    const auto loadedVts = GraphicsSceneFileLoader::load(vts.filePath);
    QVERIFY(loadedVts.succeeded());
    QVERIFY(loadedVts.frame.hasRangeFrame());

    GraphicsFrame pointFrame;
    pointFrame.addPointCloud("point-cloud", makePointCloud(), "Point Cloud");
    const auto vtpPoint = GraphicsSceneFileIO::saveVtp(
        pointFrame, directory.filePath(QStringLiteral("points.vtp")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(vtpPoint.success, qPrintable(vtpPoint.error));
    const auto loadedPoint = GraphicsSceneFileLoader::load(vtpPoint.filePath);
    QVERIFY(loadedPoint.succeeded());
    QCOMPARE(loadedPoint.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(loadedPoint.frame.hasPointCloud());
    QVERIFY(loadedPoint.frame.pointClouds.front().payload.xyz == pointFrame.pointClouds.front().payload.xyz);

    const auto plyPoint = GraphicsSceneFileIO::savePly(
        pointFrame, directory.filePath(QStringLiteral("points.ply")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(plyPoint.success, qPrintable(plyPoint.error));
    const auto loadedPlyPoint = GraphicsSceneFileLoader::load(plyPoint.filePath);
    QVERIFY(loadedPlyPoint.succeeded());
    QCOMPARE(loadedPlyPoint.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(loadedPlyPoint.frame.hasPointCloud());
    QVERIFY(loadedPlyPoint.frame.pointClouds.front().payload.xyz == pointFrame.pointClouds.front().payload.xyz);

    GraphicsFrame surfaceFrame;
    surfaceFrame.addSurface("surface", makeSurface(), "Surface");
    const auto vtpSurface = GraphicsSceneFileIO::saveVtp(
        surfaceFrame, directory.filePath(QStringLiteral("surface.vtp")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(vtpSurface.success, qPrintable(vtpSurface.error));
    const auto loadedSurface = GraphicsSceneFileLoader::load(vtpSurface.filePath);
    QVERIFY(loadedSurface.succeeded());
    QCOMPARE(loadedSurface.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(loadedSurface.frame.hasSurfaceMesh());
    QVERIFY(loadedSurface.frame.surfaces.front().payload.xyz == surfaceFrame.surfaces.front().payload.xyz);
    QVERIFY(loadedSurface.frame.surfaces.front().payload.triangles == surfaceFrame.surfaces.front().payload.triangles);

    const auto plySurface = GraphicsSceneFileIO::savePly(
        surfaceFrame, directory.filePath(QStringLiteral("surface.ply")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(plySurface.success, qPrintable(plySurface.error));
    const auto loadedPlySurface = GraphicsSceneFileLoader::load(plySurface.filePath);
    QVERIFY(loadedPlySurface.succeeded());
    QCOMPARE(loadedPlySurface.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(loadedPlySurface.frame.hasSurfaceMesh());
    QVERIFY(loadedPlySurface.frame.surfaces.front().payload.xyz == surfaceFrame.surfaces.front().payload.xyz);
    QVERIFY(loadedPlySurface.frame.surfaces.front().payload.triangles == surfaceFrame.surfaces.front().payload.triangles);

    const auto noGeometry = GraphicsSceneFileIO::saveVtp(
        GraphicsFrame{}, directory.filePath(QStringLiteral("empty.vtp")));
    QVERIFY(!noGeometry.success);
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
