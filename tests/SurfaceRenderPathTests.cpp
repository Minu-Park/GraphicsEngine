#include "graphics/vtk/pointcloud/PointCloudRenderPath.h"
#include "graphics/vtk/surface/SurfaceRenderPath.h"

#include <QTest>

#include <vtkActor.h>
#include <vtkFloatArray.h>
#include <vtkMapper.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>

#include <array>
#include <limits>

namespace
{
RangeFrame makeFrame()
{
    RangeFrame frame;
    frame.width = 2;
    frame.height = 2;
    frame.zValues = {1.0F, 2.0F, 3.0F, 4.0F};
    return frame;
}

std::array<double, 2> mapperRange(vtkActor* actor)
{
    std::array<double, 2> range{};
    actor->GetMapper()->GetScalarRange(range.data());
    return range;
}
}

class SurfaceRenderPathTests final : public QObject
{
    Q_OBJECT

private slots:
    void finiteOccupancyChangeRebuildsTopology_data()
    {
        QTest::addColumn<bool>("hasValidMask");
        QTest::newRow("no-mask") << false;
        QTest::newRow("explicit-mask") << true;
    }

    void finiteOccupancyChangeRebuildsTopology()
    {
        QFETCH(bool, hasValidMask);
        SurfaceRenderPath path;
        RangeFrame frame = makeFrame();
        if (hasValidMask)
        {
            frame.validMask.assign(frame.zValues.size(), 1U);
        }

        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(4));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(2));

        frame.zValues[3] = std::numeric_limits<float>::quiet_NaN();
        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(3));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(0));

        frame.zValues[3] = 4.0F;
        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(4));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(2));
    }

    void largeOrganizedFrameRetainsFullRendererGrid()
    {
        SurfaceRenderPath path;
        RangeFrame frame;
        frame.width = 2001;
        frame.height = 1000;
        frame.zValues.assign(static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height), 1.0F);

        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(2'001'000));
    }

    void invalidityChangesFullGridTopology()
    {
        SurfaceRenderPath path;
        RangeFrame frame;
        frame.width = 3;
        frame.height = 3;
        frame.zValues.assign(9U, 1.0F);
        frame.zValues[4] = std::numeric_limits<float>::quiet_NaN();

        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(8));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(2));

        frame.zValues[4] = 1.0F;
        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(8));
    }

    // GE-33: a masked auxiliary sample is not a color value and must not
    // widen the automatic range. Confidence follows the same rule.
    void maskedAuxiliarySamplesDoNotWidenColorRange()
    {
        RangeFrame frame;
        frame.width = 3;
        frame.height = 3;
        frame.zValues.assign(9U, 1.0F);
        frame.intensity.assign(9U, 10.0F);
        frame.intensity[4] = 1000.0F;
        frame.intensityValidMask.assign(9U, 1U);
        frame.intensityValidMask[4] = 0U;
        frame.confidence.assign(9U, 0.5F);
        frame.confidence[2] = 99.0F;
        frame.confidenceValidMask.assign(9U, 1U);
        frame.confidenceValidMask[2] = 0U;
        QVERIFY(frame.isValid());

        SurfaceRenderPath path;
        SurfaceRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Intensity;
        path.setRenderOptions(options);
        path.setRangeFrame(frame);
        QCOMPARE(mapperRange(path.actor())[0], 10.0);
        QCOMPARE(mapperRange(path.actor())[1], 11.0); // constant field: min + 1

        options.scalarSource = ScalarFieldSource::Confidence;
        path.setRenderOptions(options);
        path.setRangeFrame(frame);
        QCOMPARE(mapperRange(path.actor())[0], 0.5);
        QCOMPARE(mapperRange(path.actor())[1], 1.5);
    }

    // GE-34: clear() starts a new stream, so FirstFrame pins again.
    void pointCloudFirstFrameRangeResetsOnClear()
    {
        PointCloudRenderPath path;
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        path.setRenderOptions(options);

        PointCloudData first;
        first.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F};
        path.setPointCloud(first);
        QCOMPARE(mapperRange(path.actor())[1], 1.0);

        PointCloudData pinned;
        pinned.xyz = {0.0F, 0.0F, 50.0F, 1.0F, 0.0F, 60.0F};
        path.setPointCloud(pinned);
        QCOMPARE(mapperRange(path.actor())[1], 1.0);

        path.clear();
        PointCloudData second;
        second.xyz = {0.0F, 0.0F, 100.0F, 1.0F, 0.0F, 200.0F};
        path.setPointCloud(second);
        QCOMPARE(mapperRange(path.actor())[0], 100.0);
        QCOMPARE(mapperRange(path.actor())[1], 200.0);
    }

    // GE-34: external scalars with infinities must keep a finite LUT range.
    void pointCloudExternalScalarsUseFiniteRange()
    {
        auto points = vtkSmartPointer<vtkPoints>::New();
        auto scalars = vtkSmartPointer<vtkFloatArray>::New();
        scalars->SetName("Scalar");
        const float values[] = {
            1.0F,
            std::numeric_limits<float>::infinity(),
            std::numeric_limits<float>::quiet_NaN(),
            3.0F};
        for (int index = 0; index < 4; ++index)
        {
            points->InsertNextPoint(index, 0.0, 0.0);
            scalars->InsertNextValue(values[index]);
        }
        auto polyData = vtkSmartPointer<vtkPolyData>::New();
        polyData->SetPoints(points);
        polyData->GetPointData()->SetScalars(scalars);

        PointCloudRenderPath path;
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;
        path.setRenderOptions(options);
        path.setPolyData(polyData);
        QCOMPARE(mapperRange(path.actor())[0], 1.0);
        QCOMPARE(mapperRange(path.actor())[1], 3.0);
    }
};

QTEST_APPLESS_MAIN(SurfaceRenderPathTests)

#include "SurfaceRenderPathTests.moc"
