#include <QApplication>
#include <QtTest/QtTest>

#include <vtkCamera.h>
#include <vtkRenderer.h>

#define private public
#include "graphics/vtk/VtkViewWidget.h"
#undef private

#include <cmath>

namespace
{
PointCloudData makePointCloud()
{
    PointCloudData cloud;
    cloud.xyz = {
        -1.0F, -1.0F, 0.0F,
        1.0F, -1.0F, 0.0F,
        1.0F, 1.0F, 0.0F,
        -1.0F, 1.0F, 0.0F
    };
    return cloud;
}

void verifyVector(const double* actual, const double* expected, const int count)
{
    for (int index = 0; index < count; ++index)
    {
        QVERIFY(std::abs(actual[index] - expected[index]) < 1.0e-9);
    }
}
}

class VtkViewWidgetTests final : public QObject
{
    Q_OBJECT

private slots:
    void resetRestoresCapturedCameraState()
    {
        VtkViewWidget widget;
        widget.setPointCloud(makePointCloud());

        vtkCamera* camera = widget.m_renderer->GetActiveCamera();
        QVERIFY(camera != nullptr);

        double initialPosition[3]{};
        double initialFocalPoint[3]{};
        double initialViewUp[3]{};
        double initialWindowCenter[2]{};
        double initialViewShear[3]{};
        camera->GetPosition(initialPosition);
        camera->GetFocalPoint(initialFocalPoint);
        camera->GetViewUp(initialViewUp);
        camera->GetWindowCenter(initialWindowCenter);
        camera->GetViewShear(initialViewShear);
        const double initialViewAngle = camera->GetViewAngle();
        const double initialParallelScale = camera->GetParallelScale();
        const bool initialParallelProjection = camera->GetParallelProjection() != 0;
        const bool initialHorizontalViewAngle = camera->GetUseHorizontalViewAngle() != 0;

        camera->Azimuth(37.0);
        camera->Elevation(23.0);
        camera->Dolly(1.4);
        camera->SetWindowCenter(0.25, -0.2);
        camera->SetViewShear(0.1, -0.05, 0.8);

        widget.resetCamera();

        double position[3]{};
        double focalPoint[3]{};
        double viewUp[3]{};
        double windowCenter[2]{};
        double viewShear[3]{};
        camera->GetPosition(position);
        camera->GetFocalPoint(focalPoint);
        camera->GetViewUp(viewUp);
        camera->GetWindowCenter(windowCenter);
        camera->GetViewShear(viewShear);
        verifyVector(position, initialPosition, 3);
        verifyVector(focalPoint, initialFocalPoint, 3);
        verifyVector(viewUp, initialViewUp, 3);
        verifyVector(windowCenter, initialWindowCenter, 2);
        verifyVector(viewShear, initialViewShear, 3);
        QVERIFY(std::abs(camera->GetViewAngle() - initialViewAngle) < 1.0e-9);
        QVERIFY(std::abs(camera->GetParallelScale() - initialParallelScale) < 1.0e-9);
        QCOMPARE(camera->GetParallelProjection() != 0, initialParallelProjection);
        QCOMPARE(camera->GetUseHorizontalViewAngle() != 0, initialHorizontalViewAngle);
    }
};

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_UseSoftwareOpenGL);
    QApplication application(argc, argv);
    VtkViewWidgetTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "VtkViewWidgetTests.moc"
