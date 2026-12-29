#include "engine/GraphicsImagePreview.h"
#include "GraphicsRangeFixture.h"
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

template <typename T>
GraphicsSpan<T> makeSpan(std::vector<T> values)
{
    GraphicsFrameAssembler builder;
    return builder.adopt(std::move(values)).value();
}

// A tilted 10 x 10 quad: z equals x, so Z spans 0..10 across columns.
SurfaceMeshData tiltedQuad(const GraphicsLengthUnit unit = GraphicsLengthUnit::Millimeter)
{
    SurfaceMeshData mesh;
    mesh.coordinateUnit = unit;
    mesh.xyz = makeSpan<float>({0, 0, 0, 10, 0, 10, 10, 10, 10, 0, 10, 0});
    mesh.triangles = makeSpan<std::uint32_t>({0, 1, 2, 0, 2, 3});
    return mesh;
}

PointCloudData sphereCloud()
{
    PointCloudData cloud;
    cloud.coordinateUnit = GraphicsLengthUnit::Millimeter;
    std::vector<float> xyz;
    for (int lat = 0; lat <= 18; ++lat)
        for (int lon = 0; lon < 36; ++lon)
        {
            const double theta = lat * Pi / 18.0, phi = lon * Pi / 18.0;
            xyz.insert(xyz.end(), {float(5 * std::sin(theta) * std::cos(phi)),
                float(5 * std::sin(theta) * std::sin(phi)), float(5 * std::cos(theta))});
        }
    cloud.xyz = makeSpan(std::move(xyz));
    return cloud;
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
        QVERIFY(makeGraphicsGeometryPreview(PointCloudData{}, {}).failure == GraphicsGeometryPreviewError::EmptyGeometry);
        QVERIFY(makeGraphicsGeometryPreview(SurfaceMeshData{}, {}).failure == GraphicsGeometryPreviewError::EmptyGeometry);

        SurfaceMeshData degenerate;
        degenerate.xyz = makeSpan<float>({1, 1, 1, 1, 1, 1, 1, 1, 1});
        degenerate.triangles = makeSpan<std::uint32_t>({0, 1, 2});
        QVERIFY(makeGraphicsGeometryPreview(degenerate, {}).failure == GraphicsGeometryPreviewError::NoCoverage);

        PointCloudData nonFinite;
        nonFinite.xyz = makeSpan<float>({0, 0, 0, std::numeric_limits<float>::quiet_NaN(), 0, 0});
        QVERIFY(makeGraphicsGeometryPreview(nonFinite, {}).failure == GraphicsGeometryPreviewError::NonFinite);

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

    void singlePointUsesUnitSpacing()
    {
        PointCloudData cloud;
        cloud.xyz = makeSpan<float>({3, 4, 5});
        const auto result = makeGraphicsGeometryPreview(cloud, {});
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
        PointCloudData cloud;
        cloud.xyz = makeSpan<float>({0, 0, 0, float(extent), float(extent / 3.0), 1});
        const auto result = makeGraphicsGeometryPreview(cloud, {});
        QVERIFY2(result.preview.error.isEmpty(), qPrintable(result.preview.error));
        const int longest = std::max(result.projection.width, result.projection.height);
        QVERIFY(longest <= GraphicsGeometryPreviewOptions::automaticMaximumCells);
        QVERIFY(longest >= 1000);
        QCOMPARE(result.projection.validCells, quint64(2));
    }

    void rangePreviewReportsRangeOnlyForValidCells()
    {
        RangeFrame range;
        range.width = 4;
        range.height = 2;
        range.lengthUnit = GraphicsLengthUnit::Micrometer;
        range.zValues = makeSpan<float>({1.0F, 2.0F, 3.0F, 5.0F, 0, 0, 0, 0});
        range.validMask = makeSpan<std::uint8_t>({1, 1, 1, 1, 0, 0, 0, 0});
        const auto result = makeGraphicsRangePreview(publishedRange(range), QRect(0, 0, 4, 2));
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.zMin && result.zMax);
        QVERIFY(std::abs(*result.zMin - 0.001) < 1e-6);
        QVERIFY(std::abs(*result.zMax - 0.005) < 1e-6);
        QCOMPARE(result.zUnit, GraphicsLengthUnit::Millimeter);
        QCOMPARE(result.image.pixelColor(0, 1), QColor(0, 0, 0));

        range.validMask = makeSpan<std::uint8_t>({0, 0, 0, 0, 0, 0, 0, 0});
        const auto empty = makeGraphicsRangePreview(publishedRange(range), QRect(0, 0, 4, 2));
        QVERIFY2(empty.error.isEmpty(), qPrintable(empty.error));
        QVERIFY(!empty.zMin && !empty.zMax);
    }
};

QTEST_MAIN(GraphicsGeometryPreviewTests)
#include "GraphicsGeometryPreviewTests.moc"
