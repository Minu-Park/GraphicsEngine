#include "engine/GraphicsImagePreview.h"
#include "GraphicsResourceFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <QtTest/QtTest>
#include <atomic>
#include <cmath>
#include <limits>

namespace
{
constexpr double Pi = 3.14159265358979323846; // M_PI is not standard C++ (MSVC needs _USE_MATH_DEFINES).
using GeometryRangeBuilder::Plane;
using GeometryRangeBuilder::Side;

// A tilted 10 x 10 quad: z equals x, so Z spans 0..10 across columns.
GraphicsSurfaceHandle tiltedQuad(const GraphicsLengthUnit unit = GraphicsLengthUnit::Millimeter)
{
    SurfaceSamples mesh;
    mesh.lengthUnit = unit;
    mesh.xyz = {0, 0, 0, 10, 0, 10, 10, 10, 10, 0, 10, 0};
    mesh.triangles = {0, 1, 2, 0, 2, 3};
    return publishedPoints(mesh);
}

GraphicsPointCloudHandle sphereCloud()
{
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
    for (int lat = 0; lat <= 18; ++lat)
        for (int lon = 0; lon < 36; ++lon)
        {
            const double theta = lat * Pi / 18.0, phi = lon * Pi / 18.0;
            cloud.xyz.insert(cloud.xyz.end(), {float(5 * std::sin(theta) * std::cos(phi)),
                float(5 * std::sin(theta) * std::sin(phi)), float(5 * std::cos(theta))});
        }
    return publishedPoints(cloud);
}
}

class GraphicsGeometryPreviewTests : public QObject
{
    Q_OBJECT
private slots:
    void meshProjectsToAutomaticGridWithRainbowRange()
    {
        const auto result = makeGraphicsGeometryPreview(tiltedQuad(), {});
        QVERIFY2(result.preview.error.isEmpty(), qPrintable(result.preview.error));
        const auto& projection = result.projection;
        QCOMPARE(projection.width, 1024);
        QCOMPARE(projection.height, 1024);
        QVERIFY(std::abs(projection.spacing - 10.0 / 1023.0) < 1e-6);
        QCOMPARE(projection.unit, GraphicsLengthUnit::Millimeter);
        QCOMPARE(projection.high[2], 10.0);
        QVERIFY(projection.validCells > 1000000);
        QCOMPARE(result.preview.image.size(), QSize(1024, 1024));
        QVERIFY(result.preview.zMin && result.preview.zMax);
        QVERIFY(std::abs(*result.preview.zMin) < 1e-3);
        QVERIFY(std::abs(*result.preview.zMax - 10.0) < 1e-3);
        QCOMPARE(result.preview.zUnit, GraphicsLengthUnit::Millimeter);
        // Low Z is blue and high Z is red.
        QVERIFY(qBlue(result.preview.image.pixel(1, 500)) > 200 && qRed(result.preview.image.pixel(1, 500)) < 40);
        QVERIFY(qRed(result.preview.image.pixel(1022, 500)) > 200 && qBlue(result.preview.image.pixel(1022, 500)) < 40);
    }

    void downscalesWithMaximumDimension()
    {
        GraphicsGeometryPreviewOptions options;
        options.maximumDimension = 256;
        const auto result = makeGraphicsGeometryPreview(tiltedQuad(), options);
        QVERIFY2(result.preview.error.isEmpty(), qPrintable(result.preview.error));
        QCOMPARE(result.preview.image.size(), QSize(256, 256));
        QCOMPARE(result.projection.width, 1024);
        options.maximumDimension = 4096;
        QVERIFY(makeGraphicsGeometryPreview(tiltedQuad(), options).failure == GraphicsGeometryPreviewError::InvalidArgument);
    }

    void pointCloudKeepsEmptyCellsInvalid()
    {
        GraphicsGeometryPreviewOptions options;
        options.plane = Plane::XZ;
        options.spacing = 1.0;
        const auto result = makeGraphicsGeometryPreview(sphereCloud(), options);
        QVERIFY2(result.preview.error.isEmpty(), qPrintable(result.preview.error));
        QCOMPARE(result.projection.width, 11);
        QCOMPARE(result.projection.height, 11);
        QVERIFY(result.projection.validCells > 40 && result.projection.validCells < 121);
        QCOMPARE(result.preview.invalidColor, (std::array<int, 3>{0, 0, 0}));
        // The XZ corner lies outside the sphere silhouette and keeps the invalid colour.
        QCOMPARE(result.preview.image.pixelColor(0, 0), QColor(0, 0, 0));
        QVERIFY(result.preview.zMin && result.preview.zMax);
        QVERIFY(*result.preview.zMax > 4.0 && *result.preview.zMax <= 5.0);
        QVERIFY(*result.preview.zMin >= 0.0 && *result.preview.zMin < 2.0);
    }

    void sidesSelectDifferentSurfaces()
    {
        GraphicsGeometryPreviewOptions options;
        options.plane = Plane::XZ;
        options.spacing = 1.0;
        const auto front = makeGraphicsGeometryPreview(sphereCloud(), options);
        options.side = Side::Negative;
        const auto back = makeGraphicsGeometryPreview(sphereCloud(), options);
        QVERIFY(front.preview.zMin && back.preview.zMax);
        QVERIFY(*front.preview.zMin > *back.preview.zMin);
    }

    void rejectsEmptyDegenerateAndOversizedGeometry()
    {
        QVERIFY(makeGraphicsGeometryPreview(GraphicsPointCloudHandle{}, {}).failure == GraphicsGeometryPreviewError::EmptyGeometry);
        QVERIFY(makeGraphicsGeometryPreview(GraphicsSurfaceHandle{}, {}).failure == GraphicsGeometryPreviewError::EmptyGeometry);

        SurfaceSamples degenerate;
        degenerate.lengthUnit = GraphicsLengthUnit::Millimeter;
        degenerate.xyz = {1, 1, 1, 1, 1, 1, 1, 1, 1};
        degenerate.triangles = {0, 1, 2};
        QVERIFY(makeGraphicsGeometryPreview(publishedPoints(degenerate), {}).failure == GraphicsGeometryPreviewError::NoCoverage);

        CloudSamples nonFinite;
        nonFinite.lengthUnit = GraphicsLengthUnit::Millimeter;
        nonFinite.xyz = {0, 0, 0, std::numeric_limits<float>::quiet_NaN(), 0, 0};
        QVERIFY(makeGraphicsGeometryPreview(publishedPoints(nonFinite), {}).failure == GraphicsGeometryPreviewError::NonFinite);

        GraphicsGeometryPreviewOptions options;
        options.spacing = 1e-4;
        QVERIFY(makeGraphicsGeometryPreview(tiltedQuad(), options).failure == GraphicsGeometryPreviewError::SampleLimit);
        options.spacing = -1.0;
        QVERIFY(makeGraphicsGeometryPreview(tiltedQuad(), options).failure == GraphicsGeometryPreviewError::InvalidArgument);
        options.spacing = 0.0;
        QVERIFY(makeGraphicsGeometryPreview(sphereCloud(), options).failure == GraphicsGeometryPreviewError::InvalidArgument);

        const std::atomic_bool cancelled{true};
        QVERIFY(makeGraphicsGeometryPreview(tiltedQuad(), {}, &cancelled).failure == GraphicsGeometryPreviewError::Cancelled);
    }

    void publishedEmptyGeometryReportsEmpty_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("empty-cloud") << 0;
        QTest::newRow("empty-surface") << 1;
        QTest::newRow("vertices-only-surface") << 2;
    }

    void publishedEmptyGeometryReportsEmpty()
    {
        QFETCH(int, kind);
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        builder.addPointCloud("emptyCloud", PointCloudData{});
        builder.addSurface("emptySurface", SurfaceMeshData{});
        SurfaceMeshData noTriangles;
        noTriangles.pointCount = 3;
        const std::array<float, 9> xyz{0, 0, 0, 1, 0, 1, 0, 1, 2};
        GraphicsResourceSamples samples(builder, "verticesOnly", {}, noTriangles);
        samples.addXyz(builder.copy(xyz.data(), xyz.size()).value(), noTriangles);
        builder.addSurface("verticesOnly", std::move(noTriangles));
        const auto frame = builder.publish();
        QVERIFY(frame);
        const auto& value = frame.value();
        QCOMPARE(value.pointClouds().size(), std::size_t(1));
        QCOMPARE(value.surfaces().size(), std::size_t(2));
        QCOMPARE(value.surfaces()[1].payload.pointCount, std::size_t(3));
        QCOMPARE(value.surfaces()[1].payload.triangleCount, std::size_t(0));
        const GraphicsPointCloudHandle cloud(value, value.pointClouds().front());
        const GraphicsSurfaceHandle emptyMesh(value, value.surfaces()[0]);
        const GraphicsSurfaceHandle verticesOnly(value, value.surfaces()[1]);
        QVERIFY(cloud.isValid());
        QVERIFY(emptyMesh.isValid());
        QVERIFY(verticesOnly.isValid());
        const auto result = kind == 0 ? makeGraphicsGeometryPreview(cloud, {})
            : kind == 1 ? makeGraphicsGeometryPreview(emptyMesh, {})
                        : makeGraphicsGeometryPreview(verticesOnly, {});
        QCOMPARE(result.failure, GraphicsGeometryPreviewError::EmptyGeometry);
        QVERIFY(result.preview.image.isNull());
        QVERIFY(!result.preview.error.isEmpty());
    }

    void singlePointUsesUnitSpacing()
    {
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = {3, 4, 5};
        const auto result = makeGraphicsGeometryPreview(publishedPoints(cloud), {});
        QVERIFY2(result.preview.error.isEmpty(), qPrintable(result.preview.error));
        QCOMPARE(result.projection.spacing, 1.0);
        QCOMPARE(result.projection.width, 1);
        QCOMPARE(result.projection.height, 1);
        QCOMPARE(result.projection.validCells, quint64(1));
    }

    void automaticSpacingBoundsLongestSide_data()
    {
        QTest::addColumn<double>("extent");
        for (const double extent : {0.001, 0.37, 1.0, 7.3, 1023.0, 1024.0, 123456.789})
            QTest::newRow(qPrintable(QString::number(extent))) << extent;
    }
    void automaticSpacingBoundsLongestSide()
    {
        QFETCH(double, extent);
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = {0, 0, 0, float(extent), float(extent / 3.0), 1};
        const auto result = makeGraphicsGeometryPreview(publishedPoints(cloud), {});
        QVERIFY2(result.preview.error.isEmpty(), qPrintable(result.preview.error));
        const int longest = std::max(result.projection.width, result.projection.height);
        QVERIFY(longest <= GraphicsGeometryPreviewOptions::automaticMaximumCells);
        QVERIFY(longest >= 1000);
        QCOMPARE(result.projection.validCells, quint64(2));
    }

    void rangePreviewReportsRangeOnlyForValidCells()
    {
        RangeSamples range;
        range.width = 4;
        range.height = 2;
        range.lengthUnit = GraphicsLengthUnit::Micrometer;
        range.zValues = {1.0F, 2.0F, 3.0F, 5.0F, 0, 0, 0, 0};
        range.validMask = {1, 1, 1, 1, 0, 0, 0, 0};
        const auto result = makeGraphicsRangePreview(publishedRange(range), QRect(0, 0, 4, 2));
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.zMin && result.zMax);
        QVERIFY(std::abs(*result.zMin - 0.001) < 1e-6);
        QVERIFY(std::abs(*result.zMax - 0.005) < 1e-6);
        QCOMPARE(result.zUnit, GraphicsLengthUnit::Millimeter);
        QCOMPARE(result.image.pixelColor(0, 1), QColor(0, 0, 0));

        range.validMask = {0, 0, 0, 0, 0, 0, 0, 0};
        const auto empty = makeGraphicsRangePreview(publishedRange(range), QRect(0, 0, 4, 2));
        QVERIFY2(empty.error.isEmpty(), qPrintable(empty.error));
        QVERIFY(!empty.zMin && !empty.zMax);
    }
};

QTEST_MAIN(GraphicsGeometryPreviewTests)
#include "GraphicsGeometryPreviewTests.moc"
