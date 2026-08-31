#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/io/GocatorCsvRangeFrameLoader.h"
#include "engine/io/VtkPolyDataGeometry.h"

#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QtTest>

#include <vtkCellArray.h>
#include <vtkFloatArray.h>
#include <vtkImageData.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkXMLImageDataWriter.h>

#include <cmath>
#include <limits>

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
    void roundTripsPG3D();
    void roundTripsVtkXml();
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

void GraphicsSceneFileLoaderTests::roundTripsPG3D()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RangeFrame frame;
    frame.width = 2;
    frame.height = 1;
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.xScale = 2.0;
    frame.yScale = 3.0;
    frame.zScale = 0.5;
    frame.xOffset = 4.0;
    frame.yOffset = 5.0;
    frame.zOffset = 6.0;
    frame.zValues = {10.0F, 20.0F};
    frame.xValues = {4.0F, 7.0F};
    frame.yValues = {5.0F, 5.0F};
    frame.validMask = {1U, 0U};
    frame.intensity = {11.0F, 12.0F};
    frame.intensityValidMask = {1U, 1U};
    frame.rangeRaw = {100U, 200U};
    frame.rgb = {255U, 0U, 0U, 0U, 255U, 0U};
    frame.rangeBits = 16U;
    frame.sensorType = "test-sensor";
    frame.frameId = "frame-7";

    GraphicsScene3D scene;
    scene.content = GraphicsScene3DContent::RangeFrame | GraphicsScene3DContent::ColorImage;
    scene.rangeFrame = frame;
    scene.meta.sourceName = "source";
    scene.meta.colorRegistration = GraphicsImageRegistration::RegisteredToRange;
    scene.meta.savedDisplayMode = GraphicsDisplayMode::Surface3D;
    QImage colorImage(2, 1, QImage::Format_RGB888);
    colorImage.setPixelColor(0, 0, Qt::red);
    colorImage.setPixelColor(1, 0, Qt::blue);

    const GraphicsSceneFileIO::SaveResult saved = GraphicsSceneFileIO::savePG3D(
        scene,
        colorImage,
        directory.filePath(QStringLiteral("scene")));
    QVERIFY2(saved.success, qPrintable(saved.error));
    QCOMPARE(QFileInfo(saved.filePath).suffix(), QStringLiteral("pg3d"));

    const GraphicsSceneFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath);
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.kind, GraphicsSceneFileKind::PG3D);
    QVERIFY(loaded.scene.colorImage.has_value());
    QVERIFY(loaded.scene.rangeFrame.has_value());
    const RangeFrame& roundTripped = *loaded.scene.rangeFrame;
    QCOMPARE(roundTripped.lengthUnit, frame.lengthUnit);
    QCOMPARE(roundTripped.xValues, frame.xValues);
    QCOMPARE(roundTripped.validMask, frame.validMask);
    QCOMPARE(roundTripped.intensity, frame.intensity);
    QCOMPARE(roundTripped.rangeRaw, frame.rangeRaw);
    QCOMPARE(roundTripped.sensorType, frame.sensorType);
    QCOMPARE(roundTripped.frameId, frame.frameId);
    QCOMPARE(loaded.scene.meta.colorRegistration, scene.meta.colorRegistration);
    QCOMPARE(loaded.scene.meta.savedDisplayMode, scene.meta.savedDisplayMode);
    QCOMPARE(loaded.scene.colorImage->size(), colorImage.size());
    QCOMPARE(loaded.scene.colorImage->pixelColor(1, 0), colorImage.pixelColor(1, 0));

    const GraphicsSceneFileIO::SaveResult ply = GraphicsSceneFileIO::savePly(
        scene,
        directory.filePath(QStringLiteral("scene.ply")));
    QVERIFY2(ply.success, qPrintable(ply.error));
    const GraphicsSceneFileLoadResult loadedPly = GraphicsSceneFileLoader::load(ply.filePath);
    QVERIFY2(loadedPly.succeeded(), qPrintable(loadedPly.diagnostic));
    QCOMPARE(loadedPly.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(loadedPly.scene.pointCloud.has_value());
    QCOMPARE(loadedPly.scene.pointCloud->xyz.size(), std::size_t(3));

    RangeFrame surfaceFrame;
    surfaceFrame.width = 2;
    surfaceFrame.height = 2;
    surfaceFrame.zValues = {1.0F, 2.0F, 3.0F, 4.0F};
    surfaceFrame.validMask = {1U, 1U, 1U, 1U};
    GraphicsScene3D surfaceScene;
    surfaceScene.rangeFrame = surfaceFrame;
    const GraphicsSceneFileIO::SaveResult surfacePly = GraphicsSceneFileIO::savePly(
        surfaceScene,
        directory.filePath(QStringLiteral("surface.ply")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(surfacePly.success, qPrintable(surfacePly.error));
    const GraphicsSceneFileLoadResult loadedSurface = GraphicsSceneFileLoader::load(surfacePly.filePath);
    QVERIFY2(loadedSurface.succeeded(), qPrintable(loadedSurface.diagnostic));
    QCOMPARE(loadedSurface.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(loadedSurface.scene.surfaceMesh.has_value());
    QCOMPARE(loadedSurface.scene.surfaceMesh->triangles.size(), std::size_t(6));

    SurfaceMeshData storedSurfaceMesh;
    storedSurfaceMesh.xyz = {0.0F, 0.0F, 10.0F, 1.0F, 0.0F, 20.0F, 0.0F, 1.0F, 30.0F};
    storedSurfaceMesh.triangles = {0U, 1U, 2U};
    GraphicsScene3D mixedSurfaceScene = surfaceScene;
    mixedSurfaceScene.surfaceMesh = storedSurfaceMesh;
    const GraphicsSceneFileIO::SaveResult mixedSurfacePly = GraphicsSceneFileIO::savePly(
        mixedSurfaceScene,
        directory.filePath(QStringLiteral("mixed-surface.ply")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(mixedSurfacePly.success, qPrintable(mixedSurfacePly.error));
    const GraphicsSceneFileLoadResult loadedMixedSurface =
        GraphicsSceneFileLoader::load(mixedSurfacePly.filePath);
    QVERIFY2(loadedMixedSurface.succeeded(), qPrintable(loadedMixedSurface.diagnostic));
    QVERIFY(loadedMixedSurface.scene.surfaceMesh.has_value());
    QCOMPARE(loadedMixedSurface.scene.surfaceMesh->xyz, storedSurfaceMesh.xyz);
    QCOMPARE(loadedMixedSurface.scene.surfaceMesh->triangles, storedSurfaceMesh.triangles);

    surfaceScene.meta.savedDisplayMode = GraphicsDisplayMode::Surface3D;
    const GraphicsSceneFileIO::SaveResult surfaceSceneFile = GraphicsSceneFileIO::savePG3D(
        surfaceScene,
        QImage(),
        directory.filePath(QStringLiteral("surface.pg3d")));
    QVERIFY2(surfaceSceneFile.success, qPrintable(surfaceSceneFile.error));
    const GraphicsSceneFileLoadResult loadedSurfaceScene =
        GraphicsSceneFileLoader::load(surfaceSceneFile.filePath);
    QVERIFY2(loadedSurfaceScene.succeeded(), qPrintable(loadedSurfaceScene.diagnostic));
    QVERIFY(loadedSurfaceScene.scene.surfaceMesh.has_value());
    QVERIFY(hasScene3DContent(loadedSurfaceScene.scene.meta.derivedContent,
                              GraphicsScene3DContent::SurfaceMesh));

    GraphicsScene3D pointCloudScene;
    pointCloudScene.rangeFrame = frame;
    pointCloudScene.meta.savedDisplayMode = GraphicsDisplayMode::PointCloud3D;
    const GraphicsSceneFileIO::SaveResult pointCloudSceneFile = GraphicsSceneFileIO::savePG3D(
        pointCloudScene,
        QImage(),
        directory.filePath(QStringLiteral("point-cloud.pg3d")));
    QVERIFY2(pointCloudSceneFile.success, qPrintable(pointCloudSceneFile.error));
    const GraphicsSceneFileLoadResult loadedPointCloudScene =
        GraphicsSceneFileLoader::load(pointCloudSceneFile.filePath);
    QVERIFY2(loadedPointCloudScene.succeeded(), qPrintable(loadedPointCloudScene.diagnostic));
    QVERIFY(loadedPointCloudScene.scene.pointCloud.has_value());
    QVERIFY(hasScene3DContent(loadedPointCloudScene.scene.meta.derivedContent,
                              GraphicsScene3DContent::PointCloud));
}

void GraphicsSceneFileLoaderTests::roundTripsVtkXml()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    SurfaceMeshData mesh;
    mesh.xyz = {0.0F, 0.0F, 1.0F, 1.0F, 0.0F, 2.0F, 0.0F, 1.0F, 3.0F};
    mesh.triangles = {0U, 1U, 2U};
    mesh.scalars = {1.0F, 2.0F, 3.0F};
    mesh.rgb = {255U, 0U, 0U, 0U, 255U, 0U, 0U, 0U, 255U};
    GraphicsScene3D meshScene;
    meshScene.surfaceMesh = mesh;
    const GraphicsSceneFileIO::SaveResult savedVtp = GraphicsSceneFileIO::saveVtp(
        meshScene, directory.filePath(QStringLiteral("mesh.vtp")), GraphicsDisplayMode::Surface3D);
    QVERIFY2(savedVtp.success, qPrintable(savedVtp.error));
    const GraphicsSceneFileLoadResult loadedVtp = GraphicsSceneFileLoader::load(savedVtp.filePath);
    QVERIFY2(loadedVtp.succeeded(), qPrintable(loadedVtp.diagnostic));
    QCOMPARE(loadedVtp.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(loadedVtp.scene.surfaceMesh.has_value());
    QCOMPARE(loadedVtp.scene.surfaceMesh->xyz, mesh.xyz);
    QCOMPARE(loadedVtp.scene.surfaceMesh->triangles, mesh.triangles);
    QCOMPARE(loadedVtp.scene.surfaceMesh->rgb, mesh.rgb);
    QCOMPARE(loadedVtp.scene.surfaceMesh->scalars, mesh.scalars);
    QVERIFY(loadedVtp.scene.surfaceMesh->scalarFields.empty());

    auto traversedPolyData = vtkSmartPointer<vtkPolyData>::New();
    auto traversedPoints = vtkSmartPointer<vtkPoints>::New();
    traversedPoints->InsertNextPoint(0.0, 0.0, 0.0);
    traversedPoints->InsertNextPoint(1.0, 0.0, 0.0);
    traversedPoints->InsertNextPoint(0.0, 1.0, 0.0);
    traversedPolyData->SetPoints(traversedPoints);
    auto traversedCells = vtkSmartPointer<vtkCellArray>::New();
    const vtkIdType triangle[] = {0, 1, 2};
    traversedCells->InsertNextCell(3, triangle);
    traversedPolyData->SetPolys(traversedCells);
    vtkIdType traversedCount = 0;
    const vtkIdType* traversedIds = nullptr;
    QVERIFY(traversedCells->GetNextCell(traversedCount, traversedIds) != 0);
    const std::optional<SurfaceMeshData> traversedMesh =
        VtkPolyDataGeometry::surfaceMeshFrom(traversedPolyData);
    QVERIFY(traversedMesh.has_value());
    QCOMPARE(traversedMesh->triangles, std::vector<std::uint32_t>({0U, 1U, 2U}));

    PointCloudData cloud;
    cloud.xyz = {4.0F, 5.0F, 6.0F, 7.0F, 8.0F, 9.0F};
    cloud.rgb = {10U, 20U, 30U, 40U, 50U, 60U};
    cloud.scalarFields.push_back({"confidence", {0.25F, 0.75F}, {"confidence", "Confidence", "",
                                                                    MeasurementValueDomain::Native,
                                                                    MeasurementSampleKind::Point, 16U}});
    GraphicsScene3D cloudScene;
    cloudScene.pointCloud = cloud;
    const GraphicsSceneFileIO::SaveResult savedCloudVtp = GraphicsSceneFileIO::saveVtp(
        cloudScene, directory.filePath(QStringLiteral("cloud.vtp")), GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(savedCloudVtp.success, qPrintable(savedCloudVtp.error));
    const GraphicsSceneFileLoadResult loadedCloudVtp =
        GraphicsSceneFileLoader::load(savedCloudVtp.filePath);
    QVERIFY2(loadedCloudVtp.succeeded(), qPrintable(loadedCloudVtp.diagnostic));
    QCOMPARE(loadedCloudVtp.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(loadedCloudVtp.scene.pointCloud.has_value());
    QCOMPARE(loadedCloudVtp.scene.pointCloud->xyz, cloud.xyz);
    QCOMPARE(loadedCloudVtp.scene.pointCloud->rgb, cloud.rgb);
    QCOMPARE(loadedCloudVtp.scene.pointCloud->scalarFields.size(), std::size_t(1));
    QCOMPARE(loadedCloudVtp.scene.pointCloud->scalarFields[0].values, cloud.scalarFields[0].values);

    RangeFrame regularFrame;
    regularFrame.width = 2;
    regularFrame.height = 2;
    regularFrame.lengthUnit = GraphicsLengthUnit::Micrometer;
    regularFrame.xScale = 2.0;
    regularFrame.yScale = 3.0;
    regularFrame.zScale = 0.5;
    regularFrame.xOffset = 4.0;
    regularFrame.yOffset = 5.0;
    regularFrame.zOffset = 6.0;
    regularFrame.zValues = {10.0F, 20.0F, 30.0F, 40.0F};
    regularFrame.validMask = {1U, 1U, 1U, 0U};
    regularFrame.intensity = {1.0F, 2.0F, 3.0F, 4.0F};
    regularFrame.intensityValidMask = {1U, 0U, 1U, 1U};
    regularFrame.confidence = {5.0F, 6.0F, 7.0F, 8.0F};
    regularFrame.confidenceValidMask = {1U, 1U, 0U, 1U};
    regularFrame.rgb = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U};
    regularFrame.sensorType = "range-test";
    regularFrame.frameId = "frame-1";
    GraphicsScene3D regularScene;
    regularScene.rangeFrame = regularFrame;

    const GraphicsSceneFileIO::SaveResult savedVti = GraphicsSceneFileIO::saveVti(
        regularScene, directory.filePath(QStringLiteral("range.vti")));
    QVERIFY2(savedVti.success, qPrintable(savedVti.error));
    const GraphicsSceneFileLoadResult loadedVti = GraphicsSceneFileLoader::load(savedVti.filePath);
    QVERIFY2(loadedVti.succeeded(), qPrintable(loadedVti.diagnostic));
    QVERIFY(loadedVti.scene.rangeFrame.has_value());
    QCOMPARE(loadedVti.scene.rangeFrame->zValues, regularFrame.zValues);
    QCOMPARE(loadedVti.scene.rangeFrame->validMask, regularFrame.validMask);
    QCOMPARE(loadedVti.scene.rangeFrame->intensityValidMask, regularFrame.intensityValidMask);
    QCOMPARE(loadedVti.scene.rangeFrame->confidenceValidMask, regularFrame.confidenceValidMask);
    QCOMPARE(loadedVti.scene.rangeFrame->rgb, regularFrame.rgb);
    QCOMPARE(loadedVti.scene.rangeFrame->lengthUnit, regularFrame.lengthUnit);
    QCOMPARE(loadedVti.scene.rangeFrame->xScale, regularFrame.xScale);
    QCOMPARE(loadedVti.scene.rangeFrame->yScale, regularFrame.yScale);
    QCOMPARE(loadedVti.scene.rangeFrame->xOffset, regularFrame.xOffset);
    QCOMPARE(loadedVti.scene.rangeFrame->yOffset, regularFrame.yOffset);

    RangeFrame explicitFrame = regularFrame;
    explicitFrame.xValues = {4.0F, 7.0F, 4.0F, 7.0F};
    explicitFrame.yValues = {5.0F, 5.0F, 8.0F, 8.0F};
    GraphicsScene3D explicitScene;
    explicitScene.rangeFrame = explicitFrame;
    const GraphicsSceneFileIO::SaveResult savedVts = GraphicsSceneFileIO::saveVts(
        explicitScene, directory.filePath(QStringLiteral("range.vts")));
    QVERIFY2(savedVts.success, qPrintable(savedVts.error));
    const GraphicsSceneFileLoadResult loadedVts = GraphicsSceneFileLoader::load(savedVts.filePath);
    QVERIFY2(loadedVts.succeeded(), qPrintable(loadedVts.diagnostic));
    QVERIFY(loadedVts.scene.rangeFrame.has_value());
    QCOMPARE(loadedVts.scene.rangeFrame->zValues, explicitFrame.zValues);
    QCOMPARE(loadedVts.scene.rangeFrame->xValues, explicitFrame.xValues);
    QCOMPARE(loadedVts.scene.rangeFrame->yValues, explicitFrame.yValues);
    QCOMPARE(loadedVts.scene.rangeFrame->validMask, explicitFrame.validMask);

    RangeFrame emptyMaskFrame = regularFrame;
    emptyMaskFrame.validMask.clear();
    GraphicsScene3D emptyMaskScene;
    emptyMaskScene.rangeFrame = emptyMaskFrame;
    const GraphicsSceneFileIO::SaveResult savedEmptyMask = GraphicsSceneFileIO::saveVti(
        emptyMaskScene, directory.filePath(QStringLiteral("empty-mask.vti")));
    QVERIFY2(savedEmptyMask.success, qPrintable(savedEmptyMask.error));
    const GraphicsSceneFileLoadResult loadedEmptyMask =
        GraphicsSceneFileLoader::load(savedEmptyMask.filePath);
    QVERIFY2(loadedEmptyMask.succeeded(), qPrintable(loadedEmptyMask.diagnostic));
    QVERIFY(loadedEmptyMask.scene.rangeFrame.has_value());
    QVERIFY(loadedEmptyMask.scene.rangeFrame->validMask.empty());

    emptyMaskFrame.xValues = explicitFrame.xValues;
    emptyMaskFrame.yValues = explicitFrame.yValues;
    emptyMaskScene.rangeFrame = emptyMaskFrame;
    const GraphicsSceneFileIO::SaveResult savedEmptyVtsMask = GraphicsSceneFileIO::saveVts(
        emptyMaskScene, directory.filePath(QStringLiteral("empty-mask.vts")));
    QVERIFY2(savedEmptyVtsMask.success, qPrintable(savedEmptyVtsMask.error));
    const GraphicsSceneFileLoadResult loadedEmptyVtsMask =
        GraphicsSceneFileLoader::load(savedEmptyVtsMask.filePath);
    QVERIFY2(loadedEmptyVtsMask.succeeded(), qPrintable(loadedEmptyVtsMask.diagnostic));
    QVERIFY(loadedEmptyVtsMask.scene.rangeFrame.has_value());
    QVERIFY(loadedEmptyVtsMask.scene.rangeFrame->validMask.empty());

    const QString externalVtiPath = directory.filePath(QStringLiteral("external.vti"));
    auto externalImage = vtkSmartPointer<vtkImageData>::New();
    externalImage->SetDimensions(2, 1, 1);
    auto externalRange = vtkSmartPointer<vtkFloatArray>::New();
    externalRange->SetName("Range");
    externalRange->InsertNextValue(1.0F);
    externalRange->InsertNextValue(std::numeric_limits<float>::quiet_NaN());
    externalImage->GetPointData()->AddArray(externalRange);
    auto externalWriter = vtkSmartPointer<vtkXMLImageDataWriter>::New();
    externalWriter->SetFileName(QFile::encodeName(externalVtiPath).constData());
    externalWriter->SetInputData(externalImage);
    QVERIFY(externalWriter->Write() != 0);
    const GraphicsSceneFileLoadResult loadedExternalVti =
        GraphicsSceneFileLoader::load(externalVtiPath);
    QVERIFY2(loadedExternalVti.succeeded(), qPrintable(loadedExternalVti.diagnostic));
    QVERIFY(loadedExternalVti.scene.rangeFrame.has_value());
    QCOMPARE(loadedExternalVti.scene.rangeFrame->validMask,
             std::vector<std::uint8_t>({1U, 0U}));

    RangeFrame invalidCoordinateFrame = explicitFrame;
    invalidCoordinateFrame.xValues[3] = std::numeric_limits<float>::quiet_NaN();
    invalidCoordinateFrame.yValues[3] = std::numeric_limits<float>::quiet_NaN();
    GraphicsScene3D invalidCoordinateScene;
    invalidCoordinateScene.rangeFrame = invalidCoordinateFrame;
    const GraphicsSceneFileIO::SaveResult savedInvalidCoordinates = GraphicsSceneFileIO::saveVts(
        invalidCoordinateScene, directory.filePath(QStringLiteral("invalid-xy.vts")));
    QVERIFY2(savedInvalidCoordinates.success, qPrintable(savedInvalidCoordinates.error));
    const GraphicsSceneFileLoadResult loadedInvalidCoordinates =
        GraphicsSceneFileLoader::load(savedInvalidCoordinates.filePath);
    QVERIFY2(loadedInvalidCoordinates.succeeded(), qPrintable(loadedInvalidCoordinates.diagnostic));
    QVERIFY(loadedInvalidCoordinates.scene.rangeFrame.has_value());
    QVERIFY(std::isnan(loadedInvalidCoordinates.scene.rangeFrame->xValues[3]));
    QVERIFY(std::isnan(loadedInvalidCoordinates.scene.rangeFrame->yValues[3]));
    QCOMPARE(loadedInvalidCoordinates.scene.rangeFrame->xValues[0],
             invalidCoordinateFrame.xValues[0]);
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
