#include "GraphicsWidget.h"

#include <QVBoxLayout>

#include <QVTKOpenGLNativeWidget.h>

#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCellArray.h>
#include <vtkFloatArray.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkImageActor.h>
#include <vtkImageData.h>
#include <vtkImageProperty.h>
#include <vtkLookupTable.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <vtkUnsignedCharArray.h>

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace
{
constexpr double kBackgroundRed = 0.11;
constexpr double kBackgroundGreen = 0.12;
constexpr double kBackgroundBlue = 0.14;
}

GraphicsWidget::GraphicsWidget(QWidget* parent)
    : QWidget(parent)
    , m_renderWindow(vtkSmartPointer<vtkGenericOpenGLRenderWindow>::New())
    , m_renderer(vtkSmartPointer<vtkRenderer>::New())
    , m_imageData(vtkSmartPointer<vtkImageData>::New())
    , m_imageActor(vtkSmartPointer<vtkImageActor>::New())
    , m_surfaceData(vtkSmartPointer<vtkPolyData>::New())
    , m_surfaceMapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_surfaceActor(vtkSmartPointer<vtkActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
{
    initializeWidget();
}

void GraphicsWidget::clearFrame()
{
    m_frame = {};
    m_imageData->Initialize();
    m_surfaceData->Initialize();
    m_renderer->RemoveAllViewProps();
    m_renderWindow->Render();
}

void GraphicsWidget::setFrame(const RangeFrame& frame)
{
    if (!frame.isValid())
    {
        throw std::invalid_argument("GraphicsWidget::setFrame received an invalid RangeFrame.");
    }

    m_frame = frame;
    rebuildImagePipeline();
    rebuildSurfacePipeline();
    applyViewMode();
    resetCamera();
    m_renderWindow->Render();
}

void GraphicsWidget::setPolyData(vtkSmartPointer<vtkPolyData> polyData)
{
    if (polyData == nullptr)
    {
        clearFrame();
        return;
    }

    m_surfaceData = polyData;
    m_surfaceMapper->SetInputData(m_surfaceData);

    if (m_surfaceData->GetPointData() == nullptr || m_surfaceData->GetPointData()->GetScalars() == nullptr)
    {
        m_surfaceMapper->ScalarVisibilityOff();
        m_surfaceActor->GetProperty()->SetColor(0.82, 0.82, 0.86);
    }
    else
    {
        m_surfaceMapper->ScalarVisibilityOn();
    }

    applyViewMode();
    resetCamera();
    m_renderWindow->Render();
}

void GraphicsWidget::setViewMode(const GraphicsViewMode mode)
{
    if (m_viewMode == mode)
    {
        return;
    }

    m_viewMode = mode;
    applyViewMode();
    resetCamera();
    m_renderWindow->Render();
}

void GraphicsWidget::resetCamera()
{
    m_renderer->ResetCamera();

    if (m_viewMode == GraphicsViewMode::TwoD)
    {
        vtkCamera* camera = m_renderer->GetActiveCamera();
        camera->ParallelProjectionOn();
        camera->SetViewUp(0.0, -1.0, 0.0);
    }
}

void GraphicsWidget::setPreferFast2D(const bool enabled)
{
    m_preferFast2D = enabled;
}

GraphicsViewMode GraphicsWidget::viewMode() const noexcept
{
    return m_viewMode;
}

void GraphicsWidget::initializeWidget()
{
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);

    m_vtkWidget = new QVTKOpenGLNativeWidget(this);
    m_layout->addWidget(m_vtkWidget);

    m_vtkWidget->setRenderWindow(m_renderWindow);
    m_renderWindow->AddRenderer(m_renderer);

    m_renderer->SetBackground(kBackgroundRed, kBackgroundGreen, kBackgroundBlue);

    m_lookupTable->SetNumberOfTableValues(256);
    m_lookupTable->SetHueRange(0.667, 0.0);
    m_lookupTable->Build();

    m_surfaceMapper->SetInputData(m_surfaceData);
    m_surfaceMapper->ScalarVisibilityOn();
    m_surfaceMapper->SetLookupTable(m_lookupTable);
    m_surfaceMapper->UseLookupTableScalarRangeOn();

    m_surfaceActor->SetMapper(m_surfaceMapper);
    m_surfaceActor->GetProperty()->SetInterpolationToPhong();

    m_imageActor->GetProperty()->SetInterpolationTypeToNearest();

    applyViewMode();
}

void GraphicsWidget::rebuildImagePipeline()
{
    m_imageData->Initialize();
    m_imageData->SetDimensions(m_frame.width, m_frame.height, 1);
    m_imageData->AllocateScalars(VTK_FLOAT, 1);

    float* scalarBuffer = static_cast<float*>(m_imageData->GetScalarPointer());
    const std::size_t pixelCount = static_cast<std::size_t>(m_frame.width) * static_cast<std::size_t>(m_frame.height);

    for (std::size_t index = 0; index < pixelCount; ++index)
    {
        const bool isValid = m_frame.validMask.empty() || m_frame.validMask[index] != 0U;
        scalarBuffer[index] = isValid ? m_frame.zValues[index] : 0.0F;
    }

    double minValue = 0.0;
    double maxValue = 1.0;
    if (computeScalarRange(minValue, maxValue))
    {
        m_lookupTable->SetRange(minValue, maxValue);
        m_lookupTable->Build();
    }

    m_imageActor->SetInputData(m_imageData);
}

void GraphicsWidget::rebuildSurfacePipeline()
{
    vtkNew<vtkPoints> points;
    vtkNew<vtkCellArray> triangles;
    vtkNew<vtkFloatArray> scalars;

    points->SetDataTypeToFloat();
    scalars->SetName("Height");

    const std::size_t expectedPoints = static_cast<std::size_t>(m_frame.width) * static_cast<std::size_t>(m_frame.height);
    points->Allocate(expectedPoints);
    scalars->Allocate(expectedPoints);

    std::vector<vtkIdType> pointIds(expectedPoints, -1);

    for (int y = 0; y < m_frame.height; ++y)
    {
        for (int x = 0; x < m_frame.width; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(m_frame.width)
                                    + static_cast<std::size_t>(x);
            const bool isValid = m_frame.validMask.empty() || m_frame.validMask[index] != 0U;
            if (!isValid)
            {
                continue;
            }

            const double worldX = m_frame.xOffsetMm + static_cast<double>(x) * m_frame.xScaleMm;
            const double worldY = m_frame.yOffsetMm + static_cast<double>(y) * m_frame.yScaleMm;
            const double worldZ = m_frame.zOffsetMm + static_cast<double>(m_frame.zValues[index]) * m_frame.zScaleMm;

            const vtkIdType pointId = points->InsertNextPoint(worldX, worldY, worldZ);
            scalars->InsertNextValue(static_cast<float>(worldZ));
            pointIds[index] = pointId;
        }
    }

    for (int y = 0; y < m_frame.height - 1; ++y)
    {
        for (int x = 0; x < m_frame.width - 1; ++x)
        {
            const std::size_t index00 = static_cast<std::size_t>(y) * static_cast<std::size_t>(m_frame.width)
                                      + static_cast<std::size_t>(x);
            const std::size_t index10 = index00 + 1U;
            const std::size_t index01 = index00 + static_cast<std::size_t>(m_frame.width);
            const std::size_t index11 = index01 + 1U;

            const vtkIdType p00 = pointIds[index00];
            const vtkIdType p10 = pointIds[index10];
            const vtkIdType p01 = pointIds[index01];
            const vtkIdType p11 = pointIds[index11];

            if (p00 >= 0 && p10 >= 0 && p11 >= 0)
            {
                const std::array<vtkIdType, 3> triangleA{p00, p10, p11};
                triangles->InsertNextCell(static_cast<vtkIdType>(triangleA.size()), triangleA.data());
            }

            if (p00 >= 0 && p11 >= 0 && p01 >= 0)
            {
                const std::array<vtkIdType, 3> triangleB{p00, p11, p01};
                triangles->InsertNextCell(static_cast<vtkIdType>(triangleB.size()), triangleB.data());
            }
        }
    }

    m_surfaceData->SetPoints(points);
    m_surfaceData->SetPolys(triangles);
    m_surfaceData->GetPointData()->SetScalars(scalars);

    double minValue = 0.0;
    double maxValue = 1.0;
    if (computeScalarRange(minValue, maxValue))
    {
        m_surfaceMapper->SetScalarRange(minValue, maxValue);
    }
}

void GraphicsWidget::applyViewMode()
{
    m_renderer->RemoveAllViewProps();

    if (m_viewMode == GraphicsViewMode::TwoD)
    {
        m_renderer->AddActor(m_imageActor);
        vtkCamera* camera = m_renderer->GetActiveCamera();
        camera->ParallelProjectionOn();
    }
    else
    {
        m_renderer->AddActor(m_surfaceActor);
        vtkCamera* camera = m_renderer->GetActiveCamera();
        camera->ParallelProjectionOff();
    }
}

bool GraphicsWidget::computeScalarRange(double& minValue, double& maxValue) const
{
    bool foundValue = false;
    double localMin = std::numeric_limits<double>::max();
    double localMax = std::numeric_limits<double>::lowest();

    const std::size_t pixelCount = static_cast<std::size_t>(m_frame.width) * static_cast<std::size_t>(m_frame.height);
    for (std::size_t index = 0; index < pixelCount; ++index)
    {
        const bool isValid = m_frame.validMask.empty() || m_frame.validMask[index] != 0U;
        if (!isValid)
        {
            continue;
        }

        const double value = static_cast<double>(m_frame.zValues[index]);
        localMin = std::min(localMin, value);
        localMax = std::max(localMax, value);
        foundValue = true;
    }

    if (!foundValue)
    {
        return false;
    }

    minValue = localMin;
    maxValue = (localMax > localMin) ? localMax : (localMin + 1.0);
    return true;
}
