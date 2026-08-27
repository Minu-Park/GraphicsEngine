#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/io/GocatorCsvRangeFrameLoader.h"

#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

class GraphicsSceneFileLoaderTests final : public QObject
{
    Q_OBJECT

private slots:
    void loadsPointOnlyObj();
    void loadsTrianglePly();
    void loadsDepthPgmWithOptions();
    void loadsDepthPng();
    void samplesLargeGocatorCsvWithoutRetainingFileLines();
    void loadsConfiguredLargeGocatorCsv();
    void loadsConfiguredGeometryFile();
    void rejectsUnsupportedFile();
};

void GraphicsSceneFileLoaderTests::loadsPointOnlyObj()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("points.obj"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("v 1 2 3\n v 4 5 6\n");
    file.close();

    const GraphicsSceneFileLoadResult result = GraphicsSceneFileLoader::load(path);
    QVERIFY(result.succeeded());
    QCOMPARE(result.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(result.scene.pointCloud.has_value());
    QCOMPARE(result.scene.pointCloud->xyz.size(), std::size_t(6));
}

void GraphicsSceneFileLoaderTests::loadsTrianglePly()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("triangle.ply"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("ply\nformat ascii 1.0\nelement vertex 3\n"
               "property float x\nproperty float y\nproperty float z\n"
               "element face 1\nproperty list uchar int vertex_indices\nend_header\n"
               "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n");
    file.close();

    const GraphicsSceneFileLoadResult result = GraphicsSceneFileLoader::load(path);
    QVERIFY(result.succeeded());
    QCOMPARE(result.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(result.scene.surfaceMesh.has_value());
    QCOMPARE(result.scene.surfaceMesh->xyz.size(), std::size_t(9));
    QCOMPARE(result.scene.surfaceMesh->triangles.size(), std::size_t(3));
}

void GraphicsSceneFileLoaderTests::loadsDepthPgmWithOptions()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("depth.pgm"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("P5\n2 2\n255\n");
    const char samples[] = {1, 2, static_cast<char>(255), 0};
    file.write(samples, sizeof(samples));
    file.close();

    DepthRasterImportOptions options;
    options.xPitchMm = 0.5;
    options.yPitchMm = 0.75;
    options.zScaleMmPerUnit = 2.0;
    options.zOffsetMm = 3.0;
    options.hasInvalidRawValue = true;
    options.invalidRawValue = 0.0;
    const GraphicsSceneFileLoadResult result = GraphicsSceneFileLoader::load(path, options);
    QVERIFY(result.succeeded());
    QCOMPARE(result.kind, GraphicsSceneFileKind::DepthRaster);
    QVERIFY(result.scene.rangeFrame.has_value());
    const RangeFrame& frame = *result.scene.rangeFrame;
    QCOMPARE(frame.width, 2);
    QCOMPARE(frame.height, 2);
    QCOMPARE(frame.xScale, 0.5);
    QCOMPARE(frame.yScale, 0.75);
    QCOMPARE(frame.zValues[0], 5.0F);
    QCOMPARE(frame.zValues[1], 7.0F);
    QCOMPARE(frame.validMask[2], std::uint8_t(1));
    QCOMPARE(frame.validMask[3], std::uint8_t(0));
    QCOMPARE(frame.rangeField.displayName, std::string("Depth"));
    QCOMPARE(frame.rangeField.unitSymbol, std::string("mm"));
}

void GraphicsSceneFileLoaderTests::loadsDepthPng()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("depth.png"));
    QImage image(2, 1, QImage::Format_Grayscale8);
    image.bits()[0] = 7;
    image.bits()[1] = 9;
    QVERIFY(image.save(path, "PNG"));

    DepthRasterImportOptions options;
    options.zScaleMmPerUnit = 0.5;
    const GraphicsSceneFileLoadResult result = GraphicsSceneFileLoader::load(path, options);
    QVERIFY(result.succeeded());
    QVERIFY(result.scene.rangeFrame.has_value());
    QCOMPARE(result.scene.rangeFrame->zValues[0], 3.5F);
    QCOMPARE(result.scene.rangeFrame->zValues[1], 4.5F);
    QCOMPARE(result.scene.rangeFrame->rangeField.displayName, std::string("Depth"));
}

void GraphicsSceneFileLoaderTests::samplesLargeGocatorCsvWithoutRetainingFileLines()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("range.csv"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("Info\nCSV Version,Sensor Count\n2,1\nEnd\n\nPart\n"
               "Frame,Source,Row Count,Column Count\n1,0,4,4\n"
               "Y\\X,0,1,2,3\n"
               "0,1,2,3,4\n"
               "1,5,6,7,8\n"
               "2,9,10,11,12\n"
               "3,13,14,15,16\n"
               "End\n");
    file.close();

    QString diagnostic;
    const std::optional<RangeFrame> frame = GocatorCsvRangeFrameLoader::load(path, 4, &diagnostic);
    QVERIFY(frame.has_value());
    QCOMPARE(frame->width, 2);
    QCOMPARE(frame->height, 2);
    QCOMPARE(frame->xScale, 3.0);
    QCOMPARE(frame->yScale, 3.0);
    QCOMPARE(frame->zValues[0], 1.0F);
    QCOMPARE(frame->zValues[1], 4.0F);
    QCOMPARE(frame->zValues[2], 13.0F);
    QCOMPARE(frame->zValues[3], 16.0F);
    QCOMPARE(frame->rangeField.displayName, std::string("Range"));
    QVERIFY(!diagnostic.isEmpty());

    const std::optional<RangeFrame> endpointFrame = GocatorCsvRangeFrameLoader::load(path, 1);
    QVERIFY(endpointFrame.has_value());
    QCOMPARE(endpointFrame->width, 2);
    QCOMPARE(endpointFrame->height, 2);
}

void GraphicsSceneFileLoaderTests::loadsConfiguredLargeGocatorCsv()
{
    const QString path = qEnvironmentVariable("GRAPHICSENGINE_LARGE_CSV");
    if (path.isEmpty())
    {
        QSKIP("Set GRAPHICSENGINE_LARGE_CSV to run the large-file smoke test.");
    }

    const GraphicsSceneFileLoadResult result = GraphicsSceneFileLoader::load(path);
    QVERIFY2(result.succeeded(), qPrintable(result.diagnostic));
    QVERIFY(result.scene.rangeFrame.has_value());
    const RangeFrame& frame = *result.scene.rangeFrame;
    QVERIFY(static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height)
            <= GocatorCsvRangeFrameLoader::DefaultMaxSamples);
    QVERIFY2(!result.diagnostic.isEmpty(), "The configured large CSV should report bounded sampling.");
}

void GraphicsSceneFileLoaderTests::loadsConfiguredGeometryFile()
{
    const QString path = qEnvironmentVariable("GRAPHICSENGINE_GEOMETRY_FILE");
    if (path.isEmpty())
    {
        QSKIP("Set GRAPHICSENGINE_GEOMETRY_FILE to run the configured geometry smoke test.");
    }

    const GraphicsSceneFileLoadResult result = GraphicsSceneFileLoader::load(path);
    QVERIFY2(result.succeeded(), qPrintable(result.diagnostic));
    QVERIFY(result.kind == GraphicsSceneFileKind::PointCloud
            || result.kind == GraphicsSceneFileKind::SurfaceMesh);
}

void GraphicsSceneFileLoaderTests::rejectsUnsupportedFile()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("input.txt"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("not 3d data");
    file.close();

    const GraphicsSceneFileLoadResult result = GraphicsSceneFileLoader::load(path);
    QVERIFY(!result.succeeded());
    QCOMPARE(result.error, GraphicsSceneFileError::UnsupportedExtension);
}

QTEST_MAIN(GraphicsSceneFileLoaderTests)
#include "GraphicsSceneFileLoaderTests.moc"
