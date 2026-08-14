#include "graphics/vtk/surface/SurfaceRenderPath.h"

#include <QTest>

#include <vtkPolyData.h>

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
}

class SurfaceRenderPathTests final : public QObject
{
    Q_OBJECT

private slots:
    void finiteOccupancyChangeRebuildsTopology()
    {
        SurfaceRenderPath path;
        RangeFrame frame = makeFrame();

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
};

QTEST_APPLESS_MAIN(SurfaceRenderPathTests)

#include "SurfaceRenderPathTests.moc"
